#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../utils/multipart_form.h"

namespace fcitx::deepseek_protocol {

/// 构造 DeepSeek ASR（POST /tools/asr）的 multipart/form-data 请求体。
///
/// DeepSeek 只接受 `file` 字段：没有语种参数（语种自动识别），也没有
/// OpenAI Whisper 式的 `model` 字段。多发的未知字段可能被严格校验的
/// 端点拒绝，因此这里只发送音频。字节布局统一由
/// fcitx::BuildMultipartBody 生成（与 OpenAI Whisper 上传共用）。
inline std::string BuildMultipartBody(const std::vector<uint8_t>& wavData,
                                      const std::string& boundary) {
    return fcitx::BuildMultipartBody(boundary, {}, wavData, "audio.wav",
                                     "audio/wav");
}

} // namespace fcitx::deepseek_protocol
