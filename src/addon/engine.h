#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/event.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputmethodentry.h>
#include <fcitx/instance.h>

#include "config/voiceinput-config.h"
#include "asr/asr_engine.h"
#include "engine_asr_prepare.h"
#include "engine_backend.h"
#include "pipeline/pipeline.h"
#include "types.h"

namespace fcitx {

/// LLM 后处理是否启用。配置项位于 asr/openai 子配置，但跨所有 ASR 后端生效；
/// ReloadLlmClient 与结果层必须使用同一判定。
inline bool IsLlmPostProcessingEnabled(const OpenAIAsrConfig& config) {
    return config.llmEnabled.value() && !config.llmModel.value().empty();
}

/// 语音输入状态栏文案的唯一来源。_() 保留在定义处供 gettext 提取；
/// 每次调用才翻译（静态初始化早于 registerDomain）。
const char* ReadyStatusText();
const char* AsrFailedStatusText();

class VoiceInputEngine : public InputMethodEngineV2 {
public:
    VoiceInputEngine(Instance* instance);
    ~VoiceInputEngine() override;

    void activate(const InputMethodEntry& entry,
                  InputContextEvent& event) override;

    void deactivate(const InputMethodEntry& entry,
                    InputContextEvent& event) override;

    void keyEvent(const InputMethodEntry& entry, KeyEvent& keyEvent) override;

    std::vector<InputMethodEntry> listInputMethods() override;

    const Configuration* getConfig() const override { return &config_; }
    void setConfig(const RawConfig& rawConfig) override;
    void reloadConfig() override;

    const Configuration* getSubConfig(const std::string& path) const override;
    void setSubConfig(const std::string& path,
                      const RawConfig& rawConfig) override;

    std::string subModeLabelImpl(const InputMethodEntry& entry,
                                 InputContext& ic) override;

private:
    void InitializeIfNeeded();
    void OnAsrResult(const std::string& text);
    void OnVadStatus(bool speaking);
    void PollResults();
    void ClearUI();
    void DeactivateContext(bool keepCapture);
    void SetStatus(const std::string& text);
    // 输入面板 UI 序列（engine_results.cpp）：状态栏文案与 pending 转写状态
    // 由调用点维护，不做更上层的 UI 抽象。
    void ShowPreedit(InputContext* ic, const std::string& text);
    void CommitText(InputContext* ic, const std::string& text);
    void ResetInputPanel(InputContext* ic);

    // 后端构造与切换（engine_backend.cpp）。全部只在主线程调用。
    AsrBackendSnapshot SnapshotActiveAsrBackend() const;
    void ReloadAsrBackend(const char* reason);
    void ReloadLlmClient();
    void ApplyPreparedAsrBackend(uint64_t generation,
                                 std::unique_ptr<AsrEngine> engine,
                                 const std::string& error);
    void DropAsrEngine();
    void RotateAsrGeneration();
    void UpdateModelStatus(const std::string& backend, const char* state,
                           const std::string& detail);
    void UpdateModelIdentity(const std::string& backend,
                             const AsrModelIdentity& identity);
    /// 不再被选中的本地后端不能继续显示 ready/loading（会误报）。
    void ResetInactiveLocalStatuses(const std::string& activeBackend);

    // 注册表槽位 → 具体成员。异构类型只能按槽位 switch（engine.cpp）。
    Configuration* SubConfigForSlot(AsrConfigSlot slot);
    const Configuration* SubConfigForSlot(AsrConfigSlot slot) const;
    /// 后端名 → 本地模型只读状态镜像；云端后端返回 nullptr。
    ModelRuntimeStatusConfig* ModelStatusForBackend(const std::string& backend);
    /// 后端没有 AutoCommit 配置项时恒为 true（volcengine/mistral 现状）。
    bool AutoCommitForBackend(const std::string& backend) const;

    Instance* instance_;
    std::unique_ptr<Pipeline> pipeline_;
    EventDispatcher eventDispatcher_;
    std::vector<std::unique_ptr<HandlerTableEntry<EventHandler>>> eventWatchers_;
    VoiceInputConfig config_;
    OpenAIAsrConfig openaiConfig_;
    DeepseekAsrConfig deepseekConfig_;
    VolcengineAsrConfig volcengineConfig_;
    MistralAsrConfig mistralConfig_;
    SherpaOnnxAsrConfig sherpaOnnxConfig_;
    SherpaOfflineAsrConfig sherpaOfflineConfig_;

    // 本地模型的异步准备。工作线程从不引用本对象（见 engine_backend.h）。
    std::unique_ptr<AsrPrepareCoordinator> asrPreparer_;
    // 主线程独占：当前请求代次 / 已装入 pipeline 的后端名（空表示无引擎）。
    uint64_t asrPrepareGeneration_ = 0;
    std::string installedBackend_;
    // getSubConfig("model/status/online|offline") 的只读镜像，仅主线程写入。
    ModelRuntimeStatusConfig onlineModelStatus_;
    ModelRuntimeStatusConfig offlineModelStatus_;

    // Main-thread only: generation checks do not keep an InputContext alive.
    TrackableObjectReference<InputContext> activeIc_;
    // Survives FocusOut: only the context that opened capture may close it.
    TrackableObjectReference<InputContext> captureOwnerIc_;
    std::atomic<uint64_t> activeGeneration_{0};
    std::atomic<uint64_t> sessionGeneration_{0};
    bool initialized_ = false;

    std::string statusText_;
    std::string pendingPreeditText_;
    uint64_t pendingPreeditUtteranceId_ = 0;
};

} // namespace fcitx
