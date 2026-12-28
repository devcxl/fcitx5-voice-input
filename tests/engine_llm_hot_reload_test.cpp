// LLM 后处理配置热更新集成测试（issue #84）。
//
// 替换 Pipeline 的公开边界，验证 VoiceInputEngine 在运行期通过
// setSubConfig("asr/openai") 启用/修改/关闭 LLM 参数时，能立即重建或清空
// LLMClient 并同步 LLMStream，且在非 openai 活跃后端下也能热更新 LLM 而不触发
// 无关的 ASR 引擎重建。

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include <fcitx-config/iniparser.h>
#include <fcitx-utils/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/instance.h>

#include "engine.h"
#include "support/xdg_sandbox.h"

namespace {

struct LlmBoundary {
    std::vector<bool> clientPresent;  // true=非空 LLMClient, false=nullptr
    std::vector<bool> streamFlags;
    std::vector<std::string> asrInstalls;
};

LlmBoundary boundary;

class FixtureInputContext final : public fcitx::InputContext {
public:
    explicit FixtureInputContext(fcitx::InputContextManager& manager)
        : InputContext(manager, "llm-hot-reload-test") {}
    ~FixtureInputContext() override { destroy(); }
    const char* frontend() const override { return "llm-hot-reload-test"; }

protected:
    void commitStringImpl(const std::string&) override {}
    void deleteSurroundingTextImpl(int, unsigned int) override {}
    void forwardKeyImpl(const fcitx::ForwardKeyEvent&) override {}
    void updatePreeditImpl() override {}
};

fcitx::RawConfig MakeOpenaiRaw(bool llmEnabled, const char* llmModel,
                               bool llmStream, const char* prompt) {
    fcitx::RawConfig raw;
    raw.setValueByPath("BaseUrl", "https://api.openai.com/v1");
    raw.setValueByPath("ApiKey", "placeholder-not-a-secret");
    raw.setValueByPath("Model", "whisper-1");
    raw.setValueByPath("ApiMode", "whisper");
    raw.setValueByPath("LLMEnabled", llmEnabled ? "True" : "False");
    raw.setValueByPath("LLMModel", llmModel);
    raw.setValueByPath("LLMSystemPrompt", prompt);
    raw.setValueByPath("LLMStream", llmStream ? "True" : "False");
    raw.setValueByPath("AutoCommit", "True");
    return raw;
}

} // namespace

void fcitx::Pipeline::Start() { running_ = true; }
void fcitx::Pipeline::Pause() { running_ = false; }
void fcitx::Pipeline::Stop() { running_ = false; }
bool fcitx::Pipeline::IsCapturing() const { return false; }
void fcitx::Pipeline::SetResultCallback(ResultCallback) {}
void fcitx::Pipeline::SetVadStatusCallback(VADWorker::VadStatusCallback) {}
void fcitx::Pipeline::SetAsrEngine(std::unique_ptr<fcitx::AsrEngine> engine) {
    boundary.asrInstalls.push_back(engine ? engine->Name() : "<null>");
}
void fcitx::Pipeline::SetLLMClient(std::unique_ptr<fcitx::LLMClient> client) {
    boundary.clientPresent.push_back(client != nullptr);
}
void fcitx::Pipeline::SetLLMStream(bool stream) {
    boundary.streamFlags.push_back(stream);
}

