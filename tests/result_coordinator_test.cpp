#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "pipeline/result_coordinator.h"
#include "support/socket_util.h"
#include "support/test_wait.h"

namespace {

using namespace std::chrono_literals;
using fcitx::AsrResult;
using fcitx::ResultCoordinator;

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << message << '\n';
    return condition;
}

void Register(ResultCoordinator& coordinator, uint64_t id) {
    coordinator.RegisterSession(id, {1, id});
}

bool TestMoreThan128TerminalResultsAreRetained() {
    auto coordinator = std::make_shared<ResultCoordinator>();
    coordinator->Start(1, 1);
    for (uint64_t id = 1; id <= 130; ++id) Register(*coordinator, id);

    for (uint64_t id = 130; id > 0; --id) {
        coordinator->HandleAsrResult(std::to_string(id), true, id);
    }

    if (!Check(coordinator->ResultQueue().Size() == 130,
               "terminal results must not be dropped at the old queue limit")) {
        return false;
    }

    AsrResult result;
    for (uint64_t id = 1; id <= 130; ++id) {
        if (!Check(coordinator->ResultQueue().TryPop(result),
                   "every terminal result must remain available") ||
            !Check(result.utteranceId == id,
                   "terminal results must retain utterance order")) {
            return false;
        }
    }
    return true;
}

bool TestSkippedSessionRejectsLateCallback() {
    auto coordinator = std::make_shared<ResultCoordinator>();
    coordinator->Start(1, 1);
    Register(*coordinator, 1);
    Register(*coordinator, 2);

    coordinator->HandleAsrResult("B partial", false, 2);
    coordinator->SkipSession(2);
    coordinator->HandleAsrResult("B late", true, 2);
    coordinator->HandleAsrResult("A", true, 1);

    AsrResult result;
    return Check(coordinator->ResultQueue().TryPop(result),
                 "A terminal result must be delivered") &&
           Check(result.text == "A", "only A may be delivered") &&
           Check(!coordinator->ResultQueue().TryPop(result),
                 "skipped B callbacks must be discarded");
}

bool TestLlmWithoutCompletionFallsBackToTerminalRawText() {
    auto coordinator = std::make_shared<ResultCoordinator>();
    coordinator->SetLLMClient(
        std::make_shared<fcitx::LLMClient>(fcitx::LLMClient::Config{}));
    coordinator->Start(1, 1);
    Register(*coordinator, 1);
    Register(*coordinator, 2);

    coordinator->HandleAsrResult("A", true, 1);
    coordinator->HandleAsrResult("B", true, 2);

    if (!Check(coordinator->ResultQueue().Size() == 4,
               "missing LLM completion must fall back and unblock B")) {
        return false;
    }
    AsrResult result;
    const uint64_t expectedIds[] = {1, 1, 2, 2};
    for (uint64_t expectedId : expectedIds) {
        if (!Check(coordinator->ResultQueue().TryPop(result),
                   "raw and refined fallback results must be available") ||
            !Check(result.utteranceId == expectedId,
                   "fallback results must preserve utterance order")) {
            return false;
        }
    }
    return true;
}

bool TestRotateGenerationDiscardsOldSessionsAndAcceptsNew() {
    auto coordinator = std::make_shared<ResultCoordinator>();
    coordinator->Start(1, 1);
    Register(*coordinator, 1);
    coordinator->HandleAsrResult("old partial", false, 1);
    coordinator->SkipAllSessions();
    coordinator->RotateGeneration(2, 2);

    coordinator->HandleAsrResult("old late", true, 1);
    coordinator->RegisterSession(2, {2, 2});
    coordinator->HandleAsrResult("new", true, 2);

    AsrResult result;
    if (!Check(coordinator->ResultQueue().TryPop(result),
               "new generation result must be delivered after rotation") ||
        !Check(result.text == "new", "only new generation text may be delivered") ||
        !Check(result.generation == 2 && result.utteranceId == 2,
               "rotated result must carry the new generation and utterance id") ||
        !Check(!coordinator->ResultQueue().TryPop(result),
               "old generation partial/late results must be discarded")) {
        return false;
    }
    return true;
}

bool TestCloseWaitsForEnteredNotification() {
    auto coordinator = std::make_shared<ResultCoordinator>();
    coordinator->Start(1, 1);
    Register(*coordinator, 1);

    std::promise<void> notificationEntered;
    std::promise<void> releaseNotification;
    auto release = releaseNotification.get_future().share();
    std::atomic<int> notifications{0};
    coordinator->SetResultCallback([&](const std::string&) {
        ++notifications;
        notificationEntered.set_value();
        release.wait();
    });

    auto publisher = std::async(std::launch::async, [coordinator] {
        coordinator->HandleAsrResult("A", true, 1);
    });
    notificationEntered.get_future().wait();

    auto closer = std::async(std::launch::async, [coordinator] {
        coordinator->Close(2);
    });
    const bool closeBlocked =
        closer.wait_for(20ms) == std::future_status::timeout;
    releaseNotification.set_value();

    const bool publisherFinished =
        publisher.wait_for(1s) == std::future_status::ready;
    const bool closeFinished =
        closer.wait_for(1s) == std::future_status::ready;
    Register(*coordinator, 2);
    coordinator->HandleAsrResult("late", true, 2);

    return Check(closeBlocked,
                 "Close must wait for an entered notification callback") &&
           Check(publisherFinished,
                 "notification callback must finish") &&
           Check(closeFinished,
                 "Close must finish after the callback exits") &&
           Check(notifications.load() == 1,
                 "callbacks after Close returns must be rejected");
}

