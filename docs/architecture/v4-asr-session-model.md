# fcitx5-voice-input 架构设计 v4.1

> **状态:** 已实现（v0.4+ 代码基线，AsrSession/SessionReaper/ResultCoordinator 均已落地）。
> 本文是 v4 会话模型的详细设计文档；当前实现的权威描述以 [ARCHITECTURE.md](index.md) 为准。
> **审查:** [docs/architecture/reviews/2026-07-05-architecture-review.md](reviews/2026-07-05-architecture-review.md)
> **上一版:** [ARCHITECTURE.md](index.md) (v3)

---

## 设计原则

| 原则 | 含义 |
|------|------|
| **Pipeline 从不阻塞** | 所有 I/O 跑在引擎自有线程上，Pipeline 只做事件分发 |
| **会话即对象** | 每句语音是一个 `AsrSession`，有明确生命周期，不跟引擎绑死 |
| **接口表达语义，不表达协议** | `AsrSession` 只有 `FeedAudio`/`End`/`Cancel`，不知道 WS、HTTP、本地解码 |
| **有限资源边界** | 线程有上限 + 超时兜底，不出现僵尸线程 |
| **所有权清晰** | Pipeline 用 `shared_ptr` 持有 Session，Engine 用 `weak_ptr` 追踪，绝不悬空 |

---

## 新老架构对比

### 线程流对比

```
v3（当前）:
┌────────────────────────────────────────────────────────────────────┐
│ ASR Worker Loop (单线程)                                            │
│  while running:                                                    │
│    event = speechEventQueue_.Pop()                                 │
│    switch event.type:                                              │
│      Begin:                                                        │
│        pendingAsrAudio_.clear()                                    │
│        asrEngine_->Start()  ──→ 创建 WS 子线程                     │
│      Audio:                                                        │
│        pendingAsrAudio_ += event.pcm                               │
│        if pendingAsrAudio_ >= 200ms:                               │
│          asrEngine_->FeedAudio(data)  ──→ 入队 audioChunks_        │
│      End:                                                          │
│        flush remaining audio                                       │
│        asrEngine_->Stop()  ──→ set finished_=true                  │
│                              ──→ push empty sentinel               │
│                              ──→ workerThread_->join()  ←─ 阻塞    │
│                                            │                      │
│                                            │ (最多等 30s)          │
│                                            ▼                      │
│                                ←─ join 返回，才能处理下一句       │
└────────────────────────────────────────────────────────────────────┘

v4.1（提案）:
┌────────────────────────────────────────────────────────────────────┐
│ ASR Event Dispatcher (单线程，永不阻塞)                             │
│  while running:                                                    │
│    event = speechEventQueue_.WaitPop(500ms)                         │
│    switch event.type:                                              │
│      Begin:                                                        │
│        if activeSession_:                                          │
│          activeSession_->Cancel()                                  │
│          reaper_->Add(std::move(activeSession_))                   │
│        activeSession_ = asrEngine_->StartSession()                 │
│        // 立即返回，新 WS 握手在后台                                │
│      Audio:                                                        │
│        if activeSession_:                                          │
│          activeSession_->FeedAudio(data)                           │
│      End:                                                          │
│        if activeSession_:                                          │
│          activeSession_->End()    // 立即返回                       │
│          reaper_->Add(std::move(activeSession_))                   │
│      Cancel:                                                       │
│        if activeSession_:                                          │
│          activeSession_->Cancel()  // 立即返回                      │
│          reaper_->Add(std::move(activeSession_))                   │
│                                                                    │
│  // 已结束会话交给 SessionReaper 线程: join + 清理                 │
└────────────────────────────────────────────────────────────────────┘
```

> 实际实现按上述语义：分发循环用 `ThreadSafeQueue::WaitPop`（500ms 上限）而非忙等，`Pause()` 通过 `Stop()` 唤醒；已结束会话由 `SessionReaper::Add()` 接收，回收线程异步 join，分发线程不等待。

### 生命周期对比

