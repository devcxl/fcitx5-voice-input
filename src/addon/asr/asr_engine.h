#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#include "asr_session.h"

namespace fcitx {

struct AsrSessionStart {
    std::shared_ptr<AsrSession> session;
    std::optional<uint64_t> cancelledSessionId;
};

/// 本地后端已加载模型的清单身份。
///
/// 由后端在 Init() 成功后缓存并返回；云端后端、未成功 Init 或无法确定时
/// valid=false。调用方（状态镜像、GUI）不得为空值编造版本。
struct AsrModelIdentity {
    bool valid = false;
    std::string id;       // 清单 id，例如 "online-zipformer"
    std::string version;  // 不可变版本目录名
};

/// ASR 后端引擎，全局单例（由 Pipeline 持有）。
/// 工厂模式：StartSession() 返回独立会话及容量取消结果。
/// 内部用 weak_ptr 追踪活跃 Session，用于批量取消。
class AsrEngine {
public:
    static constexpr size_t kMaxActiveSessions = 3;

    struct Config {
        // Common
        std::string modelName;

        // Sherpa-onnx / Zipformer (local)
        std::string hotwordsFile;
        float hotwordsScore = 1.5f;
        int numThreads = 2;

        // OpenAI-compatible (cloud)
        std::string apiEndpoint;
        std::string apiKey;
        std::string language = "zh";
        std::string apiMode = "whisper";     // "whisper" or "chat" or "realtime"

        // Chat Completions 模式：DashScope 扩展字段 asr_options.enable_itn
        bool enableItn = true;

        // OpenAI Realtime (streaming): periodic commit interval for long speech
        int commitIntervalMs = 5000;

        // Mistral Realtime: target streaming delay (ms) to trade latency for accuracy
        int targetStreamingDelayMs = 0;

        // Volcengine Doubao streaming ASR (cloud)
        std::string authMode;
        std::string appKey;
        std::string accessKey;
        std::string resourceId;
        int chunkMs = 200;
        /// ITN 开关。与 OpenAI 的 enableItn 只差大小写，故加后端前缀避免混淆。
        bool volcengineEnableItn = true;
        bool enablePunc = true;
        bool enableDdc = false;
        bool enableNonstream = true;
        int endWindowMs = 800;
    };

    virtual ~AsrEngine();

    /// 初始化引擎，加载配置。可多次调用以热更新。
    /// 调用时若有活跃 Session，调用方应先 CancelAllSessions。
    virtual bool Init(const Config& config) = 0;

    /// 创建新识别会话；若容量已满，同时返回实际取消的旧会话 ID。
    /// 调用方完成 session 映射和回调登记后再启动 worker。
    virtual AsrSessionStart StartSession() = 0;

    /// 取消所有由本 Engine 创建的活跃 Session。
    virtual void CancelAllSessions();

    /// 后端标识：仅供日志/诊断与测试断言使用，运行时行为不得依赖它。
    virtual const char* Name() const = 0;

    /// 已加载模型的身份（仅本地后端有意义）。
    /// 未成功 Init、云端后端或无法确定时返回 valid=false；调用方不得据此编造版本。
    virtual AsrModelIdentity ModelIdentity() const { return {}; }

    void SetResultCallback(AsrSession::ResultCallback cb) { resultCb_ = std::move(cb); }
    void SetErrorCallback(AsrSession::ErrorCallback cb) { errorCb_ = std::move(cb); }

protected:
    static uint64_t NextSessionId() {
        return nextSessionId_.fetch_add(1, std::memory_order_relaxed);
    }

    std::optional<uint64_t> CancelOldestSessionIfLimitReachedLocked() {
        for (auto it = sessions_.begin(); it != sessions_.end();) {
            if (it->second.expired()) {
                it = sessions_.erase(it);
            } else {
                ++it;
            }
        }
        if (sessions_.size() < kMaxActiveSessions) {
            return std::nullopt;
        }

        auto oldest = sessions_.begin();
        for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
            auto session = it->second.lock();
            auto oldestSession = oldest->second.lock();
            if (session && (!oldestSession ||
                            session->GetState()->sessionId <
                                oldestSession->GetState()->sessionId)) {
                oldest = it;
            }
        }

        const auto sessionId = oldest->first;
        if (auto session = oldest->second.lock()) {
            session->Cancel();
        }
        sessions_.erase(oldest);
        return sessionId;
    }

    /// 会话创建与登记的公共流程：容量裁剪 → 分配 id → 构造（锁外）→ 登记回调与弱引用。
    ///
    /// 构造不持 sessionsMutex_：会话构造可能同步触发错误/结果回调（如凭据缺失），
    /// 持锁回调若重入 CancelAllSessions 会自锁。容量裁剪与 id 分配仍在同一临界区，
    /// 并发 StartSession 的容量判定语义不变。
    /// factory 返回 nullptr（如本地模型未加载）时不登记会话，仍返回已裁剪的旧会话 id。
    template <typename SessionFactory>
    AsrSessionStart StartSessionWith(SessionFactory&& factory) {
        uint64_t sid = 0;
        std::optional<uint64_t> cancelledSessionId;
        {
            std::lock_guard<std::mutex> lock(sessionsMutex_);
            cancelledSessionId = CancelOldestSessionIfLimitReachedLocked();
            sid = NextSessionId();
        }

        auto session = factory(sid);
        if (!session) return {nullptr, cancelledSessionId};

        session->SetResultCallback(resultCb_);
        {
            std::lock_guard<std::mutex> lock(sessionsMutex_);
            sessions_[sid] = session;
        }
        return {std::move(session), cancelledSessionId};
    }

    AsrSession::ResultCallback resultCb_;
    AsrSession::ErrorCallback errorCb_;

    std::mutex sessionsMutex_;
    std::unordered_map<uint64_t, std::weak_ptr<AsrSession>> sessions_;

private:
    inline static std::atomic<uint64_t> nextSessionId_{1};
};

} // namespace fcitx
