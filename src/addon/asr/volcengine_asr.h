#pragma once

#include <cstdint>
#include <string>

#include "asr_engine.h"
#include "streaming_asr_session.h"

namespace fcitx {

class VolcengineAsrSession : public QueuedStreamingAsrSession {
public:
    VolcengineAsrSession(const AsrEngine::Config& config,
                         AsrSession::ErrorCallback errorCb,
                         uint64_t sessionId);

protected:
    void WorkerLoop() override;
    void PublishFinal(const std::string& transcript) override {
        if (state_->cancelled || finalPublished_) return;
        finalPublished_ = true;
        if (resultCb_) resultCb_(transcript, true, state_->sessionId);
    }

private:
    bool finalPublished_ = false; // worker-only, includes exceptional exits

    // Config snapshot (copied at construction, safe for worker)
    std::string endpoint_;
    std::string authMode_;
    std::string apiKey_;
    std::string appKey_;
    std::string accessKey_;
    std::string resourceId_;
    std::string modelName_;
    int chunkMs_ = 200;
    bool enableItN_ = true;
    bool enablePunc_ = true;
    bool enableDdc_ = false;
    bool enableNonstream_ = true;
    int endWindowMs_ = 800;
};

class VolcengineAsrEngine : public AsrEngine {
public:
    bool Init(const Config& config) override;
    AsrSessionStart StartSession() override;
    const char* Name() const override { return "volcengine"; }

private:
    Config config_;
};

} // namespace fcitx