```
v3:
Pipeline ─→ unique_ptr<AsrEngine>
                │
                └─ Start() → 创建线程
                   FeedAudio()
                   Stop() → join() → 线程结束     ← 同步等
                              │
                              └ 线程结束后 Pipeline 才能继续

v4.1:
Pipeline ─→ shared_ptr<AsrSession> activeSession_
                │
                ├─ StartSession() → shared_ptr → 新线程跑
                ├─ FeedAudio() → 入队
                ├─ End() → 设标志，立即回 ← 不等
                ├─ Cancel() → 设标志，立即回  ← 不等
                │
                └ SessionReaper → join + 析构     ← 后台等

Engine ─→ weak_ptr<AsrSession> 追踪活跃 Session
                │
                └─ CancelAllSessions(): 遍历 weak_ptr.lock() → Cancel()
```

---

## 核心接口

### AsrSession — 一句话的抽象

```cpp
/// 一次语音识别会话。FeedAudio / End / Cancel 必须线程安全。
/// 实现必须启用 enable_shared_from_this，worker 线程以 shared_ptr 保活会话
/// 或共享 State，绝不捕获裸 this。
class AsrSession : public std::enable_shared_from_this<AsrSession> {
public:
    struct State {
        std::atomic<bool> cancelled{false};
        std::atomic<bool> finished{false};
        WorkerCompletion workerDone;   // mutex + condition_variable，join 等待标志
        uint64_t sessionId{0};
    };

    virtual ~AsrSession();

    virtual void FeedAudio(const float* pcm, size_t frames) = 0;

    /// 标记语音结束，启动最终识别流程。永不阻塞。
    /// 结果通过 resultCb_ 回调，回调参数携带 sessionId。
    virtual void End() = 0;

    /// 强制取消。永不阻塞。
    /// 设 cancelled 标志并唤醒 worker；线程在有限时间内自行退出，由 Reaper 线程 join。
    virtual void Cancel() = 0;

    /// 获取共享状态（用于 Engine 追踪 + Reaper 判断）
    std::shared_ptr<State> GetState() const { return state_; }

    /// 用于 Reaper 线程 join：等待 workerDone 条件变量，超时后 detach。
    virtual void JoinWithTimeout(std::chrono::milliseconds timeout) = 0;

protected:
    std::shared_ptr<State> state_ = std::make_shared<State>();
    ResultCallback resultCb_;
};
```

### AsrEngine — 会话工厂

```cpp
class AsrEngine {
public:
    static constexpr size_t kMaxActiveSessions = 3;

    virtual ~AsrEngine();

    virtual bool Init(const Config& config) = 0;

    /// 创建新会话，内部用 weak_ptr 追踪。
    /// 容量已满时同时返回被取消的最旧会话 ID（调用方负责跳过其结果）。
    virtual AsrSessionStart StartSession() = 0;

    /// 取消所有由本 Engine 创建的活跃 Session。
    /// 用于 deactivate / backend 切换 / 配置热更新前。
    virtual void CancelAllSessions() = 0;

    virtual const char* Name() const = 0;

    void SetResultCallback(AsrSession::ResultCallback cb);
    void SetErrorCallback(AsrSession::ErrorCallback cb);

protected:
    /// 容量裁剪 → 分配 id → 构造（锁外）→ 登记回调与 weak_ptr。
    template <typename SessionFactory>
    AsrSessionStart StartSessionWith(SessionFactory&& factory);

    AsrSession::ResultCallback resultCb_;
    AsrSession::ErrorCallback errorCb_;

    std::mutex sessionsMutex_;
    std::unordered_map<uint64_t, std::weak_ptr<AsrSession>> sessions_;
};
```

### SessionReaper — 会话回收器

```cpp
/// 独立线程，负责 join 已 End/Cancel 的 Session，释放资源。
/// 避免 Pipeline 线程被阻塞，也避免 main 线程析构时 detach。
///
/// Pipeline 通过 Add() 投递已结束的 Session，回收线程按 15s 上限
/// JoinWithTimeout；不保留常驻 draining 容器，也不阻塞暂停/热切换。
class SessionReaper {
public:
    SessionReaper();
    ~SessionReaper();   // 入队 nullptr 哨兵、join 回收线程，再对残留会话 Cancel + 零超时 join

    void Add(std::shared_ptr<AsrSession> session);

private:
    void ReaperLoop();
    std::unique_ptr<std::thread> thread_;
    ThreadSafeQueue<std::shared_ptr<AsrSession>> reapQueue_;
    std::atomic<bool> running_{false};
};
```

---

## 线程模型

