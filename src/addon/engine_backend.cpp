#include "engine_backend.h"

#include <cctype>
#include <memory>
#include <utility>

#include <curl/curl.h>
#include <fcitx-utils/log.h>

#include "asr/deepseek_asr.h"
#include "asr/mistral_asr.h"
#include "asr/openai_asr.h"
#include "asr/realtime_asr.h"
#include "asr/sherpa_offline_asr.h"
#include "asr/sherpa_onnx_asr.h"
#include "asr/volcengine_asr.h"
#include "backend_registry.h"
#include "engine.h"

namespace fcitx {

namespace {

// 端点走明文协议且非本机回环时，API Key 将明文传输，给出醒目警告。
// 解析交给 libcurl URL API：只有 scheme 为 http/ws 且 host 不是回环地址才告警；
// https/wss、空串与无法解析的端点和现状一致（不告警）。
bool EndpointUsesPlaintext(const std::string& endpoint) {
    if (endpoint.empty()) return false;

    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(),
                                                            &curl_url_cleanup);
    if (!url) return false;
    if (curl_url_set(url.get(), CURLUPART_URL, endpoint.c_str(), 0) != CURLUE_OK)
        return false;

    // curl_url_get 输出的字符串归调用方（curl_free）所有，逐个部件即时释放。
    auto getPart = [&url](CURLUPart part) {
        char* value = nullptr;
        if (curl_url_get(url.get(), part, &value, 0) != CURLUE_OK || !value)
            return std::string();
        std::unique_ptr<char, decltype(&curl_free)> owned(value, &curl_free);
        return std::string(owned.get());
    };

    const std::string scheme = getPart(CURLUPART_SCHEME);
    if (scheme != "http" && scheme != "ws") return false;

    std::string host = getPart(CURLUPART_HOST);
    // 回环判断：IPv6 字面量在 host 部件里带方括号，主机名大小写不敏感。
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']')
        host = host.substr(1, host.size() - 2);
    for (char& c : host) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return !host.empty() && host != "localhost" && host != "127.0.0.1" &&
           host != "::1";
}

} // namespace

bool IsLocalAsrBackend(const std::string& backend) {
    const auto* descriptor = FindAsrBackend(backend);
    return descriptor && descriptor->local;
}

std::unique_ptr<AsrEngine> CreateAsrEngine(const AsrBackendSnapshot& snapshot) {
    std::unique_ptr<AsrEngine> engine;
    switch (snapshot.kind) {
    case AsrEngineKind::Deepseek:
        engine = std::make_unique<DeepseekAsrEngine>();
        break;
    case AsrEngineKind::Volcengine:
        engine = std::make_unique<VolcengineAsrEngine>();
        break;
    case AsrEngineKind::Mistral:
        engine = std::make_unique<MistralAsrEngine>();
        break;
    case AsrEngineKind::SherpaOnnx:
        engine = std::make_unique<SherpaOnnxAsrEngine>();
        break;
    case AsrEngineKind::SherpaOffline:
        engine = std::make_unique<SherpaOfflineAsrEngine>();
        break;
    case AsrEngineKind::OpenaiRealtime:
        engine = std::make_unique<RealtimeAsrEngine>();
        break;
    case AsrEngineKind::Openai:
    default:
        engine = std::make_unique<OpenaiAsrEngine>();
        break;
    }
    if (!engine) return nullptr;

    try {
        if (!engine->Init(snapshot.config)) return nullptr;
    } catch (const std::exception&) {
        // 只记录异常类型，不输出可能含凭据/路径的 what() 之外的上下文。
        FCITX_ERROR() << "[voice-input] ASR init threw: backend="
                      << snapshot.backend;
        return nullptr;
    } catch (...) {
        FCITX_ERROR() << "[voice-input] ASR init threw: backend="
                      << snapshot.backend;
        return nullptr;
    }
    return engine;
}

