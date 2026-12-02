#pragma once

// ASR 后端的单一元数据注册表（header-only）。
//
// 后端名、子配置路径、INI 文件名、引擎枚举、本地标志、状态槽与 AutoCommit
// 能力此前分散在 engine.cpp / engine_backend.cpp / voiceinput-config.h，
// 新增或重命名后端需要多点手写同步。此文件是唯一事实来源：
// 新增后端 = 在 kAsrBackends 增加一项 + 在异构字段填充处补一个分支。
//
// kAsrBackends 的顺序即配置枚举索引（Enum/0..N），不可打乱。

#include <string>
#include <string_view>

#include <fcitx-utils/i18n.h>

namespace fcitx {

/// 决定实例化哪个 AsrEngine；不来自用户输入，由后端名映射得到。
enum class AsrEngineKind {
    Openai,
    Deepseek,
    OpenaiRealtime,
    Volcengine,
    Mistral,
    SherpaOnnx,
    SherpaOffline,
};

/// 子配置对应的成员配置对象槽位。
///
/// 成员配置类型互不相同，只能按槽位 switch 到具体成员
/// （见 VoiceInputEngine::SubConfigForSlot）。
enum class AsrConfigSlot {
    Openai,
    Deepseek,
    Volcengine,
    Mistral,
    SherpaOnnx,
    SherpaOffline,
};

/// 本地模型只读状态镜像（getSubConfig("model/status/...")）的槽位。
enum class AsrModelStatusSlot {
    None,
    Online,
    Offline,
};

struct AsrBackendDescriptor {
    /// 配置值 / 日志中的后端名。
    const char* name;
    /// 实例化的引擎类型（OpenAI 的 whisper/realtime 在快照时再细分）。
    AsrEngineKind kind;
    /// 枚举文案访问器：lambda 内保留 _("...")，数组本身仍是 constexpr。
    const char* (*i18nLabel)();
    /// getSubConfig / setSubConfig 的路径，例如 "asr/openai"。
    const char* subConfigPath;
    /// 落盘文件（相对 PkgConfig 目录），例如 "conf/voiceinput-openai.conf"。
    const char* iniFile;
    /// true 表示需要加载本地模型。
    bool local;
    /// 本地模型状态镜像槽位。
    AsrModelStatusSlot statusSlot;
    /// 成员配置对象槽位。
    AsrConfigSlot configSlot;
    /// 是否有 AutoCommit 配置项；没有的后端恒为自动上屏。
    bool hasAutoCommit;
};

/// 顺序必须与 AsrBackendAnnotation 的枚举索引一致：
/// 0 openai、1 volcengine、2 mistral、3 sherpa_onnx、4 sherpa_offline、5 deepseek。
inline constexpr AsrBackendDescriptor kAsrBackends[] = {
    {"openai", AsrEngineKind::Openai,
     []() -> const char* { return _("OpenAI Compatible"); },
     "asr/openai", "conf/voiceinput-openai.conf", false,
     AsrModelStatusSlot::None, AsrConfigSlot::Openai, true},
    {"volcengine", AsrEngineKind::Volcengine,
     []() -> const char* { return _("Volcengine Doubao"); },
     "asr/volcengine", "conf/voiceinput-volcengine.conf", false,
     AsrModelStatusSlot::None, AsrConfigSlot::Volcengine, false},
    {"mistral", AsrEngineKind::Mistral,
     []() -> const char* { return _("Mistral Realtime"); },
     "asr/mistral", "conf/voiceinput-mistral.conf", false,
     AsrModelStatusSlot::None, AsrConfigSlot::Mistral, false},
    {"sherpa_onnx", AsrEngineKind::SherpaOnnx,
     []() -> const char* { return _("Sherpa-ONNX (Local Streaming)"); },
     "asr/sherpa_onnx", "conf/voiceinput-sherpa-onnx.conf", true,
     AsrModelStatusSlot::Online, AsrConfigSlot::SherpaOnnx, true},
    {"sherpa_offline", AsrEngineKind::SherpaOffline,
     []() -> const char* {
         return _("Sherpa-ONNX X-ASR (Local Non-streaming)");
     },
     "asr/sherpa_offline", "conf/voiceinput-sherpa-offline.conf", true,
     AsrModelStatusSlot::Offline, AsrConfigSlot::SherpaOffline, true},
    {"deepseek", AsrEngineKind::Deepseek,
     []() -> const char* { return _("DeepSeek ASR"); },
     "asr/deepseek", "conf/voiceinput-deepseek.conf", false,
     AsrModelStatusSlot::None, AsrConfigSlot::Deepseek, true},
};

/// 按后端名查找；未知名称返回 nullptr，调用方保留各自原有的回退行为。
inline const AsrBackendDescriptor* FindAsrBackend(std::string_view name) {
    for (const auto& backend : kAsrBackends) {
        if (name == backend.name) return &backend;
    }
    return nullptr;
}

/// 按 getSubConfig / setSubConfig 路径查找；未知路径返回 nullptr。
inline const AsrBackendDescriptor* FindAsrBackendByConfigPath(
    std::string_view path) {
    for (const auto& backend : kAsrBackends) {
        if (path == backend.subConfigPath) return &backend;
    }
    return nullptr;
}

inline constexpr char kAsrSubConfigUriPrefix[] =
    "fcitx://config/addon/voiceinput/";

/// 配置页使用的完整子配置 URI（SubConfigPath/0..N）。
inline std::string AsrSubConfigUri(const AsrBackendDescriptor& backend) {
    return std::string(kAsrSubConfigUriPrefix) + backend.subConfigPath;
}

} // namespace fcitx