```
主线程 (Fcitx5 事件循环)
  │  PollResults → commitString (带 sessionId 过滤)
  │
事件分发线程 (ASR Event Dispatcher)
  │  消费 SpeechEvent → 调用 Session 方法（永不 I/O）
  │
Session 线程 (每个 Session 一个)
  │  HTTP/WS I/O，完成后 resultCb_
  │
SessionReaper 线程
  │  后台 join 已结束的 Session，清理资源
  │
  └─ 所有线程都是有限生命周期 + 超时兜底
```

### 超时保障

| 后端 | 参数 | 现状 |
|------|------|------|
| OpenAI whisper/chat | `CURLOPT_TIMEOUT=30s`, `CONNECTTIMEOUT=10s` | 单次 HTTP 请求最长 30s；**可能超过** `SessionReaper` 的 `JoinWithTimeout(15s)` 预算，超出后由回收线程 detach（现状，本文不收敛） |
| DeepSeek | `CURLOPT_TIMEOUT=30s`, `CONNECTTIMEOUT=10s` | 单次 HTTP 请求最长 30s；与 OpenAI 上传同样**可能超过** `SessionReaper` 的 `JoinWithTimeout(15s)` 预算，超出后由回收线程 detach（现状） |
| OpenAI Realtime | `CONNECTTIMEOUT=10s`, `CURLOPT_TIMEOUT=15s`；WS 发送单次预算 10s、`End` 总预算 8s | 建连 15s 内失败退出；`End()` 在 8s 预算内交出兜底 final |
| Volcengine | `CONNECTTIMEOUT=10s`, `CURLOPT_TIMEOUT=15s`；recv 轮询切片 20ms（End 路径 50ms） | 线程 15s 内退出 |
| Mistral | `CONNECTTIMEOUT=10s`, `CURLOPT_TIMEOUT=15s`；WS 发送/收尾同 `WsDeadline` 预算 | 线程 15s 内退出 |
| LLM 后处理 | `CURLOPT_TIMEOUT=30s`, `CONNECTTIMEOUT=10s` | 超时后兜底提交原始文本 |
| Cancel | 主动 `curl_easy_cleanup` + close socket | 不再阻塞在 recv |

> 上表是**现状值**，不是「网络请求 10s 内结束」的设计目标：OpenAI 上传/chat 与 DeepSeek 的 30s 上界大于 reaper 的 15s join 预算，两者是否需要收敛由后续任务单独判断。

### 线程上限

| 类型 | 上限 | 超限策略 |
|------|------|----------|
| 活跃 Session | 3 | 取消最旧的 Session |
| 回收队列（Reaper 积压） | 无显式上限 | 会话在 `SessionReaper` 队列排队，逐个 `JoinWithTimeout(15s)`；积压只延后释放，不阻塞分发线程 |

---

## 结果过滤

每个 `AsrResult` 携带 `sessionId` / `utteranceId` / `generation`，过滤与提交分两段：

```cpp
struct AsrResult {
    std::string text;
    uint64_t generation;      // 过滤 activate/deactivate 过期
    uint64_t sessionId;       // 过滤 cancelled / 被替换会话的残留结果
    uint64_t utteranceId;     // OrderedResultBuffer 的序键
    bool isLLMRefined;
    bool isPartial;
    bool isError;
};
```

- 分发线程在 `Begin` 时调用 `ResultCoordinator::RegisterSession(sessionId, {generation, utteranceId})`；容量裁剪、替换旧会话、`Cancel` 等路径先 `SkipSession()`，构造期即失败的会话用 `SkipUtterance()`。
- `ResultCoordinator::RegisterSession()` 只在 `accepting_` 且 generation 等于当前时登记；`HandleAsrResult()` 对未登记（已 Skip / 过期）会话的结果直接丢弃，最终结果交给 `OrderedResultBuffer` 按 utteranceId 保序。
- `ResultQueue` → `eventDispatcher_.schedule()` → 主线程 `PollResults()`；主线程只提交 generation 匹配当前激活的结果，不再按 `activeSessionId_` 比较（该字段在 `End`/`Cancel` 时即清零）。

---

## 队列架构（现状）

```
Capture → [FrameQueue] → VAD → [SpeechEventQueue] → Pipeline → [ResultQueue] → commit
          1024 帧(≈32s)         256 事件                       无界（默认构造容量 0）
```

### 队列满时策略（现状）

