#pragma once

#include <cstdint>

namespace fcitx {

/// 浮点 PCM（[-1, 1]）→ 16-bit PCM，超出范围时截断。
/// 所有录音/上传路径共用同一缩放常量，避免 32767/32768 语义漂移。
inline int16_t FloatToInt16(float sample) {
    if (sample < -1.0f) sample = -1.0f;
    if (sample > 1.0f) sample = 1.0f;
    return static_cast<int16_t>(sample * 32767.0f);
}

/// 16-bit PCM → 浮点 PCM（[-1, 1)），与 FloatToInt16 构成对称缩放。
inline float Int16ToFloat(int16_t sample) {
    return static_cast<float>(sample) * (1.0f / 32768.0f);
}

} // namespace fcitx
