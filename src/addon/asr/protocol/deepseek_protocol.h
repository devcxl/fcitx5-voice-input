#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fcitx::deepseek_protocol {

/// 构造 DeepSeek ASR（POST /tools/asr）的 multipart/form-data 请求体。
///
/// DeepSeek 只接受 `file` 字段：没有语种参数（语种自动识别），也没有
/// OpenAI Whisper 式的 `model` 字段。多发的未知字段可能被严格校验的
/// 端点拒绝，因此这里只发送音频。
inline std::string BuildMultipartBody(const std::vector<uint8_t>& wavData,
                                      const std::string& boundary) {
    std::string body;
    body.reserve(wavData.size() + boundary.size() * 4 + 128);
    body += "--" + boundary + "\r\n";
    body += "Content-Disposition: form-data; name=\"file\"; "
            "filename=\"audio.wav\"\r\n";
    body += "Content-Type: audio/wav\r\n\r\n";
    if (!wavData.empty()) {
        body.append(reinterpret_cast<const char*>(wavData.data()),
                    wavData.size());
    }
    body += "\r\n--" + boundary + "--\r\n";
    return body;
}

} // namespace fcitx::deepseek_protocol