有界队列共用 `ThreadSafeQueue::Push()` 的单一策略：满时 `pop()` 掉最旧元素再压入新元素。**没有**事件感知的优先级子队列，`End` / `Cancel` 与 `Audio` 走同一通道，极端积压时同样会被丢弃。

| 队列 | 容量 | 满时行为 | 风险 |
|------|------|---------|------|
| `FrameQueue` | 1024 帧（≈32s） | 丢最旧帧 | 消费端长期落后时只保留最近约 32s 音频 |
| `SpeechEventQueue` | 256 事件 | 丢最旧事件 | 丢弃 `End` 会让该段会话永不结束（只能等保序闸门 40s 停滞放行）；丢弃 `Cancel` 会让旧会话残留 |
| `ResultQueue` | 无界（容量 0） | 不丢弃 | 终态由 `ResultCoordinator` 保证不丢；主线程长期不消费时内存无界增长 |

> 「事件感知队列、`End`/`Cancel` 走高优先级通道」曾是 v4.1 的设计草案，**并未落地**；若确需该保护（例如满队列至少保留 `End`/`Cancel`）应另立增强 issue 实现，不是本文描述的现状。

---

## Pipeline 伪代码（完整版）

```cpp
void Pipeline::AsrDispatcherLoop() {
    auto lastStaleCheck = Clock::now();
    while (running_) {
        SpeechEvent ev;
        const bool haveEvent = speechEventQueue_.WaitPop(ev, 500ms);
        if (!running_) break;

        const auto now = Clock::now();
        if (now - lastStaleCheck >= 500ms) {
            lastStaleCheck = now;
            // 检查保序闸门是否有停滞段需要放行
            results_->ExpireStale();
        }
        if (!haveEvent) continue;

        switch (ev.type) {
        case Begin: {
            std::unique_lock<std::mutex> engineLock(engineMutex_);
            if (!running_ || !asrEngine_) break;
            if (activeSession_) {
                results_->SkipSession(activeSessionId_);
                activeSession_->Cancel();
                reaper_->Add(std::move(activeSession_));
                activeSessionId_ = 0;
            }
            const uint64_t uid = ++utteranceCounter_;
            auto start = asrEngine_->StartSession();
            if (start.cancelledSessionId) {
                results_->SkipSession(*start.cancelledSessionId);  // 容量裁剪
            }
            activeSession_ = std::move(start.session);
            if (!activeSession_ || activeSession_->GetState()->finished) {
                results_->SkipUtterance(uid);   // 无会话 / 构造期已失败
                activeSession_.reset();
                break;
            }
            activeSessionId_ = activeSession_->GetState()->sessionId;
            results_->RegisterSession(activeSessionId_, {generation_, uid});
            activeSession_->StartWorker();
            pendingAsrAudio_.clear();
            break;
        }

        case Audio: {
            if (!activeSession_ || ev.pcm.empty()) break;
            for (int16_t sample : ev.pcm) {
                pendingAsrAudio_.push_back(Int16ToFloat(sample));
            }
            // 3200 samples = 200ms
            if (pendingAsrAudio_.size() >= 3200) {
                activeSession_->FeedAudio(pendingAsrAudio_.data(),
                                          pendingAsrAudio_.size());
                pendingAsrAudio_.clear();
            }
            break;
        }

        case End:
            if (activeSession_) {
                if (!pendingAsrAudio_.empty()) {
                    activeSession_->FeedAudio(pendingAsrAudio_.data(),
                                              pendingAsrAudio_.size());
                    pendingAsrAudio_.clear();
                }
                activeSession_->End();
                reaper_->Add(std::move(activeSession_));
                activeSessionId_ = 0;
            }
            break;

        case Cancel:
            if (activeSession_) {
                results_->SkipSession(activeSessionId_);
                activeSession_->Cancel();
                reaper_->Add(std::move(activeSession_));
                activeSessionId_ = 0;
            }
            pendingAsrAudio_.clear();
            break;
        }
    }
}
```

---

## 状态迁移（配置热更新 & backend 切换）

```
用户修改配置
    │
    ▼
setConfig(rawConfig)
    │
    ├─ 1. pausePipeline()    ← 停止事件分发，不释放资源
    │       asrDispatcherRunning_ = false;
    │       speechEventQueue_.Clear();
    │
    ├─ 2. CancelAllSessions()
    │       asrEngine_->CancelAllSessions();
    │       activeSession_->Cancel();
    │       reaper_->Add(std::move(activeSession_));   ← 异步回收，不等待
    │
    ├─ 3. ReplaceAsrEngine()   ← 仅 backend 切换时
    │       asrEngine_ = CreateAsrEngine();
    │
    ├─ 4. asrEngine_->Init(newConfig)
    │
    └─ 5. resumePipeline()
            asrDispatcherRunning_ = true;
```