// -------------------------------------------------------------
// VoiceInputEngine 的后端构造与切换
// -------------------------------------------------------------
AsrBackendSnapshot VoiceInputEngine::SnapshotActiveAsrBackend() const {
    AsrBackendSnapshot snapshot;
    snapshot.backend = *config_.activeBackend;
    const AsrBackendDescriptor* descriptor = FindAsrBackend(snapshot.backend);
    // 引擎类型与本地标志只来自注册表；未知后端名沿用旧行为（OpenAI 兼容）。
    if (descriptor) {
        snapshot.kind = descriptor->kind;
        snapshot.local = descriptor->local;
    }
    auto& cfg = snapshot.config;

    switch (descriptor ? descriptor->configSlot : AsrConfigSlot::Openai) {
    case AsrConfigSlot::Volcengine: {
        cfg.apiEndpoint = *volcengineConfig_.endpoint;
        if (EndpointUsesPlaintext(cfg.apiEndpoint)) {
            FCITX_WARN() << "[voice-input] Volcengine endpoint is not TLS, "
                         << "API credentials will be sent in plaintext: "
                         << cfg.apiEndpoint;
        }
        cfg.apiKey = *volcengineConfig_.apiKey;
        cfg.authMode = *volcengineConfig_.authMode;
        cfg.appKey = *volcengineConfig_.appKey;
        cfg.accessKey = *volcengineConfig_.accessKey;
        cfg.resourceId = *volcengineConfig_.resourceId;
        cfg.modelName = "bigmodel";
        cfg.chunkMs = *volcengineConfig_.chunkMs;
        cfg.volcengineEnableItn = *volcengineConfig_.enableITN;
        cfg.enablePunc = *volcengineConfig_.enablePunc;
        cfg.enableDdc = *volcengineConfig_.enableDDC;
        cfg.enableNonstream = *volcengineConfig_.enableNonstream;
        cfg.endWindowMs = *volcengineConfig_.endWindowMs;
        FCITX_INFO() << "[voice-input] Volcengine config: endpoint="
                     << cfg.apiEndpoint << " apiKey="
                     << (cfg.apiKey.empty() ? "(empty)" : "***");
        break;
    }
    case AsrConfigSlot::Deepseek: {
        cfg.apiEndpoint = *deepseekConfig_.baseUrl;
        if (EndpointUsesPlaintext(cfg.apiEndpoint)) {
            FCITX_WARN() << "[voice-input] DeepSeek endpoint is not TLS, "
                         << "API credentials will be sent in plaintext: "
                         << cfg.apiEndpoint;
        }
        cfg.apiKey = *deepseekConfig_.apiKey;
        FCITX_INFO() << "[voice-input] DeepSeek config: endpoint="
                     << cfg.apiEndpoint << " apiKey="
                     << (cfg.apiKey.empty() ? "(empty)" : "***");
        break;
    }
    case AsrConfigSlot::Mistral: {
        cfg.apiEndpoint = *mistralConfig_.baseUrl;
        if (EndpointUsesPlaintext(cfg.apiEndpoint)) {
            FCITX_WARN() << "[voice-input] Mistral endpoint is not TLS, "
                         << "API credentials will be sent in plaintext: "
                         << cfg.apiEndpoint;
        }
        cfg.apiKey = *mistralConfig_.apiKey;
        cfg.modelName = *mistralConfig_.model;
        cfg.commitIntervalMs = *mistralConfig_.commitIntervalMs;
        cfg.targetStreamingDelayMs = *mistralConfig_.targetStreamingDelayMs;
        FCITX_INFO() << "[voice-input] Mistral config: endpoint="
                     << cfg.apiEndpoint << " model=" << cfg.modelName
                     << " delay=" << cfg.targetStreamingDelayMs;
        break;
    }
    case AsrConfigSlot::SherpaOnnx: {
        cfg.numThreads = *sherpaOnnxConfig_.numThreads;
        cfg.hotwordsFile = *sherpaOnnxConfig_.hotwordsFile;
        cfg.hotwordsScore =
            static_cast<float>(*sherpaOnnxConfig_.hotwordsScore);
        FCITX_INFO() << "[voice-input] SherpaOnnx config: threads="
                     << cfg.numThreads << " hotwordsScore=" << cfg.hotwordsScore;
        break;
    }
    case AsrConfigSlot::SherpaOffline: {
        cfg.numThreads = *sherpaOfflineConfig_.numThreads;
        cfg.hotwordsFile = *sherpaOfflineConfig_.hotwordsFile;
        cfg.hotwordsScore =
            static_cast<float>(*sherpaOfflineConfig_.hotwordsScore);
        FCITX_INFO() << "[voice-input] SherpaOffline config: threads="
                     << cfg.numThreads << " hotwordsScore=" << cfg.hotwordsScore;
        break;
    }
    case AsrConfigSlot::Openai:
    default: {
        cfg.apiEndpoint = *openaiConfig_.baseUrl;
        if (EndpointUsesPlaintext(cfg.apiEndpoint)) {
            FCITX_WARN() << "[voice-input] OpenAI endpoint is not TLS, "
                         << "API credentials will be sent in plaintext: "
                         << cfg.apiEndpoint;
        }
        cfg.apiKey = *openaiConfig_.apiKey;
        cfg.modelName = *openaiConfig_.model;
        cfg.apiMode = *openaiConfig_.apiMode;
        cfg.enableItn = *openaiConfig_.enableItn;
        cfg.commitIntervalMs = *openaiConfig_.commitIntervalMs;
        auto language = *openaiConfig_.language;
        if (language == "auto") language.clear();
        cfg.language = language;
        snapshot.kind = (cfg.apiMode == "realtime")
                            ? AsrEngineKind::OpenaiRealtime
                            : AsrEngineKind::Openai;
        FCITX_INFO() << "[voice-input] OpenAI config: endpoint="
                     << cfg.apiEndpoint << " model=" << cfg.modelName
                     << " apiMode=" << cfg.apiMode
                     << " enableItn=" << cfg.enableItn;
        break;
    }
    }
    return snapshot;
}

