#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <fcitx-utils/log.h>

#include "asr_session.h"

namespace fcitx {

/// 整段上传型 ASR 会话的生命周期基类（OpenAI 兼容 / DeepSeek）。
///
/// 负责 FeedAudio 缓冲、End() 后的 worker 线程、取消、join 与析构；
/// 派生类只实现 Transcribe()，在 worker 线程内完成 provider 请求与结果上报。
class BatchAsrSession : public AsrSession {
public:
    ~BatchAsrSession() override {
        Cancel();
        JoinWithTimeout(std::chrono::seconds(5));
    }

    void FeedAudio(const float* pcm, size_t frames) override {
        if (state_->cancelled) return;
        std::lock_guard<std::mutex> lock(bufferMutex_);
        pcmBuffer_.insert(pcmBuffer_.end(), pcm, pcm + frames);
    }

    void End() override {
        state_->finished = true;
        std::vector<float> buffer;
        {
            std::lock_guard<std::mutex> lock(bufferMutex_);
            if (pcmBuffer_.empty()) return;
            buffer.swap(pcmBuffer_);
        }
        // 用 shared_from_this 保活会话：worker 线程可能因慢网络在 JoinWithTimeout
        // 超时后被 detach，此时会话对象仍必须存活，否则成员访问构成 use-after-free。
        auto self = std::static_pointer_cast<BatchAsrSession>(shared_from_this());
        state_->workerDone.store(false, std::memory_order_release);
        workerThread_ = std::make_unique<std::thread>(
            [self, buf = std::move(buffer)]() mutable {
                self->Transcribe(std::move(buf));
                self->state_->workerDone.store(true, std::memory_order_release);
            });
    }

    void Cancel() override { state_->cancelled = true; }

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

    void StartWorker() override {}  // 整段上传型后端只在 End() 时启动 worker。

protected:
    BatchAsrSession(AsrSession::ErrorCallback errorCb, uint64_t sessionId,
                    const char* logTag)
        : logTag_(logTag) {
        state_->sessionId = sessionId;
        errorCb_ = std::move(errorCb);
    }

    /// worker 线程入口：整段音频的 provider 请求与结果上报。
    virtual void Transcribe(std::vector<float> pcm) = 0;

private:
    const char* logTag_;
    std::vector<float> pcmBuffer_;
    std::mutex bufferMutex_;
    std::unique_ptr<std::thread> workerThread_;
};

} // namespace fcitx
