#pragma once

#include <chrono>
#include <cstdint>
#include <string>

#include "asr_engine.h"
#include "streaming_asr_session.h"
#include "utils/realtime_commit_tracker.h"

namespace fcitx {

enum class RealtimeServerOutcome {
    Continue,
    FinalReceived,
    TransportFailure,
};

struct RealtimeServerDecision {
    bool stop = false;
    bool reconnect = false;
    bool publishFallback = false;
};

constexpr RealtimeServerDecision DecideRealtimeServerOutcome(
    RealtimeServerOutcome outcome, bool inputFinished) {
    if (outcome == RealtimeServerOutcome::FinalReceived) {
        return {.stop = true};
    }
    if (outcome == RealtimeServerOutcome::TransportFailure) {
        return inputFinished
                   ? RealtimeServerDecision{.stop = true,
                                            .publishFallback = true}
                   : RealtimeServerDecision{.reconnect = true};
    }
    return {};
}

class RealtimeTerminalState {
public:
    bool TryMarkPublished() {
        if (published_) return false;
        published_ = true;
        return true;
    }

    bool IsPublished() const { return published_; }

private:
    bool published_ = false;
};

/// OpenAI Realtime 流式实时转录会话。
///
/// 与 VolcengineAsrSession 结构对齐：StartWorker 即建 WS 持久连接，
/// FeedAudio 转 int16 入队，worker 线程内做 16k→24k 重采样、base64 推送、
/// 解析 delta/completed 事件。支持周期性 commit 兜底与断线重连（保持 sessionId）。
class RealtimeAsrSession : public QueuedStreamingAsrSession {
public:
    RealtimeAsrSession(const AsrEngine::Config& config,
                       AsrSession::ErrorCallback errorCb,
                       uint64_t sessionId);

protected:
    void WorkerLoop() override;
    void PublishFinal(const std::string& transcript) override {
        if (state_->cancelled || !terminal_.TryMarkPublished()) return;
        if (resultCb_) resultCb_(transcript, true, state_->sessionId);
    }

private:
    RealtimeTerminalState terminal_; // worker-only, includes exceptional exits

    // Config snapshot (copied at construction, safe for worker)
    std::string endpoint_;
    std::string apiKey_;
    std::string modelName_;
    std::string language_;
    int commitIntervalMs_ = 5000;
    static constexpr int kMaxReconnectAttempts = 3;
    static constexpr std::chrono::seconds kSessionMaxDuration = std::chrono::seconds(30 * 60);
};

class RealtimeAsrEngine : public AsrEngine {
public:
    bool Init(const Config& config) override;
    AsrSessionStart StartSession() override;
    const char* Name() const override { return "realtime"; }

private:
    Config config_;
};

} // namespace fcitx
