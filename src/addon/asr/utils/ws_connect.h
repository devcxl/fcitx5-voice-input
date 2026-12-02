#pragma once

#include <cstddef>

#include <curl/curl.h>
#include <fcitx-utils/log.h>

#include "ws_deadline.h"

namespace fcitx {

/// 发送 WS CLOSE 帧；失败仅告警，连接由调用方随后 reset/cleanup 回收。
inline void CloseWebSocket(CURL* curl, const char* logTag) {
    if (!curl) return;
    size_t sent = 0;
    const CURLcode result = curl_ws_send(curl, "", 0, &sent, 0, CURLWS_CLOSE);
    if (result != CURLE_OK)
        FCITX_WARN() << logTag << " WS close failed: "
                     << curl_easy_strerror(result);
}

/// connect-only WS 的公共配置：CONNECT_ONLY=2、建连超时/UA/NOPROGRESS 与中止回调。
///
/// libcurl 只约束传输阶段；connect-only 的 perform 循环靠 XFERINFOFUNCTION 响应
/// WsAbort（cancelled/finished），避免 End 之后仍等满 CONNECTTIMEOUT。
/// `abort` 必须由调用方保活到本次 curl_easy_perform 返回（通常为会话成员）。
inline void ConfigureWsConnect(CURL* curl, const char* url,
                               curl_slist* headers, WsAbort& abort) {
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "fcitx5-voice-input/0.1.0");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, WsAbortProgressCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &abort);
}

} // namespace fcitx
