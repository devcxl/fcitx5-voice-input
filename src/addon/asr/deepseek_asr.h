#pragma once

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "asr_engine.h"
#include "asr_session.h"

namespace fcitx {

/// DeepSeek 同步 ASR 会话：整段语音在 End() 时以 multipart WAV 上传，
/// 服务端返回整段转写文本（API 不支持流式识别）。
class DeepseekAsrSession : public AsrSession {
public:
    DeepseekAsrSession(const AsrEngine::Config& config,
                       AsrSession::ErrorCallback errorCb,
                       uint64_t sessionId);
    ~DeepseekAsrSession() override;

    void FeedAudio(const float* pcm, size_t frames) override;
    void End() override;
    void Cancel() override;
    void JoinWithTimeout(std::chrono::milliseconds timeout) override;
    void StartWorker() override;

private:
    void TranscribeWorker(std::vector<float> pcm);

    std::string apiEndpoint_;
    std::string apiKey_;
    std::vector<float> pcmBuffer_;
    std::mutex bufferMutex_;
    std::unique_ptr<std::thread> workerThread_;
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
