#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "asr_engine.h"
#include "batch_asr_session.h"

namespace fcitx {

/// DeepSeek 同步 ASR 会话：整段语音在 End() 时以 multipart WAV 上传，
/// 服务端返回整段转写文本（API 不支持流式识别）。
class DeepseekAsrSession : public BatchAsrSession {
public:
    DeepseekAsrSession(const AsrEngine::Config& config,
                       AsrSession::ErrorCallback errorCb,
                       uint64_t sessionId);

protected:
    void Transcribe(std::vector<float> pcm) override;

private:
    std::string apiEndpoint_;
    std::string apiKey_;
};

class DeepseekAsrEngine : public AsrEngine {
public:
    bool Init(const Config& config) override;
    AsrSessionStart StartSession() override;
    const char* Name() const override { return "deepseek"; }

private:
    Config config_;
};

} // namespace fcitx
