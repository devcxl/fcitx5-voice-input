#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace fcitx {

/// worker 完成标志 + 等待原语（mutex + condition_variable）。
///
/// 置位与唤醒在同一个临界区内完成，join 等待者不会漏掉通知，因此不需要
/// 按固定间隔轮询。`store`/`load` 保留 atomic 形态以兼容尚未迁移到
/// `MarkWorkerStarted()`/`MarkWorkerDone()` 的写入点：任何 `store(true)`
/// 都会唤醒等待者，不存在“无通知的裸 store”。
class WorkerCompletion {
public:
    WorkerCompletion() = default;
    WorkerCompletion(const WorkerCompletion&) = delete;
    WorkerCompletion& operator=(const WorkerCompletion&) = delete;

    /// 置位并唤醒等待者。新代码请使用 MarkWorkerStarted/MarkWorkerDone。
    void store(bool value,
               std::memory_order order = std::memory_order_seq_cst) {
        // 持锁置位、解锁后通知：等待者持锁检查谓词后才进入 wait，
        // 置位方必须等其释放锁，二者不会交错，通知不会丢失。
        {
            std::lock_guard<std::mutex> lock(mutex_);
            done_.store(value, order);
        }
        completionCv_.notify_all();
    }

    bool load(std::memory_order order = std::memory_order_seq_cst) const {
        return done_.load(order);
    }

    /// 等待置位：完成返回 true，超时返回 false。
    /// timeout <= 0 时只读当前状态并立即返回（JoinWithTimeout(0ms) 语义）。
    bool Wait(std::chrono::milliseconds timeout) const {
        if (timeout <= std::chrono::milliseconds::zero()) {
            return done_.load(std::memory_order_acquire);
        }
        std::unique_lock<std::mutex> lock(mutex_);
        return completionCv_.wait_for(lock, timeout, [this] {
            return done_.load(std::memory_order_acquire);
        });
    }

private:
    mutable std::mutex mutex_;
    mutable std::condition_variable completionCv_;
    std::atomic<bool> done_{true};
};

inline bool WaitForWorkerCompletion(const WorkerCompletion& completed,
                                    std::chrono::milliseconds timeout) {
    return completed.Wait(timeout);
}

class AsrSession : public std::enable_shared_from_this<AsrSession> {
public:
    struct State {
        std::atomic<bool> cancelled{false};
        std::atomic<bool> finished{false};
        WorkerCompletion workerDone;
        uint64_t sessionId{0};
    };

    using ResultCallback =
        std::function<void(const std::string& text, bool isFinal,
                           uint64_t sessionId)>;
    using ErrorCallback = std::function<void(const std::string& error)>;

    virtual ~AsrSession() = default;

    virtual void FeedAudio(const float* pcm, size_t frames) = 0;
    virtual void End() = 0;
    virtual void Cancel() = 0;
    virtual void JoinWithTimeout(std::chrono::milliseconds timeout) = 0;

    /// Start worker thread. Must be called after shared_ptr exists.
    virtual void StartWorker() = 0;

    std::shared_ptr<State> GetState() const { return state_; }

    void SetResultCallback(ResultCallback cb) { resultCb_ = std::move(cb); }
    void SetErrorCallback(ErrorCallback cb) { errorCb_ = std::move(cb); }

protected:
    std::shared_ptr<State> state_ = std::make_shared<State>();
    ResultCallback resultCb_;
    ErrorCallback errorCb_;
};

/// worker 启动：清除完成标志（等待者继续阻塞，直到 MarkWorkerDone）。
inline void MarkWorkerStarted(AsrSession::State& state) {
    state.workerDone.store(false, std::memory_order_release);
}

/// worker 完成：置位完成标志并在同一路径唤醒 join 等待者。
/// 所有写入点（基类与引擎）都必须经过这里，不要裸 store。
inline void MarkWorkerDone(AsrSession::State& state) {
    state.workerDone.store(true, std::memory_order_release);
}

} // namespace fcitx
