#include "session_reaper.h"

#include <chrono>

using namespace std::chrono_literals;

namespace fcitx {

SessionReaper::SessionReaper() {
    running_ = true;
    thread_ = std::make_unique<std::thread>(&SessionReaper::ReaperLoop, this);
}

SessionReaper::~SessionReaper() {
    running_ = false;
    reapQueue_.Push(nullptr);
    if (thread_ && thread_->joinable()) thread_->join();

    // ReaperLoop 退出后队列中仍可能残留会话：由调用线程 best-effort 收敛。
    // 只做 Cancel + 零超时 Join，禁止在调用线程内联执行无界析构。
    while (auto session = reapQueue_.TryPop()) {
        if (!*session) continue;
        (*session)->Cancel();
        (*session)->JoinWithTimeout(0ms);
    }
}

void SessionReaper::Add(std::shared_ptr<AsrSession> session) {
    reapQueue_.Push(std::move(session));
}

void SessionReaper::ReaperLoop() {
    while (running_) {
        auto session = reapQueue_.Pop();
        // nullptr 是析构路径入队的退出哨兵
        if (!session) break;

        uint64_t sid = session->GetState()->sessionId;
        FCITX_DEBUG() << "[voice-input:reaper] Joining session " << sid;
        session->JoinWithTimeout(15s);
        FCITX_DEBUG() << "[voice-input:reaper] Released session " << sid;
    }
}

} // namespace fcitx
