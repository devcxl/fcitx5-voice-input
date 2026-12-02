#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "asr_engine.h"
#include "batch_asr_session.h"

namespace fcitx {

class OpenaiAsrSession : public BatchAsrSession {
public:
    OpenaiAsrSession(const AsrEngine::Config& config,
                     AsrSession::ErrorCallback errorCb,
                     uint64_t sessionId);

protected:
    void Transcribe(std::vector<float> pcm) override;

private:
    std::string apiEndpoint_;
    std::string apiKey_;
    std::string modelName_;
    std::string language_;
    std::string apiMode_;
    bool enableItn_{true};
};

class OpenaiAsrEngine : public AsrEngine {
public:
    bool Init(const Config& config) override;
    AsrSessionStart StartSession() override;
    const char* Name() const override { return "openai-compat"; }

private:
    Config config_;
};

} // namespace fcitx