void VoiceInputEngine::ReloadAsrBackend(const char* reason) {
    if (!initialized_) return;

    const uint64_t generation = ++asrPrepareGeneration_;
    const AsrBackendSnapshot snapshot = SnapshotActiveAsrBackend();
    // 离开某本地后端后，它的状态镜像必须回到 idle，否则 GUI 会误报 ready/loading。
    ResetInactiveLocalStatuses(snapshot.backend);

    if (!snapshot.local) {
        // 云端 Init 不触网（各引擎只保存配置），保持同步装载以获得零延迟。
        // 在途的本地准备必须作废：否则用户切到云端后旧结果仍会被应用。
        asrPreparer_->Cancel();
        auto engine = CreateAsrEngine(snapshot);
        if (engine) {
            pipeline_->SetAsrEngine(std::move(engine));
            installedBackend_ = snapshot.backend;
            // 云端同步替换同样要轮换运行中代次，作废旧引擎在途 ASR/LLM 结果。
            RotateAsrGeneration();
            UpdateModelStatus(snapshot.backend, "ready", "");
            FCITX_INFO() << "[voice-input] ASR backend ready: backend="
                         << snapshot.backend << " reason=" << reason;
        } else {
            if (installedBackend_ != snapshot.backend) DropAsrEngine();
            UpdateModelStatus(snapshot.backend, "failed", "init_failed");
            FCITX_WARN() << "[voice-input] ASR backend failed: backend="
                         << snapshot.backend << " reason=" << reason;
        }
        return;
    }

    // 本地模型：Init 会加载数百 MB 的 ONNX 模型，必须在后台完成。
    const bool keepOld = (installedBackend_ == snapshot.backend);
    if (!keepOld) {
        // 后端切换（含云端 → 本地）：立刻摘除旧引擎并作废旧结果，
        // 防止旧云端继续接收音频；准备失败也不回退到旧后端。
        DropAsrEngine();
    }
    UpdateModelStatus(snapshot.backend, "loading",
                      keepOld ? "reloading" : "loading");
    if (!keepOld) {
        // 旧引擎已被摘除：明确告知用户正在准备模型，而不是显示“就绪”。
        SetStatus(_("本地模型加载中..."));
    }
    FCITX_INFO() << "[voice-input] ASR prepare requested: backend="
                 << snapshot.backend << " gen=" << generation
                 << " keepOld=" << keepOld << " reason=" << reason;
    asrPreparer_->Request(generation, snapshot);
}

