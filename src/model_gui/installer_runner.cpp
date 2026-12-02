/*
 * SPDX-FileCopyrightText: 2026 fcitx5-voice-input contributors
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include "installer_runner.h"

#include <QProcess>

#include <utility>

namespace fcitx::voiceinput {

namespace {

/// 取消宽限期：先 SIGTERM 让安装器清理暂存，超时再 SIGKILL。
/// 安装器自身会处理 SIGINT/SIGTERM/SIGHUP 并输出 result(cancelled)。
constexpr int kCancelKillDelayMs = 5000;

} // namespace

QString ConfiguredInstallerProgram() {
#ifdef VOICE_INPUT_MODEL_INSTALLER
    return QString::fromUtf8(VOICE_INPUT_MODEL_INSTALLER);
#else
    // 未注入构建定义时保持空串：界面明确提示不可用，绝不回退到 PATH 猜测。
    return {};
#endif
}

QString DescribeExitCode(int exitCode) {
    switch (exitCode) {
    case 0:
        return QStringLiteral("ok");
    case 2:
        return QStringLiteral("usage");
    case 3:
        return QStringLiteral("unknown_model");
    case 4:
        return QStringLiteral("lock_busy");
    case 5:
        return QStringLiteral("cancelled");
    case 6:
        return QStringLiteral("archive_mismatch");
    case 7:
        return QStringLiteral("archive_unsafe");
    case 8:
        return QStringLiteral("file_mismatch");
    case 9:
        return QStringLiteral("missing_file");
    case 10:
        return QStringLiteral("trial_load_failed");
    case 11:
        return QStringLiteral("trial_load_timeout");
    case 12:
        return QStringLiteral("download_failed");
    case 13:
        return QStringLiteral("extract_failed");
    case 14:
        return QStringLiteral("publish_failed");
    case 15:
        return QStringLiteral("unsafe_path");
    case 16:
        return QStringLiteral("internal");
    default:
        return QStringLiteral("unknown(%1)").arg(exitCode);
    }
}

InstallerRunner::InstallerRunner(QString program, QObject *parent)
    : QProcessRunner(std::move(program), parent) {
    qRegisterMetaType<InstallerEvent>("fcitx::voiceinput::InstallerEvent");
    qRegisterMetaType<InstallerRunner::Result>(
        "fcitx::voiceinput::InstallerRunner::Result");
}

InstallerRunner::~InstallerRunner() { cancelAndWait(); }

bool InstallerRunner::start(ModelKind kind, const QString &archivePath,
                            QString *error) {
    QStringList args{QStringLiteral("--model"), ModelKindInstallerArg(kind)};
    if (!archivePath.isEmpty()) {
        args << QStringLiteral("--archive") << archivePath;
    }

    if (!startProcess(args, error)) {
        return false;
    }

    if (error) {
        error->clear();
    }
    Q_EMIT started();
    return true;
}

void InstallerRunner::cancel() { requestCancel(kCancelKillDelayMs); }

void InstallerRunner::cancelAndWait(int graceMs) {
    cancelAndWaitInternal(graceMs);
}

void InstallerRunner::resetRunState() {
    QProcessRunner::resetRunState();
    killedByTimeout_ = false;
    sawResult_ = false;
    resultOk_ = false;
    resultPublished_ = false;
    resultDurabilityUnknown_ = false;
    resultPathStateUncertain_ = false;
    resultCancelled_ = false;
    resultErrorCode_.clear();
    resultDetail_.clear();
    resultVersionDir_.clear();
    lastResult_ = Result{};
}

void InstallerRunner::consumeStdoutLine(const QByteArray &line) {
    const auto text = QString::fromUtf8(line).trimmed();
    if (text.isEmpty()) {
        return;
    }

    const auto event = ParseInstallerLine(text);
    if (event.type == InstallerEventType::Result) {
        sawResult_ = true;
        resultOk_ = event.ok;
        resultPublished_ = event.published;
        resultDurabilityUnknown_ = event.durabilityUnknown;
        resultPathStateUncertain_ = event.pathStateUncertain;
        resultCancelled_ = event.cancelled;
        resultErrorCode_ = event.errorCode;
        resultDetail_ = event.detail;
        resultVersionDir_ = event.versionDir;
    }

    // 析构/关闭路径下只记录结果，不再向正在销毁的界面发信号。
    if (isShuttingDown()) {
        return;
    }

    Q_EMIT this->installerEvent(event);

    if (event.type == InstallerEventType::Log) {
        Q_EMIT logLine(text);
    }
}

void InstallerRunner::consumeStderrLine(const QString &text) {
    if (!text.isEmpty() && !isShuttingDown()) {
        Q_EMIT logLine(text);
    }
}

void InstallerRunner::consumeStderrRemainder(const QString &text) {
    if (!text.isEmpty() && !isShuttingDown()) {
        Q_EMIT logLine(text);
    }
}

void InstallerRunner::onProgramUnavailable(const QString &reason) {
    Result result;
    result.errorCode = QStringLiteral("installer_unavailable");
    result.message = reason;
    Q_EMIT finished(result);
}

QString InstallerRunner::onStartFailed(const QString &processError) {
    // 稳定错误码交给界面翻译；QProcess 的英文错误串只作为诊断日志。
    Result result;
    result.errorCode = QStringLiteral("installer_start_failed");
    result.message = processError;
    Q_EMIT finished(result);
    return result.errorCode;
}

void InstallerRunner::handleKillTimeout() {
    // 宽限期已过、安装器来不及报告 result：最终状态未知。
    killedByTimeout_ = true;
}

void InstallerRunner::buildFinalResult(int exitCode, int exitStatus,
                                       bool emitSignal) {
    Result result;
    result.exitCode = exitCode;
    result.versionDir = resultVersionDir_;

    if (cancelRequested() && !sawResult_ && killedByTimeout_) {
        // 用户取消且安装器被强杀：不宣称失败，也不宣称成功。
        result.ok = false;
        result.cancelled = true;
        result.outcomeUnknown = true;
        result.errorCode = QStringLiteral("cancelled_unconfirmed");
        result.message =
            QStringLiteral("installer killed before reporting final state");
        lastResult_ = result;
        if (emitSignal) {
            Q_EMIT finished(result);
        }
        return;
    }

    const bool normalExit = exitStatus == static_cast<int>(QProcess::NormalExit);
    if (!normalExit) {
        result.ok = false;
        result.cancelled = cancelRequested();
        // 取消后崩溃：既不能报成功，也不能断言"已干净取消"。
        result.outcomeUnknown = cancelRequested();
        result.errorCode = QStringLiteral("crashed");
        result.message = QStringLiteral("installer crashed");
        lastResult_ = result;
        if (emitSignal) {
            Q_EMIT finished(result);
        }
        return;
    }

    if (sawResult_) {
        result.ok = resultOk_;
        result.published = resultPublished_;
        result.durabilityUnknown = resultDurabilityUnknown_;
        result.pathStateUncertain = resultPathStateUncertain_;
        // 安装器已发布成功即便收到过取消也必须按成功处理，不得误报未安装；
        // 只有在失败时，用户取消意图才作为 cancelled 上报。
        result.cancelled = resultCancelled_ || (cancelRequested() && !resultOk_);
        result.errorCode = resultErrorCode_;
        result.message = resultDetail_;
        // 防御：安装器报 ok 但退出码非 0 时，以失败计（不宣称成功）。
        if (resultOk_ && exitCode != 0) {
            result.ok = false;
            result.errorCode = DescribeExitCode(exitCode);
        }
        lastResult_ = result;
        if (emitSignal) {
            Q_EMIT finished(result);
        }
        return;
    }

    // 没有 result：可能是信号或崩溃，绝不据此认为安装成功。
    result.ok = false;
    result.cancelled = cancelRequested() || exitCode == 5;
    if (result.cancelled) {
        result.errorCode = QStringLiteral("cancelled");
    } else if (exitCode == 0) {
        // 退出码 0 但没有 result：不宣称成功。
        result.errorCode = QStringLiteral("no_result");
    } else {
        result.errorCode = DescribeExitCode(exitCode);
    }
    result.message = QStringLiteral("installer exited without result event");
    lastResult_ = result;
    if (emitSignal) {
        Q_EMIT finished(result);
    }
}

} // namespace fcitx::voiceinput
