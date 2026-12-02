#pragma once

#include <atomic>
#include <cstddef>
#include <string>

#include <curl/curl.h>

namespace fcitx {

/// libcurl 写入回调：把响应追加到 std::string。
inline size_t WriteCallback(void* contents, size_t size, size_t nmemb,
                            void* userp) {
    auto* response = static_cast<std::string*>(userp);
    response->append(static_cast<char*>(contents), size * nmemb);
    return size * nmemb;
}

/// 进度回调：取消标志置位时返回非 0，中止在途 HTTP 传输。
inline int CancelProgressCallback(void* clientp, curl_off_t, curl_off_t,
                                  curl_off_t, curl_off_t) {
    auto* cancelled = static_cast<std::atomic<bool>*>(clientp);
    return cancelled->load() ? 1 : 0;
}

} // namespace fcitx
