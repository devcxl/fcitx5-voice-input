#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "llm/llm_client.h"
#include "pipeline/ordered_result_buffer.h"
#include "types.h"
#include "utils/thread_safe_queue.h"

namespace fcitx {

// 管理异步 ASR/LLM 回调的完整共享状态，允许其安全晚于 Pipeline 退出。
class ResultCoordinator final
    : public std::enable_shared_from_this<ResultCoordinator> {
public:
    using ResultCallback = std::function<void(const std::string& text)>;

    /// maxStall：保序闸门中单个语音段的最大停滞时长（见 OrderedResultBuffer）。
    explicit ResultCoordinator(
        std::chrono::milliseconds maxStall = OrderedResultBuffer::kDefaultMaxStall)
        : orderedResults_(maxStall) {}

    struct SessionMetadata {
        uint64_t generation = 0;
        uint64_t utteranceId = 0;
    };

    void Start(uint64_t firstUtteranceId, uint64_t generation);
    /// 运行中轮换 generation（后端/引擎热切换，见 VoiceInputEngine::DropAsrEngine）：
    /// 丢弃旧 generation 的在途会话、保序缓冲与结果队列，并取消旧代次 LLM 请求；
    /// 保留当前 accepting 状态与 utteranceId 序列，后续会话按新 generation 接受。
    /// nextUtteranceId 必须与下一次 Begin 分配的 utteranceId 一致。
    void RotateGeneration(uint64_t nextUtteranceId, uint64_t generation);
    void Pause(uint64_t nextUtteranceId);
    void Close(uint64_t nextUtteranceId);

    // 回调必须短小，且不得递归调用 Close()。
    void SetResultCallback(ResultCallback callback);
    void SetLLMClient(std::shared_ptr<LLMClient> client);
    void SetLLMStream(bool stream);

    void RegisterSession(uint64_t sessionId, SessionMetadata metadata);
    /// 放行停滞的队首语音段（下推一条超时错误结果）。由 Pipeline 的 ASR 分发循环
    /// 周期性调用：若被阻塞段此后不再有新回调，就没有提交动作能触发检查。
    void ExpireStale();
    void SkipSession(uint64_t sessionId);
    void SkipUtterance(uint64_t utteranceId);
    void SkipAllSessions();
    void HandleAsrResult(const std::string& text, bool isFinal,
                         uint64_t sessionId);

    ThreadSafeQueue<AsrResult>& ResultQueue() { return resultQueue_; }

private:
    struct ResultContext {
        SessionMetadata metadata;
        std::shared_ptr<LLMClient> llmClient;
        bool llmStream = true;
    };

    std::optional<ResultContext> TakeContext(uint64_t sessionId, bool isFinal);
    void HandleFinal(const std::string& text, uint64_t sessionId,
                     const ResultContext& context);
    void Refine(const std::string& text, uint64_t sessionId,
                const ResultContext& context);
    void RefineStream(const std::string& text, uint64_t sessionId,
                      const ResultContext& context);
    void Submit(AsrResult result, bool terminal);
    std::optional<std::string> EnqueueLocked(std::vector<AsrResult> ready);
    std::shared_ptr<LLMClient> DeactivateLocked(uint64_t nextUtteranceId,
                                                bool permanently);

    void Notify(const std::string& text);
    void FinishNotification();
    void CloseNotifications();

    std::mutex mutex_;
    bool accepting_ = false;
    bool closed_ = false;
    uint64_t generation_ = 0;
    std::unordered_map<uint64_t, SessionMetadata> sessions_;
    OrderedResultBuffer orderedResults_;
    ThreadSafeQueue<AsrResult> resultQueue_;
    std::shared_ptr<LLMClient> llmClient_;
    bool llmStream_ = true;

    std::mutex callbackMutex_;
    std::condition_variable callbackCv_;
    ResultCallback resultCallback_;
    bool callbacksOpen_ = true;
    size_t callbacksInFlight_ = 0;
};

} // namespace fcitx
