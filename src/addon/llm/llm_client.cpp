#include "llm_client.h"

#include <chrono>
#include <cstring>
#include <string>

#include <curl/curl.h>
#include <json/json.h>

#include <fcitx-utils/log.h>

namespace fcitx {

namespace {

size_t WriteCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* response = static_cast<std::string*>(userp);
    size_t total = size * nmemb;
    response->append(static_cast<char*>(contents), total);
    return total;
}

struct RequestCancellationContext {
    const LLMRequestCancellation* cancellation = nullptr;
    uint64_t generation = 0;

    bool IsCancelled() const {
        return cancellation->IsCancelled(generation);
    }

    template <typename Publish>
    bool PublishIfCurrent(Publish&& publish) const {
        return cancellation->PublishIfCurrent(generation, publish);
    }
};

// 进度回调：请求所属代次被取消后中断 HTTP 传输（返回非 0 中止请求）。
int CancelProgressCallback(void* clientp, curl_off_t, curl_off_t, curl_off_t,
                           curl_off_t) {
    auto* context = static_cast<RequestCancellationContext*>(clientp);
    return context->IsCancelled() ? 1 : 0;
}

// Extract "text" field from a JSON response.
// Returns empty string on parse failure or missing field.
std::string ExtractJsonText(const std::string& content) {
    Json::Value root;
    Json::Reader reader;
    if (!reader.parse(content, root)) {
        FCITX_WARN() << "[voice-input:llm] Response is not valid JSON";
        return {};
    }
    if (!root.isMember("text") || !root["text"].isString()) {
        FCITX_WARN() << "[voice-input:llm] JSON response missing 'text' field";
        return {};
    }
    return root["text"].asString();
}

// Build system prompt with JSON format instruction appended.
std::string BuildSystemPrompt(const std::string& userPrompt) {
    std::string prompt = userPrompt;
    if (!prompt.empty()) {
        prompt += "\n\n";
    }
    prompt += "你必须以JSON格式回复，格式为：{\"text\": \"修正后的文本\"}。";
    return prompt;
}

// SSE streaming callback
struct SSEContext {
    std::string buffer;
    std::function<void(const std::string&)> onToken;
    const RequestCancellationContext* cancellationContext = nullptr;
    std::string accumulated;
    bool done = false;
};

size_t SSEWriteCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* ctx = static_cast<SSEContext*>(userp);
    size_t total = size * nmemb;
    if (ctx->cancellationContext->IsCancelled()) return 0;
    ctx->buffer.append(static_cast<char*>(contents), total);

    // Parse complete SSE events (separated by "\n\n")
    size_t pos;
    while (!ctx->done && (pos = ctx->buffer.find("\n\n")) != std::string::npos) {
        std::string event = ctx->buffer.substr(0, pos);
        ctx->buffer.erase(0, pos + 2);

        // Parse "data: {...}" or "data:[DONE]"
        const char* prefix = "data:";
        if (event.compare(0, 5, prefix) != 0) continue;

        std::string data = event.substr(5);
        // Trim leading space
        if (!data.empty() && data[0] == ' ') data.erase(0, 1);

        if (data == "[DONE]") {
            ctx->done = true;
            continue;
        }

        Json::Value root;
        Json::Reader reader;
        if (!reader.parse(data, root)) continue;

        std::string content = root["choices"][0]["delta"]["content"].asString();
        if (content.empty()) continue;

        if (!ctx->cancellationContext->PublishIfCurrent([&] {
            ctx->accumulated += content;
            ctx->onToken(ctx->accumulated);
        })) return 0;
    }

    return total;
}

using Clock = std::chrono::steady_clock;

// endpoint + "chat/completions"；endpoint 缺少尾斜杠时补一个。
std::string BuildChatCompletionsUrl(const std::string& endpoint) {
    std::string url = endpoint;
    if (!url.empty() && url.back() != '/') {
        url += '/';
    }
    url += "chat/completions";
    return url;
}

// Chat completions 请求体；stream=true 时附带 "stream": true。
std::string BuildChatRequestBody(const std::string& model,
                                 const std::string& systemPrompt,
                                 const std::string& text, bool stream) {
    Json::Value body;
    body["model"] = model;
    body["temperature"] = 0.1;
    if (stream) body["stream"] = true;

    Json::Value messages(Json::arrayValue);

    {
        Json::Value sysMsg;
        sysMsg["role"] = "system";
        sysMsg["content"] = BuildSystemPrompt(systemPrompt);
        messages.append(sysMsg);
    }

    Json::Value userMsg;
    userMsg["role"] = "user";
    userMsg["content"] = text;
    messages.append(userMsg);

    body["messages"] = messages;

    Json::StreamWriterBuilder writer;
    return Json::writeString(writer, body);
}

