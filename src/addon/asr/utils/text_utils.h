#pragma once

#include <cstddef>
#include <string>

namespace fcitx {

/// 去掉首尾 ASCII 空白（空格、制表符、换行、回车）。
///
/// 与原 `find_first_not_of(" \t\n\r")` trim 语义一致：空串与全空白串
/// 都返回空串（显式处理 npos，避免 `npos + 1` 回绕带来的越界语义依赖）。
inline std::string TrimAsciiWhitespace(const std::string& text) {
    constexpr const char* kWhitespace = " \t\n\r";
    const std::size_t first = text.find_first_not_of(kWhitespace);
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = text.find_last_not_of(kWhitespace);
    return text.substr(first, last - first + 1);
}

} // namespace fcitx
