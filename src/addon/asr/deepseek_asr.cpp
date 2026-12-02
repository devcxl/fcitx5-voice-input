#include "deepseek_asr.h"

#include <chrono>
#include <ctime>
#include <mutex>
#include <thread>

#include <curl/curl.h>
#include <fcitx-utils/log.h>
#include <json/json.h>

#include "protocol/deepseek_protocol.h"
#include "utils/curl_callbacks.h"
#include "utils/wav_encoder.h"

using namespace std::chrono_literals;

namespace fcitx {

// ── DeepseekAsrSession ───────────────────────────────────────

DeepseekAsrSession::DeepseekAsrSession(const AsrEngine::Config& config,
                                       AsrSession::ErrorCallback errorCb,
                                       uint64_t sessionId) {
    state_->sessionId = sessionId;
    errorCb_ = std::move(errorCb);
    apiEndpoint_ = config.apiEndpoint;
    apiKey_ = config.apiKey;

    FCITX_DEBUG() << "[voice-input:deepseek] Init session=" << sessionId
                  << " endpoint=" << apiEndpoint_;
}

void DeepseekAsrSession::StartWorker() {
    // 与 OpenAI Whisper 模式一致：整段音频只在 End() 时上传。
}

DeepseekAsrSession::~DeepseekAsrSession() {
    Cancel();
    JoinWithTimeout(5s);
}

void DeepseekAsrSession::FeedAudio(const float* pcm, size_t frames) {
    if (state_->cancelled) return;
    std::lock_guard<std::mutex> lock(bufferMutex_);
    pcmBuffer_.insert(pcmBuffer_.end(), pcm, pcm + frames);
}

void DeepseekAsrSession::End() {
    state_->finished = true;
    std::vector<float> buffer;
    {
        std::lock_guard<std::mutex> lock(bufferMutex_);
        if (pcmBuffer_.empty()) return;
        buffer.swap(pcmBuffer_);
    }
    // 用 shared_from_this 保活会话：worker 线程可能因慢网络在 JoinWithTimeout
    // 超时后被 detach，此时会话对象仍必须存活，否则成员访问构成 use-after-free。
    auto self = std::static_pointer_cast<DeepseekAsrSession>(shared_from_this());
    state_->workerDone.store(false, std::memory_order_release);
    workerThread_ = std::make_unique<std::thread>(
        [self, buf = std::move(buffer)]() mutable {
            self->TranscribeWorker(std::move(buf));
            self->state_->workerDone.store(true, std::memory_order_release);
        });
}

void DeepseekAsrSession::Cancel() { state_->cancelled = true; }

void DeepseekAsrSession::JoinWithTimeout(std::chrono::milliseconds timeout) {
    if (workerThread_ && workerThread_->joinable()) {
        if (workerThread_->get_id() == std::this_thread::get_id()) {
            // worker 持有最后一个会话引用时，析构会在自身线程执行，不能 join 自身。
            workerThread_->detach();
        } else if (WaitForWorkerCompletion(state_->workerDone, timeout)) {
            workerThread_->join();
        } else {
            FCITX_WARN() << "[voice-input:deepseek] Join timeout session="
                         << state_->sessionId;
            workerThread_->detach();
        }
    }
    workerThread_.reset();
}

void DeepseekAsrSession::TranscribeWorker(std::vector<float> pcm) {
    auto state = state_; // capture shared_ptr

    const std::vector<uint8_t> wavData = FloatPcmToWav(pcm.data(), pcm.size());

    std::string endpoint = apiEndpoint_;
    if (!endpoint.empty() && endpoint.back() != '/') {
        endpoint += '/';
    }
    endpoint += "tools/asr";

    CURL* curl = curl_easy_init();
    if (!curl) {
        if (errorCb_) errorCb_("Failed to init curl");
        if (resultCb_) resultCb_("", true, state->sessionId);
        return;
    }

    const std::string boundary = "----VoiceInputDeepseekBoundary" +
                                 std::to_string(time(nullptr)) + "-" +
                                 std::to_string(state->sessionId);
    const std::string body =
        deepseek_protocol::BuildMultipartBody(wavData, boundary);

    struct curl_slist* headers = nullptr;
    const std::string contentType =
        "Content-Type: multipart/form-data; boundary=" + boundary;
    headers = curl_slist_append(headers, contentType.c_str());
    if (!apiKey_.empty()) {
        const std::string authHeader = "Authorization: Bearer " + apiKey_;
        headers = curl_slist_append(headers, authHeader.c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, endpoint.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(body.size()));

    std::string response;
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "fcitx5-voice-input/0.1.0");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    // Cancel() 后立即中断在途传输，避免 JoinWithTimeout 超时 detach。
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, CancelProgressCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &state->cancelled);

