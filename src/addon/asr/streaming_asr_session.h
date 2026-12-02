#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcitx-utils/log.h>

#include "asr_session.h"
#include "utils/asr_worker_boundary.h"
#include "utils/pcm_convert.h"
#include "utils/thread_safe_queue.h"
#include "utils/ws_deadline.h"

namespace fcitx {

/// 流式 ASR 会话的公共线程/队列骨架。
///
/// 负责 StartWorker（异常边界 + workerDone）、FeedAudio 入队、End/Cancel 终止哨兵、
/// JoinWithTimeout 与析构。派生类只实现 WorkerLoop()：协议状态机、重连、
/// commit/flush 与终态去重语义（PublishFinal）仍由各 provider 保留。
class QueuedStreamingAsrSession : public AsrSession {
public:
    ~QueuedStreamingAsrSession() override {
        Cancel();
        JoinWithTimeout(std::chrono::seconds(5));
    }

    void StartWorker() override {
        if (state_->finished || workerThread_) return;
        auto self = std::static_pointer_cast<QueuedStreamingAsrSession>(
            shared_from_this());
        state_->workerDone.store(false, std::memory_order_release);
        workerThread_ = std::make_unique<std::thread>([self]() {
            RunAsrWorker(*self->state_, self->logTag_, self->errorCb_,
                         [self] { self->WorkerLoop(); },
                         [self] { self->PublishFinal({}); });
        });
    }

    void FeedAudio(const float* pcm, size_t frames) override {
        if (state_->cancelled || state_->finished) return;
        if (!audioChunks_) return;
        std::vector<int16_t> chunk(frames);
        for (size_t i = 0; i < frames; ++i) {
            chunk[i] = FloatToInt16(pcm[i]);
        }
        audioChunks_->Push(std::move(chunk));
    }

    void End() override {
        // 先武装 End 总预算，再置 finished：worker 可能在任一时刻观察到 finished，
        // 提前武装可保证它读到的预算已经生效。
        endBudget_.Arm();
        state_->finished = true;
        if (audioChunks_) audioChunks_->Push(std::vector<int16_t>());
    }

    void Cancel() override {
        state_->cancelled = true;
        if (audioChunks_) audioChunks_->Push(std::vector<int16_t>());
    }

    void JoinWithTimeout(std::chrono::milliseconds timeout) override {
        if (workerThread_ && workerThread_->joinable()) {
            if (workerThread_->get_id() == std::this_thread::get_id()) {
                // worker 持有最后一个会话引用时，析构会在自身线程执行，不能 join 自身。
                workerThread_->detach();
            } else if (WaitForWorkerCompletion(state_->workerDone, timeout)) {
                workerThread_->join();
            } else {
                FCITX_WARN() << logTag_ << " Join timeout session="
                             << state_->sessionId;
                workerThread_->detach();
            }
        }
        workerThread_.reset();
    }

protected:
    QueuedStreamingAsrSession(AsrSession::ErrorCallback errorCb,
                              uint64_t sessionId, const char* logTag)
        : logTag_(logTag) {
        state_->sessionId = sessionId;
        errorCb_ = std::move(errorCb);
        audioChunks_ =
            std::make_shared<ThreadSafeQueue<std::vector<int16_t>>>(512);
    }

    /// 协议主循环；由 RunAsrWorker 包裹，异常不得穿透线程边界。
    virtual void WorkerLoop() = 0;

    /// 会话终态的唯一发布点；provider 负责去重（如 finalPublished_ / terminal_）。
    virtual void PublishFinal(const std::string& transcript) = 0;

    const char* logTag_;
    std::shared_ptr<ThreadSafeQueue<std::vector<int16_t>>> audioChunks_;

    // End 路径总预算（跨线程：End() 武装，worker 读取）
    WsEndBudget endBudget_;
    // 建连中止条件（clientp 生命周期需覆盖 curl_easy_perform）
    WsAbort connectAbort_;

private:
    std::unique_ptr<std::thread> workerThread_;
};

} // namespace fcitx