> 现状：配置热更新与后端切换由 `engine_backend.cpp` 的 `ReloadAsrBackend()` 实现。云端后端仍在主线程同步替换，本地模型的准备则交给 `AsrPrepareCoordinator` 的后台线程，完成后才把引擎交给 pipeline；上方流程是 v4 会话模型的设计语义，不含本地模型异步准备细节，运行时顺序见 [runtime-call-sequence.md](runtime-call-sequence.md) §3.1。

---

## 暂不实现的功能（v4.1 范围外）

| 功能 | 原因 | 未来版本 |
|------|------|---------|
| ConnectionPool（WS 连接复用） | WS 协议的 reset 语义不统一，引入状态污染风险 | v4.2 |
| 每句一个 WS 连接 | 简单可靠，稳定后评估复用 | v4.1 ✅ |
| 自动重试 | 先保证基础正确，再考虑可靠性 | v4.3 |
| 本地 ASR sherpa-onnx | 原计划 v5；v0.6 已接入流式与 X-ASR 离线两个本地后端 | 已交付 ✅ |

---

## 从 v3 迁移路径

> 迁移已随 v0.4 完成：接口定义（Phase 1）、资源保障（Phase 2）、配置热更新安全（Phase 3）均已落地。

### Phase 1: 接口定义 + 生命周期安全（P0）

1. 新增 `AsrSession` 基类（`shared_from_this` + `State` + `JoinWithTimeout`）
2. 新增 `SessionReaper` 类
3. `AsrEngine` 改为工厂模式，`StartSession()` 返回 `AsrSessionStart`（会话 + 被容量裁剪的旧会话 ID）
4. Engine 内部 `weak_ptr` 追踪活跃 Session
5. Pipeline 改用 `shared_ptr` + `SessionReaper`（不保留常驻 draining 容器）
6. 所有 `resultCb_` 结果带 `sessionId`

### Phase 2: 资源保障

7. Volcengine recv 加 500ms 轮询超时 + Cancel 时 close socket
8. 队列加容量上限（事件感知优先级未落地，见「队列架构（现状）」）
9. `maxActiveSessions=3` 限制

### Phase 3: 配置热更新安全

10. `pause/resume` Pipeline 状态
11. 会话取消后交 `SessionReaper` 异步 join（暂停/热切换不等待旧 Session 结束）
12. 配置更新顺序: pause → cancel → replace → init → resume（旧会话交 Reaper 异步回收）

---

## 附录：审查中发现的 v4 问题及修复

| # | 问题 | v4 原文 | v4.1 修复 |
|---|------|---------|-----------|
| 1 | UAF | `unique_ptr` + `reset()` 后线程还在访问 `this` | `shared_ptr` + `SessionReaper` 回收队列 |
| 2 | 析构 `detach` 危险 | `Cancel()` 超时后直接 `detach()` | `JoinWithTimeout` + Reaper 线程统一回收 |
| 3 | 所有权矛盾 | `unique_ptr` 给 Pipeline 但 Engine 又要取消 | `shared_ptr` + Engine 内部 `weak_ptr` 追踪 |
| 4 | 取消后结果误提交 | 无 sessionId 过滤 | 所有 `AsrResult` 带 `sessionId`，`ResultCoordinator` 按登记/跳过结果过滤 |
| 5 | 队列丢弃不安全 | 统一"丢弃最旧" | 设计为事件感知队列、`End`/`Cancel` 优先保留；**未落地**，现状见「队列架构（现状）」 |
| 6 | 连接池过早 | 引入 ConnectionPool | 暂不实现，一句话一个 WS 连接 |
| 7 | Cancel 只设标志不够 | 仅 `cancelled_ = true` | + 短超时轮询 + 主动 close socket + curl 超时 |
| 8 | 线程峰值 | 无限制 | `maxActiveSessions=3` |
| 9 | 热更新竞态 | `Init` 可多次调用 | pause → cancel → drain → replace → init → resume |

---

*—— 架构设计 v4.1，经审查修订。*
