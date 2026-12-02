#include "volcengine_asr.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

#include <curl/curl.h>
#include <fcitx-utils/log.h>

#include "protocol/volcengine_protocol.h"
#include "utils/curl_resources.h"
#include "utils/pcm_convert.h"
#include "utils/ws_connect.h"
#include "utils/ws_frame_receiver.h"
#include "utils/ws_frame_sender.h"

using namespace std::chrono_literals;

namespace fcitx {
namespace {

constexpr int kVolcengineSampleRate = 16000;
constexpr const char* kLogTag = "[voice-input:volcengine]";

using namespace volcengine_protocol;

// 只捕获首个 X-Tt-Logid 响应头：不累积整份响应头，非目标行零拷贝跳过。
// libcurl 每次回调传入一条完整头行（含行尾，最长 CURL_MAX_HTTP_HEADER），
// 因此无需跨回调拼接；异常不得跨越 C 回调 ABI，交由调用方按短写处理。
struct LogIdCapture {
    std::string value;
    bool found = false;

    size_t OnHeader(const char* data, size_t length) noexcept {
        try {
            if (!found) CaptureLines(data, length);
        } catch (...) {
            return 0;  // 短写让 curl 中止传输，异常不外泄
        }
        return length;
    }

private:
    static char LowerAscii(char c) noexcept {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }

