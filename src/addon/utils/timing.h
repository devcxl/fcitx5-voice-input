#pragma once

#include <chrono>

namespace fcitx {

using Clock = std::chrono::steady_clock;

/// 从 start 到 end（默认当前时刻）的毫秒数，用于 timing 日志。
inline auto Milliseconds(Clock::time_point start,
                        Clock::time_point end = Clock::now()) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(end - start)
        .count();
}

} // namespace fcitx
