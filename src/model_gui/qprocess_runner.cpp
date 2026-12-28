/*
 * SPDX-FileCopyrightText: 2026 fcitx5-voice-input contributors
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include "qprocess_runner.h"

#include <QFileInfo>
#include <QProcess>
#include <QTimer>

#include <utility>

namespace fcitx::voiceinput {

namespace {

/// stdout 缓冲区的防御性上限：协议行远小于此值，避免异常输入撑爆内存。
constexpr int kStdoutBufferLimit = 64 * 1024;
/// stderr 同样设置防御性上限，避免异常进程无限输出撑爆内存。
constexpr int kStderrBufferLimit = 64 * 1024;
/// waitForStarted 只是本地进程创建，3s 足够且不会长时间阻塞界面。
constexpr int kStartTimeoutMs = 3000;
/// SIGKILL 之后的最后回收等待上限。
constexpr int kKillWaitMs = 1000;

} // namespace

QProcessRunner::QProcessRunner(QString program, QObject *parent)
    : QObject(parent), program_(std::move(program)),
      process_(new QProcess(this)), killTimer_(new QTimer(this)) {
    killTimer_->setSingleShot(true);
    connect(killTimer_, &QTimer::timeout, this, [this]() {
        if (process_->state() != QProcess::NotRunning) {
            // 宽限期已过，强杀；子类可据此把最终状态标记为未知。
            handleKillTimeout();
            process_->kill();
        }
    });

    process_->setProcessChannelMode(QProcess::SeparateChannels);

    connect(process_, &QProcess::readyReadStandardOutput, this,
            &QProcessRunner::handleStdout);
    connect(process_, &QProcess::readyReadStandardError, this,
            &QProcessRunner::handleStderr);
    connect(process_,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int exitCode, QProcess::ExitStatus status) {
                handleFinished(exitCode, static_cast<int>(status));
            });
    connect(process_, &QProcess::errorOccurred, this,
            [this](QProcess::ProcessError error) {
                handleError(static_cast<int>(error));
            });
}

QProcessRunner::~QProcessRunner() {
    // 兜底：子类析构已执行 cancelAndWait()。若仍有存活进程（异常路径），
    // 这里直接强杀并回收，避免留下孤儿；不触发子类结果回调。
    running_ = false;
    killTimer_->stop();
    if (process_->state() != QProcess::NotRunning) {
        process_->kill();
        process_->waitForFinished(kKillWaitMs);
    }
}

bool QProcessRunner::isProgramUsable(QString *reason) const {
    if (program_.isEmpty()) {
        if (reason) {
            *reason = QStringLiteral("empty");
        }
        return false;
    }
    const QFileInfo info(program_);
    if (!info.isAbsolute()) {
        if (reason) {
            *reason = QStringLiteral("not_absolute");
        }
        return false;
    }
    if (!info.exists()) {
        if (reason) {
            *reason = QStringLiteral("missing");
        }
        return false;
    }
    if (!info.isExecutable()) {
        if (reason) {
            *reason = QStringLiteral("not_executable");
        }
        return false;
    }
    return true;
}

bool QProcessRunner::isRunning() const {
    return running_ && process_->state() != QProcess::NotRunning;
}

bool QProcessRunner::startProcess(const QStringList &arguments,
                                  QString *error) {
    if (isRunning()) {
        if (error) {
            *error = QStringLiteral("already_running");
        }
        return false;
    }

    QString reason;
    if (!isProgramUsable(&reason)) {
        if (error) {
            *error = reason;
        }
        onProgramUnavailable(reason);
        return false;
    }

    resetRunState();
    running_ = true;

    process_->setProgram(program_);
    process_->setArguments(arguments);
    process_->start();

    if (!process_->waitForStarted(kStartTimeoutMs)) {
        running_ = false;
        const auto errorCode = onStartFailed(process_->errorString());
        if (error && !errorCode.isEmpty()) {
            *error = errorCode;
        }
        return false;
    }
    return true;
}

void QProcessRunner::requestCancel(int killAfterMs) {
    if (!running_ || cancelRequested_) {
        return;
    }
    cancelRequested_ = true;
    // 先把已到达的输出读完，避免取消后丢失终态事件。
    killTimer_->start(killAfterMs);
    process_->terminate();
}

void QProcessRunner::cancelAndWaitInternal(int graceMs) {
    if (!running_ && process_->state() == QProcess::NotRunning) {
        return;
    }
    shuttingDown_ = true;
    cancelRequested_ = true;
    killTimer_->stop();
    stopAuxTimers();

    if (process_->state() != QProcess::NotRunning) {
        // 子进程处理 SIGTERM 后会自行清理并退出，先给它机会。
        process_->terminate();
        if (!process_->waitForFinished(graceMs)) {
            process_->kill();
            process_->waitForFinished(kKillWaitMs);
        }
    }
    if (running_) {
        // 阻塞等待期间 finished() 可能尚未送达事件循环：
        // 主动结案，确保终态结果不会丢。
        finishRun(process_->exitCode(),
                  static_cast<int>(process_->exitStatus()), false);
    }
    running_ = false;
}

void QProcessRunner::finishRun(int exitCode, int exitStatus, bool emitSignal) {
    running_ = false;
    killTimer_->stop();
    stopAuxTimers();

    // 收尾前先把 QProcess 里尚未读出的数据全部取回：
    // cancelAndWaitInternal() 走阻塞 waitForFinished()，期间 readyRead
    // 可能没机会触发，只靠增量缓冲区会漏掉最后一条终态事件。
    stdoutBuffer_ += process_->readAllStandardOutput();
    stderrBuffer_ += process_->readAllStandardError();

    // 剩余缓冲区可能包含多行 JSONL（例如 start\nresult\n），必须按行拆分，
    // 不能整体当作一行交给协议解析。
    drainStdoutLines(true);
    drainStderrLines(true);

    buildFinalResult(exitCode, exitStatus, emitSignal);
}

void QProcessRunner::resetRunState() {
    stdoutBuffer_.clear();
    stderrBuffer_.clear();
    cancelRequested_ = false;
    shuttingDown_ = false;
}

void QProcessRunner::handleStdout() {
    stdoutBuffer_ += process_->readAllStandardOutput();
    drainStdoutLines(false);
}

void QProcessRunner::handleStderr() {
    stderrBuffer_ += process_->readAllStandardError();
    drainStderrLines(false);
}

void QProcessRunner::drainStdoutLines(bool flushRemainder) {
    while (true) {
        const int newline = stdoutBuffer_.indexOf('\n');
        if (newline < 0) {
            break;
        }
        QByteArray line = stdoutBuffer_.left(newline);
        stdoutBuffer_.remove(0, newline + 1);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        consumeStdoutLine(line);
    }
    if (flushRemainder) {
        // 收尾：末尾无换行的残余也提交一次。
        if (!stdoutBuffer_.isEmpty()) {
            const auto rest = stdoutBuffer_;
            stdoutBuffer_.clear();
            consumeStdoutLine(rest);
        }
        return;
    }
    // 防御性上限：协议不会输出超长行，避免异常输入撑爆内存。
    if (stdoutBuffer_.size() > kStdoutBufferLimit) {
        const auto chunk = stdoutBuffer_;
        stdoutBuffer_.clear();
        consumeStdoutLine(chunk);
    }
}

void QProcessRunner::drainStderrLines(bool flushRemainder) {
    while (true) {
        const int newline = stderrBuffer_.indexOf('\n');
        if (newline < 0) {
            break;
        }
        QByteArray line = stderrBuffer_.left(newline);
        stderrBuffer_.remove(0, newline + 1);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        consumeStderrLine(QString::fromUtf8(line).trimmed());
    }
    if (flushRemainder) {
        if (!stderrBuffer_.isEmpty()) {
            const auto text = QString::fromUtf8(stderrBuffer_).trimmed();
            stderrBuffer_.clear();
            consumeStderrRemainder(text);
        }
        return;
    }
    if (stderrBuffer_.size() > kStderrBufferLimit) {
        const auto chunk = stderrBuffer_;
        stderrBuffer_.clear();
        consumeStderrLine(QString::fromUtf8(chunk).trimmed());
    }
}

void QProcessRunner::handleFinished(int exitCode, int exitStatus) {
    if (!running_) {
        return;
    }
    finishRun(exitCode, exitStatus, !shuttingDown_);
}

void QProcessRunner::handleError(int error) {
    if (!running_) {
        return;
    }
    if (error == static_cast<int>(QProcess::FailedToStart)) {
        running_ = false;
        killTimer_->stop();
        stopAuxTimers();
        onStartFailed(process_->errorString());
    }
    // CrashExit 也会触发 finished()，统一在那里收尾。
}

void QProcessRunner::onProgramUnavailable(const QString &reason) {
    Q_UNUSED(reason);
}

} // namespace fcitx::voiceinput
