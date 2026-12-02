#pragma once

// 假 WS 服务端共用的阻塞 socket 原语（有界、可中断、无 SIGPIPE）。
//
// 从 fake_ws_server.h 与 mistral_ws_server.h 的两份重复实现提取：
//   * 监听 setup、SO_RCVTIMEO/SO_SNDTIMEO、HTTP 请求读取、整包发送、
//     可中断睡眠、HTTP 头取值。
// 握手报文内容与各自的协议交互（回放 vs 事件校验）仍留在原夹具中。
//
// 有界与失败安全：所有收发循环轮询 stopping，socket 超时兜底，任何阻塞调用
// 都不会无限等待；发送用 MSG_NOSIGNAL 并处理短写/EINTR/EAGAIN。

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace fcitxws {

/// 在 127.0.0.1 的临时端口上监听。成功返回 listen fd 并写入端口；失败返回 -1
/// （内部已关闭 fd，调用方的 Stop() 无需再处理）。
inline int ListenLoopback(int backlog, uint16_t& port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    socklen_t len = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        ::close(fd);
        return -1;
    }
    if (::listen(fd, backlog) != 0) {
        ::close(fd);
        return -1;
    }
    port = ntohs(addr.sin_port);
    return fd;
}

/// 设置接收/发送超时（毫秒），让所有阻塞调用都能周期性回到 stopping 检查。
inline void SetSocketTimeouts(int fd, std::chrono::milliseconds receive,
                              std::chrono::milliseconds send) {
    const auto toTimeval = [](std::chrono::milliseconds ms) {
        timeval tv{};
        tv.tv_sec = static_cast<long>(ms.count() / 1000);
        tv.tv_usec = static_cast<long>((ms.count() % 1000) * 1000);
        return tv;
    };
    timeval rcv = toTimeval(receive);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rcv, sizeof(rcv));
    timeval snd = toTimeval(send);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof(snd));
}

/// 读取 HTTP 请求头直到空行；stopping 置位或对端关闭时返回 false。
inline bool ReadHttpRequest(int fd, std::string& request,
                            const std::atomic<bool>& stopping) {
    std::array<char, 4096> buf{};
    while (!stopping.load() && request.find("\r\n\r\n") == std::string::npos) {
        const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
        if (n > 0) {
            request.append(buf.data(), size_t(n));
            continue;
        }
        if (n == 0) return false;                 // 客户端关闭
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) continue;  // SO_RCVTIMEO
        return false;
    }
    return request.find("\r\n\r\n") != std::string::npos;
}

/// 整包发送：处理短写/EINTR/EAGAIN，对端关闭不触发 SIGPIPE。
inline bool SendAll(int fd, const uint8_t* data, size_t size,
                    const std::atomic<bool>& stopping) {
    size_t off = 0;
    while (off < size) {
        if (stopping.load()) return false;
        const ssize_t n = ::send(fd, data + off, size - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += size_t(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        return false;
    }
    return true;
}

inline bool SendRaw(int fd, const std::string& data,
                    const std::atomic<bool>& stopping) {
    return SendAll(fd, reinterpret_cast<const uint8_t*>(data.data()),
                   data.size(), stopping);
}

/// 以 5ms 步进等待，stopping 置位即可提前返回。
inline void SleepInterruptible(std::chrono::milliseconds total,
                               const std::atomic<bool>& stopping) {
    const auto deadline = std::chrono::steady_clock::now() + total;
    while (!stopping.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
}

/// 取 HTTP 请求中首个 `<name>` 头的值（跳过前导空格，止于 CRLF）。
/// 头缺失时返回空串。
inline std::string HeaderValue(const std::string& request, const char* name) {
    const size_t pos = request.find(name);
    if (pos == std::string::npos) return {};
    size_t start = pos + std::strlen(name);
    while (start < request.size() && request[start] == ' ') ++start;
    const size_t end = request.find("\r\n", start);
    return request.substr(start, end - start);
}

} // namespace fcitxws