void VoiceInputEngine::ApplyPreparedAsrBackend(
    uint64_t generation, std::unique_ptr<AsrEngine> engine,
    const std::string& error) {
    // 代次过滤：只有最新一次请求的完成结果才能生效。
    if (generation != asrPrepareGeneration_) {
        FCITX_INFO() << "[voice-input] ASR prepare superseded: gen="
                     << generation << " current=" << asrPrepareGeneration_;
        return;
    }
    const std::string backend = *config_.activeBackend;
    if (!IsLocalAsrBackend(backend)) {
        FCITX_INFO() << "[voice-input] ASR prepare dropped: backend changed to "
                     << backend;
        return;
    }

    if (!engine) {
        FCITX_WARN() << "[voice-input] local model unavailable: backend="
                     << backend << " reason=" << error;
        if (installedBackend_ != backend) {
            // 没有可用引擎：明确失败，也不回退云端。
            DropAsrEngine();
            UpdateModelStatus(backend, "failed", error);
            SetStatus(AsrFailedStatusText());
        } else {
            // 同一后端重载失败：保留旧引擎继续工作，状态明确标记失败。
            UpdateModelStatus(backend, "failed", error);
            SetStatus(_("模型加载失败，继续使用原模型"));
        }
        return;
    }

    // 身份必须在移交引擎前读取（移交后由 pipeline 持有）。
    const AsrModelIdentity identity = engine->ModelIdentity();
    pipeline_->SetAsrEngine(std::move(engine));
    installedBackend_ = backend;
    // 本地准备完成（含同后端 keepOld 重载）也是引擎替换，必须轮换运行中代次。
    RotateAsrGeneration();
    UpdateModelStatus(backend, "ready", "");
    UpdateModelIdentity(backend, identity);
    FCITX_INFO() << "[voice-input] local model ready: backend=" << backend
                 << " gen=" << generation
                 << " model=" << (identity.valid ? identity.id : "(unknown)")
                 << " version=" << (identity.valid ? identity.version : "(unknown)");

    // 异步完成时若仍在语音输入上下文中，启动 pipeline（此前 Start 因无引擎提前返回）。
    if (activeIc_.get() && sessionGeneration_.load() != 0 &&
        !pipeline_->IsRunning()) {
        pipeline_->Start();
    }
    SetStatus(pipeline_->IsRunning() ? ReadyStatusText()
                                     : AsrFailedStatusText());
}

void VoiceInputEngine::DropAsrEngine() {
    // SetAsrEngine(nullptr)：SkipAllSessions + 取消旧引擎全部会话，
    // 之后 AsrDispatcherLoop 不会再用旧引擎建立会话（含云端）。
    const std::string dropped = installedBackend_;
    pipeline_->SetAsrEngine(std::unique_ptr<AsrEngine>());
    installedBackend_.clear();
    if (!dropped.empty()) {
        // 没有引擎在服务：状态镜像不能继续显示 ready/loading 与旧版本。
        UpdateModelStatus(dropped, "idle", "");
        UpdateModelIdentity(dropped, AsrModelIdentity{});
    }
    RotateAsrGeneration();
}

void VoiceInputEngine::RotateAsrGeneration() {
    if (!activeIc_.get() || sessionGeneration_.load() == 0) return;
    const uint64_t generation = activeGeneration_.fetch_add(1) + 1;
    sessionGeneration_.store(generation);
    pipeline_->RotateGeneration(generation);
    FCITX_INFO() << "[voice-input] ASR generation rotated: gen=" << generation;
}

ModelRuntimeStatusConfig* VoiceInputEngine::ModelStatusForBackend(
    const std::string& backend) {
    const auto* descriptor = FindAsrBackend(backend);
    if (!descriptor) return nullptr;
    switch (descriptor->statusSlot) {
    case AsrModelStatusSlot::Online:
        return &onlineModelStatus_;
    case AsrModelStatusSlot::Offline:
        return &offlineModelStatus_;
    case AsrModelStatusSlot::None:
        break;
    }
    return nullptr;
}

void VoiceInputEngine::UpdateModelStatus(const std::string& backend,
                                         const char* state,
                                         const std::string& detail) {
    ModelRuntimeStatusConfig* status = ModelStatusForBackend(backend);
    if (!status) return;
    status->state.setValue(state);
    status->detail.setValue(detail);
}

void VoiceInputEngine::UpdateModelIdentity(const std::string& backend,
                                           const AsrModelIdentity& identity) {
    ModelRuntimeStatusConfig* status = ModelStatusForBackend(backend);
    if (!status) return;
    // 后端没有报告身份时保持为空，不编造版本。
    status->model.setValue(identity.valid ? identity.id : std::string());
    status->version.setValue(identity.valid ? identity.version : std::string());
}

void VoiceInputEngine::ResetInactiveLocalStatuses(
    const std::string& activeBackend) {
    // 未被选中的本地后端不应继续展示上一次的 ready/loading/failed。
    for (const auto& backend : kAsrBackends) {
        if (!backend.local || activeBackend == backend.name) continue;
        UpdateModelStatus(backend.name, "idle", "");
        UpdateModelIdentity(backend.name, AsrModelIdentity{});
    }
}

} // namespace fcitx