    FCITX_DEBUG() << "[voice-input:deepseek] Request endpoint=" << endpoint
                  << " audio_frames=" << pcm.size()
                  << " wav_bytes=" << wavData.size()
                  << " body_size=" << body.size();

    CURLcode res = curl_easy_perform(curl);

    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (state->cancelled) {
        FCITX_DEBUG() << "[voice-input:deepseek] Cancelled session="
                      << state->sessionId;
        return;
    }

    if (res != CURLE_OK) {
        FCITX_ERROR() << "[voice-input:deepseek] HTTP request failed: "
                      << curl_easy_strerror(res) << " HTTP=" << httpCode;
        if (errorCb_) {
            errorCb_("DeepSeek request failed: " +
                     std::string(curl_easy_strerror(res)));
        }
        if (resultCb_) resultCb_("", true, state->sessionId);
        return;
    }

    // 服务端返回整段结果：{"request_id", "text", "duration_ms"}。
    std::string text;
    std::string requestId;
    int64_t durationMs = 0;
    try {
        Json::Value json;
        Json::Reader reader;
        if (reader.parse(response, json) && json.isObject()) {
            text = json.get("text", Json::Value("")).asString();
            requestId = json.get("request_id", Json::Value("")).asString();
            durationMs = json.get("duration_ms", Json::Value(0)).asInt64();
        }
    } catch (...) {
        // 解析失败按空结果处理（HTTP 状态码见下方日志）。
    }

    FCITX_DEBUG() << "[voice-input:deepseek] Response HTTP=" << httpCode
                  << " body_len=" << response.size()
                  << " request_id=" << requestId
                  << " duration_ms=" << durationMs;

    if (text.empty()) {
        // 不打印响应正文：避免回显音频相关内容。HTTP 状态码足以定位
        // 400/408/413/429/503/504 等错误。
        FCITX_WARN() << "[voice-input:deepseek] Empty response HTTP="
                     << httpCode;
        if (resultCb_) resultCb_("", true, state->sessionId);
        return;
    }

    text.erase(0, text.find_first_not_of(" \t\n\r"));
    text.erase(text.find_last_not_of(" \t\n\r") + 1);

    // 转写文本属敏感个人信息，日志仅记录长度而非内容（PRD R-23）。
    FCITX_DEBUG() << "[voice-input:deepseek] final session="
                  << state->sessionId << " len=" << text.size();
    if (resultCb_) resultCb_(text, true, state->sessionId);
}

// ── DeepseekAsrEngine ────────────────────────────────────────

bool DeepseekAsrEngine::Init(const Config& config) {
    config_ = config;
    return true;
}

AsrSessionStart DeepseekAsrEngine::StartSession() {
    uint64_t sid;
    std::optional<uint64_t> cancelledSessionId;
    {
        std::lock_guard<std::mutex> lock(sessionsMutex_);
        cancelledSessionId = CancelOldestSessionIfLimitReachedLocked();
        sid = NextSessionId();
    }

    auto session = std::make_shared<DeepseekAsrSession>(config_, errorCb_, sid);
    session->SetResultCallback(resultCb_);

    {
        std::lock_guard<std::mutex> lock(sessionsMutex_);
        sessions_[sid] = session;
    }
    return {std::move(session), cancelledSessionId};
}

} // namespace fcitx
