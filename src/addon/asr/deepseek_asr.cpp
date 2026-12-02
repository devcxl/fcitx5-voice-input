#include "deepseek_asr.h"

#include <ctime>

#include <curl/curl.h>
#include <fcitx-utils/log.h>
#include <json/json.h>

#include "protocol/deepseek_protocol.h"
#include "utils/curl_callbacks.h"
#include "utils/text_utils.h"
#include "utils/wav_encoder.h"

namespace fcitx {

// ── DeepseekAsrSession ───────────────────────────────────────

DeepseekAsrSession::DeepseekAsrSession(const AsrEngine::Config& config,
                                       AsrSession::ErrorCallback errorCb,
                                       uint64_t sessionId)
    : BatchAsrSession(std::move(errorCb), sessionId, "[voice-input:deepseek]") {
    apiEndpoint_ = config.apiEndpoint;
    apiKey_ = config.apiKey;

    FCITX_DEBUG() << "[voice-input:deepseek] Init session=" << sessionId
                  << " endpoint=" << apiEndpoint_;
}

void DeepseekAsrSession::Transcribe(std::vector<float> pcm) {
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

    text = TrimAsciiWhitespace(text);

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
    return StartSessionWith([this](uint64_t sid) {
        return std::make_shared<DeepseekAsrSession>(config_, errorCb_, sid);
    });
}

} // namespace fcitx
