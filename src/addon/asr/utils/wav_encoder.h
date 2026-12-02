#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace fcitx {

/// 将 [-1, 1] 浮点 PCM 编码为 16 kHz 单声道 16-bit PCM WAV。
/// 供 OpenAI Whisper / DeepSeek ASR 等整段上传后端复用。
std::vector<uint8_t> FloatPcmToWav(const float* pcm, size_t frames);

} // namespace fcitx
