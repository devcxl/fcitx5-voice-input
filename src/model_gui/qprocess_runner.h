/*
 * SPDX-FileCopyrightText: 2026 fcitx5-voice-input contributors
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#ifndef _MODEL_GUI_QPROCESS_RUNNER_H_
#define _MODEL_GUI_QPROCESS_RUNNER_H_

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

class QProcess;
class QTimer;

namespace fcitx::voiceinput {

/// 子进程运行器公共基类。
///
/// 收敛 model_gui 中两个子进程使用者（安装器 / --check-model 检查器）
/// 完全相同的机械流程：
/// - 可执行性校验（绝对路径 + 存在 + 可执行）；
/// - QProcess 启动、通道分离与信号接线；
/// - stdout/stderr 按行分帧（跨块保留前缀、去除 CR、超长行兜底）；
/// - 取消（SIGTERM → 宽限 → SIGKILL）与阻塞收尾。
///
/// 协议解析、结果结构、错误文案与对外信号属于各自的使用语义，由子类实现：
/// - consumeStdoutLine() / consumeStderrLine()：处理一行输出；
/// - consumeStderrRemainder()：处理收尾时未以换行结束的 stderr 残余
///   （两者对残余的处理语义不同，故显式区分而不是强行合并）；
/// - buildFinalResult()：汇总结果、记录 lastResult 并按需发信号；
/// - onStartFailed()：构造子类自己的启动失败结果。
///
/// 线程/对象所有权不变：QProcess 与定时器都以本对象为 parent，
/// 运行在所属 QObject 线程的事件循环中。
class QProcessRunner : public QObject {
    Q_OBJECT
public:
    explicit QProcessRunner(QString program, QObject *parent = nullptr);
    ~QProcessRunner() override;

    QString program() const { return program_; }
    /// 程序路径是否可用（绝对路径 + 存在 + 可执行）。
    bool isProgramUsable(QString *reason = nullptr) const;
    bool isRunning() const;

protected:
    /// 启动一次运行：重入校验 → 可执行性校验 → 重置状态 → start →
    /// waitForStarted(3000)。任一步失败都已回滚 running_：
    /// - 可执行性不满足：调用 onProgramUnavailable()，error 写入具体原因；
    /// - 启动失败：调用 onStartFailed()，error 写入其返回的稳定错误码
    ///   （返回空串则不写）。
    bool startProcess(const QStringList &arguments, QString *error = nullptr);

    /// 请求取消：SIGTERM，killAfterMs 后仍在运行则 SIGKILL。
    /// 重复请求无效，避免多轮 terminate 与多颗 kill 定时器。
    void requestCancel(int killAfterMs);

    /// 阻塞式取消并等待退出（析构 / 关窗路径），保证不留孤儿进程。
    void cancelAndWaitInternal(int graceMs);

    /// 关闭定时器、回读残余输出，再交给 buildFinalResult() 收尾。
    /// 在 cancelAndWaitInternal() 的阻塞等待之后调用，确保终态事件不丢。
    void finishRun(int exitCode, int exitStatus, bool emitSignal);

    QProcess *process() const { return process_; }
    /// 正在关闭（析构 / 关窗）：子类应停止对外发信号，只记录结果。
    bool isShuttingDown() const { return shuttingDown_; }
    bool cancelRequested() const { return cancelRequested_; }

    /// 子类重置自己的一次性运行状态（基类缓冲区与标志已先行清空）。
    virtual void resetRunState();

    /// 子类额外定时器（如整体超时）的停止点；基类 kill 定时器已先行停止。
    virtual void stopAuxTimers() {}

    /// 一行 stdout（已去除行尾 CR，未 trim）。
    virtual void consumeStdoutLine(const QByteArray &line) = 0;
    /// 一行 stderr，已 trim；空行也会传入，由子类决定忽略。
    virtual void consumeStderrLine(const QString &text) = 0;
    /// 收尾时 stderr 缓冲区中未以换行结束的残余（已 trim，可能为空）。
    virtual void consumeStderrRemainder(const QString &text) = 0;

    /// 程序路径不可用（startProcess 已回滚，未改动任何运行状态）。
    /// 两个子类的可观测行为不同（一个发失败结果、一个静默），故留在子类。
    virtual void onProgramUnavailable(const QString &reason);

    /// 启动失败：子类构造自己的结果；返回稳定错误码供 startProcess 出参。
    virtual QString onStartFailed(const QString &processError) = 0;

    /// QProcess::finished 分发。默认忽略非运行中状态下的迟到信号。
    virtual void handleFinished(int exitCode, int exitStatus);
    /// QProcess::errorOccurred 分发；FailedToStart 立即收尾，CrashExit 交给
    /// finished() 统一处理。
    virtual void handleError(int error);
    /// 取消宽限期耗尽、即将 SIGKILL；子类可据此标记"最终状态未知"。
    virtual void handleKillTimeout() {}

    /// 结果映射（running_ 已置 false，输出已读尽）。
    virtual void buildFinalResult(int exitCode, int exitStatus,
                                  bool emitSignal) = 0;

private:
    void handleStdout();
    void handleStderr();
    void drainStdoutLines(bool flushRemainder);
    void drainStderrLines(bool flushRemainder);

    QString program_;
    QProcess *process_ = nullptr;
    QTimer *killTimer_ = nullptr;
    QByteArray stdoutBuffer_;
    QByteArray stderrBuffer_;
    bool running_ = false;
    bool cancelRequested_ = false;
    bool shuttingDown_ = false;
};

} // namespace fcitx::voiceinput

#endif // _MODEL_GUI_QPROCESS_RUNNER_H_