int main() {
    std::unique_ptr<test_support::IsolatedXdg> sandbox;
    try {
        sandbox = std::make_unique<test_support::IsolatedXdg>();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: cannot create isolated XDG sandbox: %s\n",
                     error.what());
        return 1;
    }

    char program[] = "engine-llm-hot-reload-test";
    char disableFlag[] = "--disable=all";
    char* argv[] = {program, disableFlag};
    fcitx::Instance instance(2, argv);
    instance.initialize();

    auto engine = std::make_unique<fcitx::VoiceInputEngine>(&instance);
    auto context =
        std::make_unique<FixtureInputContext>(instance.inputContextManager());
    fcitx::InputMethodEntry entry("voiceinput", "Voice Input", "zh_CN",
                                  "voiceinput");

    // 1. 首次激活（默认 LLMEnabled=false）：不应安装 LLMClient。
    fcitx::InputContextEvent activateEvent(context.get(),
                                           fcitx::EventType::InputContextSwitchInputMethod);
    engine->activate(entry, activateEvent);

    if (boundary.clientPresent.size() != 1 || boundary.clientPresent.back()) {
        std::fprintf(stderr, "FAIL: expected initial LLMClient to be nullptr\n");
        return 1;
    }
    if (boundary.streamFlags.size() != 1 || !boundary.streamFlags.back()) {
        std::fprintf(stderr, "FAIL: expected initial LLMStream=true\n");
        return 1;
    }

    // 2. 运行期启用 LLM 并设置模型/非流式：必须立即重建非空 LLMClient 与 stream=false。
    engine->setSubConfig("asr/openai",
                         MakeOpenaiRaw(true, "gpt-4o-mini", false, "润色"));
    if (boundary.clientPresent.size() != 2 || !boundary.clientPresent.back()) {
        std::fprintf(stderr,
                     "FAIL: enabling LLM at runtime did not install LLMClient\n");
        return 1;
    }
    if (boundary.streamFlags.size() != 2 || boundary.streamFlags.back()) {
        std::fprintf(stderr,
                     "FAIL: changing LLMStream at runtime did not propagate\n");
        return 1;
    }

    // 3. 切到另一活跃后端（volcengine）后修改 asr/openai 的 LLM 参数：
    //    仍应热更新 LLM，但不得重建非活跃的 openai ASR 引擎。
    fcitx::RawConfig mainCfg;
    mainCfg.setValueByPath("ActiveBackend", "volcengine");
    engine->setConfig(mainCfg);
    const size_t asrInstallsBefore = boundary.asrInstalls.size();

    engine->setSubConfig("asr/openai",
                         MakeOpenaiRaw(true, "qwen-plus", true, "更简洁"));
    if (boundary.clientPresent.size() != 3 || !boundary.clientPresent.back()) {
        std::fprintf(stderr,
                     "FAIL: LLM hot reload failed while another ASR backend is active\n");
        return 1;
    }
    if (boundary.streamFlags.size() != 3 || !boundary.streamFlags.back()) {
        std::fprintf(stderr,
                     "FAIL: LLMStream update failed while another ASR backend is active\n");
        return 1;
    }
    if (boundary.asrInstalls.size() != asrInstallsBefore) {
        std::fprintf(stderr,
                     "FAIL: saving inactive asr/openai unexpectedly rebuilt ASR engine\n");
        return 1;
    }

    // 4. 运行期关闭 LLM：必须传入 nullptr 清空客户端。
    engine->setSubConfig("asr/openai",
                         MakeOpenaiRaw(false, "qwen-plus", true, ""));
    if (boundary.clientPresent.size() != 4 || boundary.clientPresent.back()) {
        std::fprintf(stderr,
                     "FAIL: disabling LLM at runtime did not clear LLMClient\n");
        return 1;
    }

    // 5. 开启但模型名为空：同样必须传入 nullptr。
    engine->setSubConfig("asr/openai", MakeOpenaiRaw(true, "", true, ""));
    if (boundary.clientPresent.size() != 5 || boundary.clientPresent.back()) {
        std::fprintf(stderr,
                     "FAIL: enabling LLM with empty model must clear LLMClient\n");
        return 1;
    }

    // 6. 外部改写 asr/openai 配置文件后 reloadConfig：启用 LLM 必须热更新，
    //    且活跃后端未变（volcengine）时不得重建 ASR 引擎。
    const size_t asrInstallsBeforeReload = boundary.asrInstalls.size();
    if (!fcitx::safeSaveAsIni(MakeOpenaiRaw(true, "reload-model", false, "润色"),
                              "conf/voiceinput-openai.conf")) {
        std::fprintf(stderr, "FAIL: cannot write openai config for reload\n");
        return 1;
    }
    engine->reloadConfig();
    if (boundary.clientPresent.size() != 6 || !boundary.clientPresent.back()) {
        std::fprintf(stderr,
                     "FAIL: reloadConfig did not enable LLMClient\n");
        return 1;
    }
    if (boundary.streamFlags.size() != 6 || boundary.streamFlags.back()) {
        std::fprintf(stderr,
                     "FAIL: reloadConfig did not sync LLMStream=false\n");
        return 1;
    }
    if (boundary.asrInstalls.size() != asrInstallsBeforeReload) {
        std::fprintf(stderr,
                     "FAIL: LLM-only reloadConfig rebuilt ASR engine\n");
        return 1;
    }

    // 7. 外部禁用 LLM 后 reloadConfig：必须清空客户端并恢复 stream=true。
    if (!fcitx::safeSaveAsIni(MakeOpenaiRaw(false, "reload-model", true, ""),
                              "conf/voiceinput-openai.conf")) {
        std::fprintf(stderr, "FAIL: cannot write disabled openai config\n");
        return 1;
    }
    engine->reloadConfig();
    if (boundary.clientPresent.size() != 7 || boundary.clientPresent.back()) {
        std::fprintf(stderr,
                     "FAIL: reloadConfig did not clear LLMClient\n");
        return 1;
    }
    if (boundary.streamFlags.size() != 7 || !boundary.streamFlags.back()) {
        std::fprintf(stderr,
                     "FAIL: reloadConfig did not sync LLMStream=true\n");
        return 1;
    }
    if (boundary.asrInstalls.size() != asrInstallsBeforeReload) {
        std::fprintf(stderr,
                     "FAIL: LLM disable reloadConfig rebuilt ASR engine\n");
        return 1;
    }

    engine.reset();
    context.reset();
    std::printf("PASS: LLM client and stream flag hot-reload across runtime config updates\n");
    return 0;
}