struct curl_slist* BuildRequestHeaders(const std::string& apiKey) {
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    std::string authHeader = "Authorization: Bearer " + apiKey;
    headers = curl_slist_append(headers, authHeader.c_str());
    return headers;
}

// 流式/非流式共用的 setopt；写回调与写入目标由各自调用方设置。
void SetupCommonCurlOptions(CURL* curl, struct curl_slist* headers,
                            const std::string& url,
                            const std::string& bodyStr,
                            const RequestCancellationContext& cancellationContext) {
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, bodyStr.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, bodyStr.size());
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "fcitx5-voice-input/0.1.0");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    // Cancel() 后仅中断当前或更早代次的请求。
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, CancelProgressCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancellationContext);
}

struct CurlOutcome {
    CURLcode code = CURLE_OK;
    long httpCode = 0;
    long osErrno = 0;
    long elapsedMs = 0;
};

// 执行请求并采集状态码/耗时；句柄清理仍由调用方负责。
CurlOutcome PerformRequest(CURL* curl, Clock::time_point start) {
    CurlOutcome outcome;
    outcome.code = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &outcome.httpCode);
    curl_easy_getinfo(curl, CURLINFO_OS_ERRNO, &outcome.osErrno);
    outcome.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            Clock::now() - start).count();
    return outcome;
}

} // namespace

LLMClient::LLMClient(Config config)
    : config_(std::move(config)) {}

LLMClient::~LLMClient() = default;

void LLMClient::Process(const std::string& text, uint64_t generation,
                        std::function<void(const std::string&)> onComplete) {
    if (!onComplete) return;

    RequestCancellationContext cancellationContext{&cancellation_, generation};
    if (cancellationContext.IsCancelled()) return;

    if (config_.model.empty()) {
        cancellationContext.PublishIfCurrent([&] { onComplete(text); });
        return;
    }

    const std::string url = BuildChatCompletionsUrl(config_.endpoint);
    const std::string bodyStr =
        BuildChatRequestBody(config_.model, config_.systemPrompt, text,
                             /*stream=*/false);

    FCITX_DEBUG() << "[voice-input:llm] POST " << url
                 << " model=" << config_.model
                 << " input=" << text.size() << " chars"
                 << " body=" << bodyStr.size() << " bytes";

    // HTTP request
    auto tStart = Clock::now();

    CURL* curl = curl_easy_init();
    if (!curl) {
        FCITX_ERROR() << "[voice-input:llm] Failed to init curl";
        return;
    }

    std::string response;
    struct curl_slist* headers = BuildRequestHeaders(config_.apiKey);

    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    SetupCommonCurlOptions(curl, headers, url, bodyStr, cancellationContext);

    const CurlOutcome outcome = PerformRequest(curl, tStart);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (cancellationContext.IsCancelled()) {
        FCITX_DEBUG() << "[voice-input:llm] Cancelled request";
        return;
    }

    FCITX_DEBUG() << "[voice-input:llm] HTTP " << outcome.httpCode
                  << " response=" << response.size() << " bytes"
                  << " elapsed=" << outcome.elapsedMs << "ms";

    if (outcome.code != CURLE_OK || outcome.httpCode != 200) {
        std::string curlErr = curl_easy_strerror(outcome.code);
        const char* diagnostic = "";
        switch (outcome.code) {
        case CURLE_COULDNT_RESOLVE_HOST: diagnostic = " (DNS resolution failed)"; break;
        case CURLE_COULDNT_CONNECT:      diagnostic = " (TCP connect failed, check endpoint/firewall)"; break;
        case CURLE_SSL_CONNECT_ERROR:    diagnostic = " (SSL handshake failed)"; break;
        case CURLE_OPERATION_TIMEDOUT:   diagnostic = " (connection timed out, check network)"; break;
        case CURLE_URL_MALFORMAT:        diagnostic = " (malformed URL)"; break;
        case CURLE_HTTP_RETURNED_ERROR:  diagnostic = " (HTTP error response)"; break;
        default: break;
        }
        FCITX_WARN() << "[voice-input:llm] Request failed: "
                     << curlErr << diagnostic
                     << " http=" << outcome.httpCode
                     << " elapsed=" << outcome.elapsedMs << "ms"
                     << " osErrno=" << outcome.osErrno;
        return;
    }

    // Parse response
    Json::Value json;
    Json::Reader reader;
    if (!reader.parse(response, json)) {
        FCITX_WARN() << "[voice-input:llm] JSON parse failed"
                     << " http=" << outcome.httpCode
                     << " elapsed=" << outcome.elapsedMs << "ms"
                     << " responseLen=" << response.size();
        return;
    }

    std::string content = json["choices"][0]["message"]["content"].asString();
    if (content.empty()) {
        FCITX_WARN() << "[voice-input:llm] Empty response content"
                     << " elapsed=" << outcome.elapsedMs << "ms";
        return;
    }

    // Try JSON extraction, fallback to raw LLM output
    std::string extracted = ExtractJsonText(content);
    std::string result = extracted.empty() ? text : extracted;

    FCITX_DEBUG() << "[voice-input:llm] Response: http=" << outcome.httpCode
                 << " elapsed=" << outcome.elapsedMs << "ms"
                 << " output=" << result.size() << " chars";

    FCITX_DEBUG() << "[voice-input:llm] Done: raw=" << text.size()
                 << " chars → out=" << result.size() << " chars";
    cancellationContext.PublishIfCurrent([&] { onComplete(result); });
}

