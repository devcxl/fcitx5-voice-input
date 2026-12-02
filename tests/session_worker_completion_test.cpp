#include <chrono>
#include <thread>

#include "asr/asr_session.h"

using namespace std::chrono_literals;

int main() {
    fcitx::AsrSession::State state;

    // 无 worker 的会话默认已完成：立即返回 true。
    if (!fcitx::WaitForWorkerCompletion(state.workerDone, 1ms)) return 1;

    // worker 启动后等待超时：返回 false，不误报完成。
    fcitx::MarkWorkerStarted(state);
    if (fcitx::WaitForWorkerCompletion(state.workerDone, 1ms)) return 1;

    // 零超时：只读当前状态并立即返回（未完成 → false）。
    if (fcitx::WaitForWorkerCompletion(state.workerDone, 0ms)) return 1;

    // 事件驱动：worker 置位后唤醒等待者，而不是等轮询间隔。
    std::thread worker([&state]() {
        std::this_thread::sleep_for(2ms);
        fcitx::MarkWorkerDone(state);
    });
    const bool observedCompletion =
        fcitx::WaitForWorkerCompletion(state.workerDone, 50ms);
    worker.join();
    if (!observedCompletion) return 1;

    // 已完成后再以零超时查询：立即返回 true。
    if (!fcitx::WaitForWorkerCompletion(state.workerDone, 0ms)) return 1;
}
