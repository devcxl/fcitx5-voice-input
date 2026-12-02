#pragma once

// 测试共用的有界等待：轮询谓词 / 有界地从队列取一项（不依赖任何测试框架）。
//
// 两种轮询语义都保留自原测试夹具，调用方的超时值与轮询节奏不变：
//   * WaitFor：先取样谓词，未成立且到期即返回 false；默认 2s/1ms，对应
//     pipeline 与 pipewire capture 夹具的既有参数。
//   * WaitForWithFinalProbe：到期后再取样一次谓词（2ms 轮询），对应 Mistral
//     会话夹具的既有语义。

#include <chrono>
#include <thread>

namespace test_support {

/// 有界轮询直到谓词成立。谓词在每次睡眠前取样，到期判定紧随本次取样之后。
template <typename Predicate>
bool WaitFor(Predicate predicate,
             std::chrono::milliseconds timeout = std::chrono::milliseconds(2000),
             std::chrono::milliseconds poll = std::chrono::milliseconds(1)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(poll);
    }
    return true;
}

/// 有界轮询直到谓词成立；到期后再取样一次，避免边界瞬时漏判。
template <typename Predicate>
bool WaitForWithFinalProbe(
    Predicate predicate, std::chrono::milliseconds timeout,
    std::chrono::milliseconds poll = std::chrono::milliseconds(2)) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(poll);
    }
    return predicate();
}

/// 有界地从队列取一项：成功与否取决于 timeout 内能否 TryPop 成功。
template <typename Queue, typename Item>
bool PopWithin(Queue& queue, Item& item, std::chrono::milliseconds timeout,
               std::chrono::milliseconds poll = std::chrono::milliseconds(1)) {
    return WaitFor([&] { return queue.TryPop(item); }, timeout, poll);
}

} // namespace test_support