void LLMClient::ProcessStream(const std::string& text, uint64_t generation,
                               std::function<void(const std::string&)>,
                               std::function<void(const std::string&)> onComplete) {
    if (config_.model.empty() || !onComplete) return;

    RequestCancellationContext cancellationContext{&cancellation_, generation};
    if (cancellationContext.IsCancelled()) return;

    const std::string url = BuildChatCompletionsUrl(config_.endpoint);
    const std::string bodyStr =
        BuildChatRequestBody(config_.model, config_.systemPrompt, text,
                             /*stream=*/true);

    FCITX_DEBUG() << "[voice-input:llm:stream] POST " << url
                 << " model=" << config_.model
                 << " input=" << text.size() << " chars";

    auto tStart = Clock::now();

    CURL* curl = curl_easy_init();
    if (!curl) {
        FCITX_ERROR() << "[voice-input:llm:stream] Failed to init curl";
        cancellationContext.PublishIfCurrent([&] { onComplete(text); });
        return;
    }

    struct curl_slist* headers = BuildRequestHeaders(config_.apiKey);

    SSEContext ctx;
    ctx.cancellationContext = &cancellationContext;
    // Skip onToken during streaming — partial JSON is not user-friendly
    ctx.onToken = [](const std::string&) {};

    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, SSEWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    SetupCommonCurlOptions(curl, headers, url, bodyStr, cancellationContext);

    const CurlOutcome outcome = PerformRequest(curl, tStart);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (cancellationContext.IsCancelled()) {
        FCITX_DEBUG() << "[voice-input:llm:stream] Cancelled request";
        return;
    }

    if (outcome.code != CURLE_OK || outcome.httpCode != 200) {
        FCITX_WARN() << "[voice-input:llm:stream] Request failed: "
                     << curl_easy_strerror(outcome.code)
                     << " http=" << outcome.httpCode
                     << " elapsed=" << outcome.elapsedMs << "ms";
        cancellationContext.PublishIfCurrent([&] { onComplete(text); });
        return;
    }
    if (!ctx.done) {
        FCITX_WARN() << "[voice-input:llm:stream] Response ended without [DONE], "
                     << "falling back to raw ASR text";
        cancellationContext.PublishIfCurrent([&] { onComplete(text); });
        return;
    }

    std::string extracted = ExtractJsonText(ctx.accumulated);
    std::string result = extracted.empty() ? text : extracted;
    if (extracted.empty()) {
        FCITX_WARN() << "[voice-input:llm:stream] Failed to parse JSON, "
                     << "falling back to raw ASR text";
    }

    FCITX_DEBUG() << "[voice-input:llm:stream] Done: elapsed=" << outcome.elapsedMs << "ms"
                 << " accumulated=" << ctx.accumulated.size() << " chars";
    cancellationContext.PublishIfCurrent([&] { onComplete(result); });
}

} // namespace fcitx
