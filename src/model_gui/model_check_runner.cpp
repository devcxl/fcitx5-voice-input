/*
 * SPDX-FileCopyrightText: 2026 fcitx5-voice-input contributors
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include "model_check_runner.h"

#include <QProcess>
#include <QTimer>

#include <utility>

namespace fcitx::voiceinput {

namespace {

/// 宽限后强杀：检查是只读操作，被取消时无需长时间等待。
constexpr int kCancelKillDelayMs = 3000;
/// stderr 诊断尾部上限：足够定位校验失败，又不会把结果字符串撑得过大。
constexpr int kStderrTailLimit = 4096;

} // namespace

ModelCheckRunner::ModelCheckRunner(QString program, QObject *parent)
    : QProcessRunner(std::move(program), parent),
      timeoutTimer_(new QTimer(this)) {
    qRegisterMetaType<ModelCheckResult>("fcitx::voiceinput::ModelCheckResult");

    timeoutTimer_->setSingleShot(true);
    connect(timeoutTimer_, &QTimer::timeout, this, [this]() {
        if (process()->state() != QProcess::NotRunning) {
            timedOut_ = true;
            process()->kill();
        }
    });
}

ModelCheckRunner::~ModelCheckRunner() { cancelAndWait(); }

bool ModelCheckRunner::start(ModelKind kind, int timeoutMs) {
    if (!startProcess(
            {QStringLiteral("--check-model"), ModelKindInstallerArg(kind)})) {
        return false;
    }

    timeoutTimer_->start(timeoutMs);
    Q_EMIT started();
    return true;
}

void ModelCheckRunner::cancel() { requestCancel(kCancelKillDelayMs); }

void ModelCheckRunner::cancelAndWait(int graceMs) {
    cancelAndWaitInternal(graceMs);
}

void ModelCheckRunner::resetRunState() {
    QProcessRunner::resetRunState();
    stderrTail_.clear();
    timedOut_ = false;
    sawStatus_ = false;
    parsed_ = ModelCheckResult{};
    lastResult_ = ModelCheckResult{};
}

void ModelCheckRunner::consumeStdoutLine(const QByteArray &line) {
    const auto text = QString::fromUtf8(line).trimmed();
    if (text.isEmpty()) {
        return;
    }

    const auto event = ParseInstalledStatusLine(text);
    if (!event.recognized) {
        // stdout 只应承载协议事件；其余内容作为诊断保留，不改变状态。
        appendStderrTail(text);
        return;
    }

    sawStatus_ = true;
    parsed_.confirmed = true;
    parsed_.state = event.state;
    parsed_.rawState = event.rawState;
    parsed_.model = event.model;
    parsed_.version = event.version;
    parsed_.archiveSize = event.archiveSize;
    parsed_.source = event.source;
}

void ModelCheckRunner::consumeStderrLine(const QString &text) {
    if (!text.isEmpty()) {
        appendStderrTail(text);
    }
}

void ModelCheckRunner::consumeStderrRemainder(const QString &text) {
    // 收尾残余没有换行边界：保持原有拼接形态（不追加换行、不截断）。
    stderrTail_ += text;
}

void ModelCheckRunner::appendStderrTail(const QString &text) {
    stderrTail_ += text + QLatin1Char('\n');
    if (stderrTail_.size() > kStderrTailLimit) {
        stderrTail_ = stderrTail_.right(kStderrTailLimit);
    }
}

QString ModelCheckRunner::onStartFailed(const QString &processError) {
    ModelCheckResult result;
    result.detail = processError;
    result.exitCode = -1;
    lastResult_ = result;
    if (!isShuttingDown()) {
        Q_EMIT finished(result);
    }
    // start() 没有错误出参，无需稳定错误码。
    return {};
}

void ModelCheckRunner::handleFinished(int exitCode, int exitStatus) {
    // 保持既有分发语义：不检查 running_；阻塞收尾后迟到的 finished 只覆盖
    // lastResult，不会重复发信号（shuttingDown_ 仍为 true）。
    finishRun(exitCode, exitStatus, !isShuttingDown());
}

void ModelCheckRunner::stopAuxTimers() { timeoutTimer_->stop(); }

void ModelCheckRunner::buildFinalResult(int exitCode, int exitStatus,
                                        bool emitSignal) {
    ModelCheckResult result;
    result.exitCode = exitCode;

    if (sawStatus_ && !timedOut_) {
        // 只有安装器显式声明的状态才可信；退出码不参与状态判定。
        // 超时强制视为未知：进程被我们杀掉，不能确认它已完成校验。
        result = parsed_;
        result.exitCode = exitCode;
    } else {
        result.state = ModelCheckState::Unknown;
        result.confirmed = false;
        if (timedOut_) {
            result.detail = QStringLiteral("check timed out");
        } else if (exitCode == 5) {
            // 安装器语义：被 SIGINT/SIGTERM 打断时不输出状态行。
            result.detail = QStringLiteral("check cancelled");
        } else if (exitStatus != static_cast<int>(QProcess::NormalExit)) {
            result.detail = QStringLiteral("checker crashed");
        } else {
            result.detail = QStringLiteral("no installed_status event");
        }
        if (!stderrTail_.isEmpty()) {
            result.detail += QStringLiteral(": ") + stderrTail_.trimmed();
        }
    }

    lastResult_ = result;
    if (emitSignal) {
        Q_EMIT finished(result);
    }
}

} // namespace fcitx::voiceinput