    void CaptureLines(const char* data, size_t length) {
        constexpr std::string_view kName = "X-Tt-Logid";
        size_t pos = 0;
        while (pos < length && !found) {
            const char* line = data + pos;
            const char* newline = static_cast<const char*>(
                std::memchr(line, '\n', length - pos));
            const size_t segment =
                newline ? static_cast<size_t>(newline - line) : length - pos;
            size_t lineLength = segment;
            // 回调行含终止符：\r\n 去掉 \r，裸 \n 已在切分时去掉。
            while (lineLength > 0 && line[lineLength - 1] == '\r') --lineLength;

            // 头名大小写不敏感；名字后必须紧跟冒号，避免匹配到其他头的值。
            if (lineLength > kName.size() && line[kName.size()] == ':') {
                bool matches = true;
                for (size_t i = 0; i < kName.size(); ++i) {
                    if (LowerAscii(line[i]) != LowerAscii(kName[i])) {
                        matches = false;
                        break;
                    }
                }
                if (matches) {
                    size_t valuePos = kName.size() + 1;
                    while (valuePos < lineLength && line[valuePos] == ' ') ++valuePos;
                    value.assign(line + valuePos, lineLength - valuePos);
                    found = true;
                }
            }

            if (!newline) return;
            pos += segment + 1;
        }
    }
};

enum class RecvStatus { Ok, Again, Skipped, Closed, Error };

// 发送一帧二进制 WS 消息；上游不读 socket 时有界失败（issue #42）。
bool SendWebSocketBinary(CURL* curl, const uint8_t* data, size_t length,
                         const WsAbort& abort,
                         WsDeadline deadline = WsDeadline{}) {
    return SendWsMessage(curl, data, length, CURLWS_BINARY, abort, kLogTag,
                         deadline);
}

RecvStatus ReceiveWebSocketFrame(CURL* curl, WsFrameReceiver& receiver,
                                std::vector<uint8_t>& frame) {
    const WsMessageStatus r = ReceiveWsMessage(curl, receiver, kLogTag);
    if (r == WsMessageStatus::Ok) {
        frame = receiver.Bytes();
        return RecvStatus::Ok;
    }
    if (r == WsMessageStatus::Skipped) {
        frame.clear();
        return RecvStatus::Skipped;
    }
    if (r == WsMessageStatus::Again) return RecvStatus::Again;
    if (r == WsMessageStatus::Closed) return RecvStatus::Closed;
    return RecvStatus::Error;
}

} // namespace

// ── VolcengineAsrSession ──────────────────────────────────────

VolcengineAsrSession::VolcengineAsrSession(const AsrEngine::Config& config,
                                           AsrSession::ErrorCallback errorCb,
                                           uint64_t sessionId)
    : QueuedStreamingAsrSession(std::move(errorCb), sessionId, kLogTag) {
    endpoint_ = config.apiEndpoint.empty()
                    ? "wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_async"
                    : config.apiEndpoint;
    authMode_ = config.authMode.empty() ? "api_key" : config.authMode;
    apiKey_ = config.apiKey;
    appKey_ = config.appKey;
    accessKey_ = config.accessKey;
    resourceId_ = config.resourceId.empty() ? "volc.seedasr.sauc.duration" : config.resourceId;
    modelName_ = config.modelName.empty() ? "bigmodel" : config.modelName;
    chunkMs_ = std::clamp(config.chunkMs, 100, 200);
    enableItN_ = config.volcengineEnableItn;
    enablePunc_ = config.enablePunc;
    enableDdc_ = config.enableDdc;
    enableNonstream_ = config.enableNonstream;
    endWindowMs_ = std::clamp(config.endWindowMs, 200, 3000);

    bool valid = true;
    if (authMode_ == "api_key") {
        if (apiKey_.empty()) { valid = false; }
    } else if (authMode_ == "app_access_key") {
        if (appKey_.empty() || accessKey_.empty()) { valid = false; }
    }

    if (!valid) {
        state_->finished = true;
        if (errorCb_) errorCb_("Volcengine credentials not configured");
        if (resultCb_) resultCb_("", true, state_->sessionId);
        return;
    }

    FCITX_DEBUG() << "[voice-input:volcengine] Init session=" << sessionId
                 << " endpoint=" << endpoint_
                 << " apiKey=" << MaskSecret(apiKey_)
                 << " appKey=" << MaskSecret(appKey_)
                 << " accessKey=" << MaskSecret(accessKey_);
}

void VolcengineAsrSession::WorkerLoop() {
    uint64_t sid = state_->sessionId;
    auto audioChunks = audioChunks_;  // keep queue alive
    auto cb = resultCb_;
    auto ecb = errorCb_;
    auto reportError = [&](const std::string& message) {
        NotifyAsrError(ecb, message, kLogTag, sid);
    };

    const size_t chunkSamples = static_cast<size_t>(kVolcengineSampleRate * chunkMs_ / 1000);

    // curl cleanup may invoke its callbacks. Their state and headers must
    // outlive the handle, including exception unwinding before connect ends.
    LogIdCapture logIdCapture;
    CurlHeaders headers;
    CurlHandle connection(curl_easy_init());
    CURL* curl = connection.get();
    if (!curl) {
        reportError("Failed to init curl");
        PublishFinal({});
        return;
    }

    std::string requestId = GenerateRequestId();
    bool headersOk = true;
    auto addHeader = [&](const std::string& h) {
        if (headersOk) headersOk = headers.Append(h);
    };
    addHeader("X-Api-Resource-Id: " + resourceId_);
    addHeader("X-Api-Request-Id: " + requestId);
    addHeader("X-Api-Connect-Id: " + requestId);
    addHeader("X-Api-Sequence: -1");
    if (authMode_ == "api_key") {
        addHeader("X-Api-Key: " + apiKey_);
    } else {
        addHeader("X-Api-App-Key: " + appKey_);
        addHeader("X-Api-Access-Key: " + accessKey_);
    }
    if (!headersOk) {
        reportError("Failed to allocate curl headers");
        PublishFinal({});
        return;
    }

    // 建连也响应 finished：End() 后重试连接没有意义，应立即交出终态
    connectAbort_ = WsAbort::CancelOrFinished(state_->cancelled, state_->finished);
    ConfigureWsConnect(curl, endpoint_.c_str(), headers.Get(), connectAbort_);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION,
                     +[](char* buf, size_t s, size_t n, void* u) noexcept -> size_t {
                         return static_cast<LogIdCapture*>(u)->OnHeader(buf, s * n);
                     });
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &logIdCapture);

    CURLcode connectResult = curl_easy_perform(curl);

    if (state_->cancelled) {
        if (connectResult != CURLE_OK) {
            FCITX_DEBUG() << "[voice-input:volcengine] Connect failed (cancelled): "
                         << curl_easy_strerror(connectResult);
        } else {
            FCITX_DEBUG() << "[voice-input:volcengine] Cancelled during connect";
        }
        return;
    }

    if (connectResult != CURLE_OK) {
        FCITX_ERROR() << "[voice-input:volcengine] WS connect failed: "
                      << curl_easy_strerror(connectResult);
        reportError("Volcengine connect failed: " + std::string(curl_easy_strerror(connectResult)));
        PublishFinal({});
        return;
    }

    const std::string& logId = logIdCapture.value;
    FCITX_INFO() << "[voice-input:volcengine] WS connected session=" << sid << " logId=" << logId;

    // Send full client request
    auto compressedRequest = GzipCompress(BuildRequest(
        modelName_, enableItN_, enablePunc_, enableDdc_, enableNonstream_, endWindowMs_));
    if (compressedRequest.empty()) {
        reportError("Failed to gzip request");
        PublishFinal({});
        CloseWebSocket(curl, kLogTag);
        return;
    }

    auto requestFrame = BuildFrame(kMsgFullClientRequest, kFlagNoSequence,
                                   kSerializationJson, kCompressionGzip, compressedRequest);
    if (!SendWebSocketBinary(curl, requestFrame.data(), requestFrame.size(),
                             WsAbort::CancelOnly(state_->cancelled))) {
        reportError("Failed to send request");
        PublishFinal({});
        return;
    }

    // Main streaming loop
    std::vector<int16_t> pendingAudio;
    std::string latestText;
    bool gotFinal = false;
    WsFrameReceiver receiver(CURLWS_BINARY);

    auto handleResponses = [&](std::chrono::milliseconds timeout) {
        auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!state_->cancelled && std::chrono::steady_clock::now() < deadline) {
            std::vector<uint8_t> rawFrame;
            RecvStatus r = ReceiveWebSocketFrame(curl, receiver, rawFrame);
            if (r == RecvStatus::Again) { std::this_thread::sleep_for(10ms); continue; }
            if (r == RecvStatus::Skipped) continue;
            if (r == RecvStatus::Closed) { gotFinal = true; return; }
            if (r == RecvStatus::Error) { reportError("WS recv error"); gotFinal = true; return; }

            ServerResponse response;
            if (!ParseServerResponse(rawFrame, response)) {
                reportError("Invalid Volcengine response");
                latestText.clear();
                gotFinal = true; return;
            }
            if (response.type == ResponseType::Ignored) continue;
            if (response.type == ResponseType::Error) {
                reportError(response.error);
                latestText.clear();
                gotFinal = true; return;
            }

            const std::string& text = response.text;
            if (!text.empty() && text != latestText) {
                latestText = text;
                if (cb) cb(text, false, sid);
            }
            if (response.isFinal) {
                gotFinal = true; return;
            }
        }
    };

    while (!state_->cancelled && !gotFinal) {
        std::vector<int16_t> chunk;
        bool hasChunk = audioChunks->TryPop(chunk);
        if (hasChunk && chunk.empty() && state_->finished) {
            // End 路径：结束帧与 wait 共用一份预算，保证 worker 能在
            // SessionReaper 的 15s JoinWithTimeout 之前返回（issue #42）。
            const WsDeadline endBudget = endBudget_.Deadline();
            if (!pendingAudio.empty()) {
                auto compressed = GzipCompress(
                    reinterpret_cast<const uint8_t*>(pendingAudio.data()),
                    pendingAudio.size() * sizeof(int16_t));
                if (!compressed.empty()) {
                    auto frame = BuildFrame(kMsgAudioOnlyRequest, kFlagFinalNoSequence,
                                            kSerializationNone, kCompressionGzip, compressed);
                    SendWebSocketBinary(curl, frame.data(), frame.size(),
                                        WsAbort::CancelOnly(state_->cancelled),
                                        endBudget);
                }
            } else {
                auto frame = BuildFrame(kMsgAudioOnlyRequest, kFlagFinalNoSequence,
                                        kSerializationNone, kCompressionNone, {});
                SendWebSocketBinary(curl, frame.data(), frame.size(),
                                        WsAbort::CancelOnly(state_->cancelled),
                                        endBudget);
            }
            while (!state_->cancelled && !gotFinal && !endBudget.Expired())
                handleResponses(50ms);
            break;
        }
        if (hasChunk && !chunk.empty())
            pendingAudio.insert(pendingAudio.end(), chunk.begin(), chunk.end());

        if (pendingAudio.size() >= chunkSamples && !state_->cancelled) {
            size_t sendSize = (pendingAudio.size() / chunkSamples) * chunkSamples;
            auto compressed = GzipCompress(
                reinterpret_cast<const uint8_t*>(pendingAudio.data()),
                sendSize * sizeof(int16_t));
            if (!compressed.empty()) {
                auto frame = BuildFrame(kMsgAudioOnlyRequest, kFlagNoSequence,
                                        kSerializationNone, kCompressionGzip, compressed);
                SendWebSocketBinary(curl, frame.data(), frame.size(),
                                    WsAbort::CancelOrFinished(
                                        state_->cancelled, state_->finished));
            }
            pendingAudio.erase(pendingAudio.begin(), pendingAudio.begin() + sendSize);
            handleResponses(20ms);
        } else if (!hasChunk) {
            handleResponses(20ms);
            std::this_thread::sleep_for(5ms);
        }
    }

    CloseWebSocket(curl, kLogTag);
    connection.reset();

    if (state_->cancelled) {
        FCITX_DEBUG() << "[voice-input:volcengine] Cancelled session=" << sid;
        return;
    }
    if (latestText.empty()) {
        FCITX_WARN() << "[voice-input:volcengine] Empty transcript session=" << sid;
        PublishFinal({});
        return;
    }
    // 故障诊断保留会话与长度，不记录用户转写内容。
    FCITX_DEBUG() << "[voice-input:volcengine] final session=" << sid
                  << " len=" << latestText.size();
    PublishFinal(latestText);
}

// ── VolcengineAsrEngine ──────────────────────────────────────

bool VolcengineAsrEngine::Init(const Config& config) {
    config_ = config;
    return true;
}

AsrSessionStart VolcengineAsrEngine::StartSession() {
    return StartSessionWith([this](uint64_t sid) {
        return std::make_shared<VolcengineAsrSession>(config_, errorCb_, sid);
    });
}

} // namespace fcitx