// 最小本地 HTTP 服务端：第一条 LLM 请求挂起直到 ReleaseFirst，用于构造
// “旧代次 final 的 LLM 请求仍在途”窗口；后续请求立即返回新代次结果。
class DelayedHttpServer {
public:
    ~DelayedHttpServer() { Stop(); }

    bool Start() {
        listenFd_ = fcitxws::ListenLoopback(4, port_);
        if (listenFd_ < 0) return false;
        fcitxws::SetSocketTimeouts(listenFd_, 50ms, 1000ms);
        thread_ = std::thread([this] { Serve(); });
        return true;
    }

    std::string Endpoint() const {
        return "http://127.0.0.1:" + std::to_string(port_);
    }

    bool WaitFirstRequest() {
        return test_support::WaitFor([&] {
            std::lock_guard<std::mutex> lock(mutex_);
            return firstRequestReceived_;
        });
    }

    void ReleaseFirst() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            releaseFirst_ = true;
        }
        cv_.notify_all();
    }

    void Stop() {
        stopping_.store(true);
        ReleaseFirst();
        if (thread_.joinable()) thread_.join();
        if (listenFd_ >= 0) {
            ::close(listenFd_);
            listenFd_ = -1;
        }
    }

private:
    static std::string ResponseFor(const char* text) {
        const std::string body =
            std::string("{\"choices\":[{\"message\":{\"content\":\"{\\\"text\\\":\\\"") +
            text + "\\\"}\"}}]}";
        return "HTTP/1.1 200 OK\r\n"
               "Content-Type: application/json\r\n"
               "Content-Length: " +
               std::to_string(body.size()) +
               "\r\nConnection: close\r\n\r\n" + body;
    }

    void Serve() {
        bool first = true;
        while (!stopping_.load()) {
            sockaddr_in addr{};
            socklen_t len = sizeof(addr);
            const int client = ::accept(listenFd_,
                                        reinterpret_cast<sockaddr*>(&addr), &len);
            if (client < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                    continue;
                break;
            }
            fcitxws::SetSocketTimeouts(client, 50ms, 1000ms);
            std::string request;
            if (!fcitxws::ReadHttpRequest(client, request, stopping_)) {
                ::close(client);
                continue;
            }
            if (first) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    firstRequestReceived_ = true;
                }
                cv_.notify_all();
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait_for(lock, 2s, [&] {
                    return releaseFirst_ || stopping_.load();
                });
                lock.unlock();
                first = false;
                if (!stopping_.load())
                    fcitxws::SendRaw(client, ResponseFor("old refined"),
                                     stopping_);
            } else {
                fcitxws::SendRaw(client, ResponseFor("new refined"),
                                 stopping_);
            }
            ::close(client);
        }
    }

    int listenFd_ = -1;
    uint16_t port_ = 0;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::mutex mutex_;
    std::condition_variable cv_;
    bool firstRequestReceived_ = false;
    bool releaseFirst_ = false;
};

bool TestOldGenerationInFlightLlmResultIsDropped() {
    DelayedHttpServer server;
    if (!Check(server.Start(), "fake LLM server must listen")) return false;

    fcitx::LLMClient::Config config;
    config.endpoint = server.Endpoint();
    config.apiKey = "placeholder-not-a-secret";
    config.model = "test-model";
    auto coordinator = std::make_shared<ResultCoordinator>();
    coordinator->SetLLMClient(std::make_shared<fcitx::LLMClient>(config));
    coordinator->SetLLMStream(false);
    coordinator->Start(1, 1);
    Register(*coordinator, 1);

    std::thread oldWorker([&] {
        coordinator->HandleAsrResult("old raw", true, 1);
    });
    const bool inFlight = server.WaitFirstRequest();
    if (!inFlight) {
        server.ReleaseFirst();
        oldWorker.join();
        return Check(false, "old-generation LLM request never became in flight");
    }

    // 旧代次 LLM 请求尚未返回时替换引擎：轮换代次应取消旧请求并丢弃其结果。
    coordinator->RotateGeneration(2, 2);
    server.ReleaseFirst();
    oldWorker.join();

    AsrResult result;
    if (!Check(!coordinator->ResultQueue().TryPop(result),
               "old-generation in-flight LLM result must be discarded")) {
        return false;
    }

    // 新代次正常走 LLM 后处理并交付。
    coordinator->RegisterSession(2, {2, 2});
    coordinator->HandleAsrResult("new raw", true, 2);
    bool sawOld = false;
    bool sawNewRefined = false;
    while (coordinator->ResultQueue().TryPop(result)) {
        if (result.text.find("old") != std::string::npos) sawOld = true;
        if (result.text == "new refined") sawNewRefined = true;
        if (!Check(result.generation == 2,
                   "only new-generation results may be delivered")) {
            return false;
        }
    }
    return Check(!sawOld, "old-generation text must not be delivered") &&
           Check(sawNewRefined,
                 "new-generation LLM result must be delivered after rotation");
}

} // namespace

int main() {
    return TestMoreThan128TerminalResultsAreRetained() &&
                   TestSkippedSessionRejectsLateCallback() &&
                   TestLlmWithoutCompletionFallsBackToTerminalRawText() &&
                   TestRotateGenerationDiscardsOldSessionsAndAcceptsNew() &&
                   TestOldGenerationInFlightLlmResultIsDropped() &&
                   TestCloseWaitsForEnteredNotification()
               ? 0
               : 1;
}
