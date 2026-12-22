# fcitx5-voice-input 架构设计

> **状态:** 当前实现文档（与代码同步）。

## 设计目标

1. **无常驻 daemon** — 识别逻辑跑在 Fcitx5 addon 内部；安装模型时使用一次性进程
2. **图形配置** — 通过 fcitx5-configtool 管理本地模型；安装器是内部程序，不作为稳定 CLI
3. **addon 不依赖 Qt** — 模型管理界面是独立的 Qt 配置插件，复用系统 Qt
4. **默认云端 ASR，可选本地 ASR** — 默认 OpenAI 兼容 API（whisper-1）；可切换到本地 sherpa-onnx（流式 / X-ASR 非流式），语音不出本机
5. **最小依赖** — addon 使用 Fcitx5、PipeWire/PulseAudio、jsoncpp、libcurl、OpenSSL 和 onnxruntime；模型安装器另用 libarchive

---

## 一句话架构

> **一个 Fcitx5 Addon（共享库），内部三个工作线程（Capture / VAD Worker / ASR Dispatcher + 会话线程）。**

```
Fcitx5 进程 (voice-input-addon.so)
├── [主线] 输入法激活/停用、状态显示、上屏（EventDispatcher 轮询结果）
├── [音频线] PulseAudio 优先 → PipeWire fallback → AudioFrame → FrameQueue
├── [VAD线] 消费 FrameQueue → Silero ONNX VAD → SpeechEvent (Begin/Audio/End/Cancel) → SpeechEventQueue
└── [ASR线] AsrDispatcherLoop 消费 SpeechEventQueue → 创建 AsrSession（OpenAI/DeepSeek/Volcengine/Mistral/Sherpa 本地）→ ResultCoordinator → ResultQueue → 回调主线程
```

没有 daemon、没有 D-Bus、没有 CLI 二进制、没有 Qt GUI。

---

## 为什么可以砍掉 daemon？

### 传统方案（fcitx5-vinput）的选择

```
Fcitx5 Addon ← D-Bus IPC → vinput-daemon (独立进程)
                              ├── PipeWire 音频
                              └── ASR 推理
```

理由是："ASR 推理会卡 UI，放另一个进程里安全。"

### 实际问题

ASR 推理是 CPU/网络密集型操作，在**同一进程的另一个线程**里跑和在**另一个进程**里跑，对 UI 响应的影响是完全一样的——都不阻塞主线程。区别只有：

| 维度 | 独立进程 | 独立线程 |
|------|---------|---------|
| 隔离性 | 更强（崩溃不影响 Fcitx5） | 弱一些（线程崩溃拖整个进程） |
| 复杂度 | ❌ systemd 管理、D-Bus 定义、进程通信 | ✅ 零额外开销 |
| 模型加载 | 重复加载（addon 一份、daemon 一份） | ✅ 共享内存 |
| 延迟 | ❌ 加一次 D-Bus 序列化+反序列化 | ✅ 直接内存访问 |
| 用户操作 | ❌ `systemctl --user start vinput-daemon` | ✅ 装好即用 |
| 调试 | ❌ 跨进程追踪困难 | ✅ 单进程 GDB 一把梭 |

---

## 整体架构

```
┌─────────────────────────────────────────────────────────────┐
│                     Fcitx5 进程                              │
│                                                             │
│  ┌──────────────────────────────────────────────────────┐   │
│  │                voice-input-addon.so                   │   │
│  │                                                      │   │
│  │  ┌─────────────────────────────────────────────┐     │   │
│  │  │         主线程 (Fcitx5 事件循环)              │     │   │
│  │  │  ├── activate() → pipeline.Start()            │     │   │
│  │  │  ├── deactivate() → Pause() / Stop()         │     │   │
│  │  │  ├── PollResults() → commitString()           │     │   │
│  │  │  └── 状态同步 → subModeLabel 显示状态文字      │     │   │
│  │  └─────────────────────────────────────────────┘     │   │
│  │                         ↕ FrameQueue                  │   │
│  │  ┌─────────────────────────────────────────────┐     │   │
│  │  │        音频捕获线程 (Capture Thread)          │     │   │
│  │  │  ├── PulseAudio 优先，失败后 PipeWire fallback │     │   │
│  │  │  ├── 读取音频 → 封装 AudioFrame               │     │   │
│  │  │  └── 推入 FrameQueue                         │     │   │
│  │  └─────────────────────────────────────────────┘     │   │
│  │                         ↕ FrameQueue                  │   │
│  │  ┌─────────────────────────────────────────────┐     │   │
│  │  │         VAD Worker 线程                      │     │   │
│  │  │  ├── 消费 FrameQueue                         │     │   │
│  │  │  ├── Silero ONNX predict() 返回概率           │     │   │
│  │  │  ├── Idle/Speaking 状态机                    │     │   │
│  │  │  ├── pre-roll 缓冲 + 静音超时分段             │     │   │
│  │  │  └── SpeechEvent (Begin/Audio/End/Cancel)     │     │   │
│  │  └─────────────────────────────────────────────┘     │   │
│  │                         ↕ SpeechEventQueue          │   │
│  │  ┌─────────────────────────────────────────────┐     │   │
│  │  │       ASR Dispatcher 线程 + 会话 worker       │     │   │
│  │  │  ├── 消费 SpeechEventQueue → 创建 AsrSession │     │   │
│  │  │  ├── OpenAI (whisper/chat/realtime)          │     │   │
│  │  │  ├── DeepSeek ASR (multipart WAV)            │     │   │
│  │  │  ├── Volcengine Doubao / Mistral Realtime    │     │   │
│  │  │  ├── Sherpa-ONNX 本地流式 / X-ASR 离线         │     │   │
│  │  │  ├── SessionReaper 超时回收                  │     │   │
│  │  │  └── ResultCoordinator 保序 + LLM 后处理      │     │   │
│  │  └─────────────────────────────────────────────┘     │   │
│  │                         ↕ ResultQueue                │   │
│  │  ┌─────────────────────────────────────────────┐     │   │
│  │  │       EventDispatcher（主线程轮询）           │     │   │
│  │  │  ├── OnAsrResult() → schedule PollResults()  │     │   │
│  │  │  └── PollResults() → commitString()          │     │   │
│  │  └─────────────────────────────────────────────┘     │   │
│  └──────────────────────────────────────────────────────┘   │
│                                                             │
│  ┌──────────────────────────────────────────────────────┐   │
│  │           fcitx5-configtool 配置界面                  │   │
│  │  ├── Active Backend: [openai ▼]                       │   │
│  │  ├── OpenAI: BaseUrl / Key / Model / ApiMode          │   │
│  │  ├── DeepSeek: BaseUrl / Key / AutoCommit             │   │
│  │  ├── Volcengine: Endpoint / Auth / Key / Resource     │   │
│  │  ├── Mistral: BaseUrl / Key / Model / CommitInterval  │   │
│  │  ├── Sherpa-ONNX: Model Manager / Threads / Hotwords    │   │
│  │  ├── X-ASR 离线: Model Manager / Threads / Hotwords      │   │
│  │  ├── LLM 后处理: Model / Prompt / Stream (可选)         │   │
│  │  └── VAD: Threshold / PreRoll / Min/Max Speech        │   │
│  └──────────────────────────────────────────────────────┘   │
└─────────────────────────────────────────────────────────────┘
```

---

## 组件详述

engine / config / capture / VAD / pipeline / ASR 与线程安全队列的接口、参数与实现细节已移至 [组件详述](component-details.md)。

---

## Fcitx5 集成细节

### 录音状态指示

状态文字由 `subModeLabelImpl()` 返回，fcitx5 显示在候选词区上方。代码中实际出现的固定文案（`src/addon/engine.cpp`、`engine_backend.cpp`、`engine_results.cpp`）：

| 状态文字 | 出现时机 |
|---|---|
| `语音输入就绪` | 激活且 pipeline 运行中；某段提交完成后；VAD 结束说话段时；本地模型后台加载完成并启动 pipeline 时 |
| `正在录音中...` | VAD 进入 Speaking（同时写入 `inputPanel().setAuxDown()`） |
| `修正中...` | 该段已有原始文本、正在等 LLM 后处理（auxDown） |
| `本地模型加载中...` | 首次切换至本地后端且尚无可用旧引擎，正在后台线程校验并加载模型 |
| `模型加载失败，继续使用原模型` | 同一本地后端热重载失败但旧引擎仍可继续服务 |
| `语音识别失败` | 该段以 `isError` 终态返回（空结果 / 传输失败）；激活时 pipeline 未能启动；无旧引擎的本地模型加载失败 |

- 没有独立的识别进度状态：VAD 判定说话结束后状态即回到 `语音输入就绪`；ASR 推理期间不会显示专门的识别中状态，结果返回前状态停留在 `语音输入就绪`（启用 LLM 时最终结果到达后进入 `修正中...`）。
- 流式后端的增量 partial 会把已识别文本写进状态区；终态文本在 `AutoCommit=true`（或后端无该选项）时经 `commitString()` 直接上屏并回到 `语音输入就绪`；`AutoCommit=false` 时终态保留为 preedit、状态区显示识别文本，任意按键才由 `keyEvent()` 提交并恢复 `语音输入就绪`（见 [runtime-call-sequence.md](runtime-call-sequence.md)）。
- 状态更新统一经 `SetStatus()`：`eventDispatcher_.schedule()` 到主线程，校验 generation 后对 `activeIc_` 调用 `updateUserInterface(UserInterfaceComponent::StatusArea)`。

### 输入法激活与录音流生命周期

```cpp
void VoiceInputEngine::activate(const InputMethodEntry&, InputContextEvent& event) {
    InitializeIfNeeded();
    activeIc_ = event.inputContext()->watch();
    captureOwnerIc_ = event.inputContext()->watch();   // 录音流归属，失焦后仍保留
    pendingPreeditText_.clear();
    pendingPreeditUtteranceId_ = 0;
    uint64_t generation = activeGeneration_.fetch_add(1) + 1;
    sessionGeneration_.store(generation);
    pipeline_->SetGeneration(generation);
    pipeline_->Start();            // 已有保留流则复用，不重新打开设备
}

void VoiceInputEngine::deactivate(const InputMethodEntry&, InputContextEvent& event) {
    if (captureOwnerIc_.get() != event.inputContext()) return;
    DeactivateContext(event.type() == EventType::InputContextFocusOut);
}

void VoiceInputEngine::DeactivateContext(bool keepCapture) {
    activeGeneration_.fetch_add(1);
    sessionGeneration_.store(0);
    ClearUI();
    activeIc_.unwatch();
    if (keepCapture) {
        pipeline_->Pause();        // 失焦：停止识别，保留录音流
    } else {
        pipeline_->Stop();         // 显式切走：释放录音流
        captureOwnerIc_.unwatch();
    }
}
```

- **保流期间的归属**：`captureOwnerIc_` 与 `activeIc_` 是两个独立引用，失焦后仍保留。`deactivate()` 只处理 `captureOwnerIc_` 指向的上下文，其他上下文从 Voice Input 切走/销毁都不会关闭本流（回归用例 `engine_ui_lifecycle_test` 的 `focus-unrelated-switch` / `focus-other-voice-switch`）。
- **失焦（`InputContextFocusOut`）→ `Pause()`**：关闭取帧门闸后停止 VAD 与 ASR 分发线程，取消当前会话与引擎全部会话，清空队列并作废 generation；麦克风流保留给音频服务管理，但不再提交新的应用帧。
- **回焦 → `activate()` → `Start()`**：复用保留的录音流，清空旧应用缓存（结果队列 / 保序缓冲）并恢复识别。
- **显式切换到其他输入法 / 更改输入法组 / 关闭输入法 / 退出 fcitx5 → `Stop()`**：释放录音流。由事件监听兜底：`InputContextSwitchInputMethod`（`PostInputMethod`，切换前是 `voiceinput`、本上下文持有采集归属、切换后不再是 `voiceinput` 才触发）与 `InputMethodGroupAboutToChange`（`PostInputMethod`，初始化后无条件释放）。
- **本地模型尚未加载 → 后台准备**：`activate()` 的 `Start()` 在无引擎时直接返回，状态区显示「本地模型加载中...」；`AsrPrepareCoordinator` 在后台完成模型校验与加载后，若仍在语音输入上下文则自动 `Start()`。这段时间不打开录音、不产生主线程停顿。
- **原输入框销毁（`InputContextDestroyed`，`PreInputMethod`）**：清空待提交文本并 `DeactivateContext(true)` 保流。
- 析构时 `Abort()`（`Stop()`）释放；不再有 200ms 延迟停止定时器。

> **契约与风险**：录音流由音频服务管理，插件不枚举/筛选设备、不保存设备 ID；PulseAudio `dev=nullptr`、原生 PipeWire 无显式 target，尊重系统默认或该应用的设备偏好（见 [ADR-0004](adr/ADR-0004-system-managed-capture-routing.md)）。`Pause()` 禁止新的应用帧进入识别链路，并在停止 VAD/dispatcher 后取消当前会话；但已上传到服务端的 ASR/LLM 请求无法撤回。PulseAudio 已改用 `libpulse` 异步 `pa_threaded_mainloop` + `pa_stream`（issue #95），建连受 2s 超时约束，`Stop()` 在 mainloop 锁内注销回调并断流后通过 `pa_threaded_mainloop_stop()` 立即打断 `poll()` 有界退出（设备挂起/服务静默场景 < 200ms），不依赖阻塞读线程、不跨线程 free（PR #17）。2026-10-13 用户确认 XFCE 双麦与音频管理器切换通过，其他桌面/未确认的采集后端及完整生命周期现场验收仍待补充。

### 结果过滤机制

每轮 activate/deactivate 递增 `activeGeneration_`，pipeline 中每个 AsrResult 携带当前的 `generation_` 值。主线程 `PollResults()` 只提交匹配当前 generation 的结果，避免异步结果错乱。

---

## 线程安全模型

```
主线程 (Fcitx5 事件循环)
    │  队列写入: activeGeneration_, sessionGeneration_
    │  队列读取: ResultQueue (TryPop)
    │  事件驱动: EventDispatcher::schedule()
    ▼
┌──────────────────────────────────────────┐
│           ThreadSafeQueue<T>              │
│  - std::mutex + condition_variable        │
│  - 多生产者多消费者安全                    │
└──────────────────────────────────────────┘
    ▲                ▲               ▲
    │                │               │
  FrameQueue     SpeechEventQueue  ResultQueue
     │                │               │
 捕获线程          VAD Worker       ASR Worker
```

### 关键线程安全策略

1. **Generation 同步** — `std::atomic<uint64_t>` 隔离过期结果
2. **音频传递** — `ThreadSafeQueue<AudioFrame>`（mutex+cv 通用队列）
3. **语音事件** — `ThreadSafeQueue<SpeechEvent>`（VAD → ASR 事件流）
4. **PipeWire 回调** — Lock-free `AudioRingBuffer`（SPSC，仅 <100μs 写入）
5. **结果回传** — `EventDispatcher::schedule()` 调度到主线程轮询
6. **配置热更新** — 本地模型在后台准备，按配置代次丢弃过期结果；无关子配置不触发重载

---

## 错误处理策略

| 场景 | 行为 |
|------|------|
| PulseAudio 启动失败 | 日志警告，自动 fallback 到 PipeWire |
| PipeWire 启动失败 | 日志错误，capture_ 置空，pipeline 不启动 |
| 录音库缺失/soname 变更（dlopen 失败） | 对应后端优雅降级，addon 本体不受影响 |
| 默认输入源静音 / 错误处理链 / 无信号 | 不擅自改抓其他麦克风；由用户在音频管理器修正默认输入或本应用偏好 |
| 默认输入源为回放 monitor | 可能把播放内容当作语音；提醒用户确认输入源与电平（见排查文档） |
| VAD 模型加载失败 | `Pipeline::Start` 回滚（`Stop()` 并释放 capture），日志错误 |
| 失焦（FocusOut） | 保留录音流，仅 `Pause()`：停止 VAD/ASR 分发、取消当前会话与引擎全部会话、清空队列、作废 generation；不再提交新的应用帧 |
| 失焦后回焦 | 复用保留录音流恢复识别，清空旧应用缓存与在途结果 |
| 显式切换其他输入法 / 更改输入法组 / 退出 | `Stop()` 释放录音流 |
| 在途 ASR/LLM 请求 | 取消只作用于尚未完成的本地请求；已上传服务端的请求无法撤回，200ms 不是可靠隐私上界 |
| PulseAudio 设备挂起/服务无响应（#95） | 使用 `libpulse` 异步 `pa_threaded_mainloop` + `pa_stream`：建连受 2s 超时约束，超时清理并返回 `false` 回退 PipeWire；运行中 `Stop()` 在 mainloop 锁内注销回调、断流/断连后 `pa_threaded_mainloop_stop()` 立即打断 `poll()` 有界退出（< 200ms），不阻塞主线程且不跨线程 free（PR #17）；服务端断开时 `IsRunning()` 立即变 `false`，下次激活自动重建 |
| ASR HTTP 请求失败 | 错误回调 + 一次空 final；该段按 `isError` 终态交付：清空候选栏并提示「语音识别失败」，继续监听下一段 |
| ASR API Key 未配置 | 五个云端引擎 `Init` 均无条件返回 true，不会出现 `ASR init failed` / 保留旧引擎。`mistral`、`volcengine` 与 `openai` 的 `apiMode=realtime` 在**会话构造期**发现缺凭据：置 `finished` + 错误日志 + 一次空 final（此时工厂尚未安装结果回调，空 final 通常丢失）；分发线程见 `already finished` 即 `SkipUtterance()` 跳过该段，故通常只有 `ASR error: ...` 日志、无「语音识别失败」提示（CRASH-ASR-002 已知缺陷）。`openai` 的 whisper/chat 与 `deepseek` 不检查 Key，照常发请求（不带 `Authorization`），由服务端拒绝后按 HTTP 失败处理，该段提示「语音识别失败」 |
| 本地模型缺失、类型不符或文件校验失败 | 加载失败并显示状态；同一后端重载可保留旧引擎，云端切本地失败不回退云端 |
| 本地热词文件不可读或为空 | 三种编码统一前置校验，告警并忽略热词，后端按 `greedy_search` 继续工作（不把不可读路径交给 sherpa） |
| 未编译 sherpa-onnx | 两个本地后端进入 stub：仍出现在后端枚举中，选中后 `Init` 返回 false（无法识别），addon 正常加载 |
| Volcengine 认证失败 / WS 断开 | `Init` 恒 true；缺凭据在会话构造期置 `finished`（同上，整段被跳过）；WS 建连/传输失败在 worker 内 `reportError` + 一次空 final，该段以 `isError` 清空候选栏并提示「语音识别失败」，继续监听下一段 |
| Volcengine 服务端错误 | 日志打印响应中的 `message` 和 `X-Tt-Logid` |
| WS 事件消息跨 TCP 分片 | `WsFrameReceiver` 跨 `CURLE_AGAIN` 保留已收前缀，消息边界到齐后才解析（不丢 delta/completed） |
| WS 单条消息超过 16MB | 整条丢弃（`Skipped`），在消息边界恢复解析；不当作传输错误，不触发重连 |
| Realtime/豆包/Mistral 已知事件字段类型错误或 worker 异常 | 固定协议/线程错误通知 + 一次空 final；释放资源并完成 worker，不让 C++ 异常越过线程入口；正常 Realtime `error` 不改变 commit 追踪；Mistral 由独立 `mistral_protocol` 校验，协议非法为空 final、不提交之前 partial、不重试（ADR-0006） |
| OpenAI realtime / Mistral WS 断线 | 自动重连（保持同一 sessionId），周期 commit/flush 兜底；`End()` 后不再重连，改以已累积文本兜底 final |
| 上游不读 socket（发送持续 `CURLE_AGAIN`） | `SendWsMessage` 按单次预算（默认 10s）失败；`End` 路径受 `WsEndBudget`（默认 8s）约束，预算内交出兜底 final，不会拖到 `JoinWithTimeout(15s)` 超时 |
| 发送超时 / 上游卡死 | 日志打印待发字节数与预算；调用方走重连（仅非 End 路径）或兜底终态 |
| 会话 worker 未按时退出 | SessionReaper `JoinWithTimeout` 超时后丢弃，不阻塞清理 |
| 结果乱序/迟到（并发会话） | OrderedResultBuffer 按 utteranceId 保序，旧 generation 结果丢弃 |
| 服务端 `error` 事件（如空 buffer 的 `commit_empty`） | 日志 `server error session=N: <message>` + 错误回调上报；不产生转写 item，不影响最终 item 判定 |
| End 后服务端无响应 | 空闲超时 5s（距最后一个服务端事件）触发，以已累积文本兜底 final |
| 某段 ASR 永久无终态（会话卡死） | 保序闸门停滞放行：超过 40s 时该段以超时错误上屏（`语音识别失败` 提示），后续段结果照常交付，不再被永久扣住 |
| OpenAI API 返回空结果（HTTP 成功但 `text` 为空） | 以 `isError` 终态交付：清空候选栏并提示「语音识别失败」，不产生转写文本 |

---

## 构建与打包

### 依赖

```
fcitx5-voice-input
├── fcitx5                      # 输入法框架
├── pipewire-0.3                # PipeWire 音频捕获 (fallback，运行时 dlopen)
├── libpulse                    # PulseAudio 音频捕获 (优先，异步 mainloop，运行时 dlopen)
├── jsoncpp                     # JSON 解析
├── libcurl                     # HTTP/WebSocket 客户端（ASR 必需，>= 7.86.0）
├── zlib                        # Gzip 压缩（火山引擎后端必需）
├── onnxruntime                 # Silero VAD ONNX Runtime（v1.28.0 / 系统包双策略）
├── OpenSSL (Crypto)            # 本地模型逐文件 SHA-256 校验
├── libarchive                  # 模型安装器解包（仅安装器）
└── sherpa-onnx                 # 可选：本地 ASR（git submodule，内嵌编译或系统库）
```

> 本地模型管理界面另需 Qt 5/6 Widgets+DBus 与 Fcitx5 Qt WidgetsAddons；它是独立配置插件，addon 本体不依赖 Qt。

> 录音库（libpulse/libpipewire）**不链接**（无 DT_NEEDED）：各 capture 后端在 Start 时 dlopen + dlsym 函数指针表延迟加载，库缺失/soname 变更/符号不完整时优雅降级，addon 本体不受影响（详见 PR #20：Arch 构建 `-z,now` 兼容）。

### 构建选项

| 选项 | 默认值 | 说明 |
|------|--------|------|
| `BUILD_TESTS` | OFF | 构建单元/集成测试（`tests/` 与 `src/model_gui/tests/`，`ctest` 运行；CI `tests` 与 `verify` job 开启） |
| `ONNXRUNTIME_ROOT` | "" | ONNX Runtime 自定义路径（onnxruntime 双策略：pkg-config 系统包或 NuGet `Microsoft.ML.OnnxRuntime` 1.28.0，CI 缓存加速） |
| `ENABLE_SHERPA_ONNX` | ON | 本地 ASR。优先内嵌编译 `third_party/sherpa-onnx`，其次系统库；都不可用或设为 `OFF` 时编译为 stub（两个本地后端仍出现在后端枚举与子配置页中，选中后 `Init` 返回 false、无法识别，addon 正常加载） |
| `ENABLE_MODEL_MANAGER_GUI` | ON | 构建 fcitx5-configtool 的本地模型管理插件；关闭后隐藏「管理本地模型」入口 |
| `SHERPA_ONNX_ROOT` | "" | 系统 sherpa-onnx 自定义路径（子模块缺失时使用） |

### 构建产物

```
build/
├── voice-input-addon.so        # addon 本体（无 lib 前缀）
├── voice-input-model-installer # 一次性模型安装器（仅 sherpa 可用时构建）
├── lib/libsherpa-onnx-c-api.so # 仅本地 ASR：submodule 编译时生成，安装到 addon 目录
└── src/model_gui/qt5|qt6/libvoice-input-model-gui.so # Qt5/Qt6 模型管理插件
```

### 打包

- **Arch Linux**: [AUR 包](https://aur.archlinux.org/packages/fcitx5-voice-input)在仓库外部单独维护，不在 CI/Release 中构建
- **DEB**: CPack 自动生成；`onnx: system` 发行版（Ubuntu 26.04 / Debian 13）开启 `dpkg-shlibdeps` 自动计算依赖（含 `libonnxruntime`），`onnx: download` 发行版（Ubuntu 24.04 / Debian 12）采用手写基础依赖列表（不含 onnxruntime，用户需自备运行时）
- **RPM**: CPack / rpmbuild 自动依赖
- **CI**: 6 发行版容器矩阵（ubuntu-24.04 / ubuntu-26.04 / debian-12 / debian-13 / fedora-44 / opensuse-tumbleweed），各发行版原生容器内构建原生包 + 链接校验（nm/readelf/dlopen smoke）

---

## 项目目录结构

```
fcitx5-voice-input/
├── docs/                           # 项目文档（VitePress 文档站，见 docs/README.md）
├── README.md / README.zh-CN.md     # 用户使用文档（中英文）
├── AGENTS.md                       # 开发助手约定
├── CHANGELOG.md
├── LICENSE
├── CMakeLists.txt                  # 顶配 CMake
├── .gitmodules
│
├── src/
│   ├── addon/                      # Fcitx5 addon
│   │   ├── engine.cpp/.h           # VoiceInputEngine Fcitx5 入口
│   │   ├── engine_backend.cpp/.h   # 后端快照、工厂与热切换
│   │   ├── engine_asr_prepare.cpp/.h # 本地模型异步准备（后台线程 + 主线程轮询）
│   │   ├── backend_registry.h      # ASR 后端元数据单一注册表（枚举顺序即配置索引）
│   │   ├── types.h                 # AudioFrame / SpeechEvent / AsrResult 类型定义
│   │   ├── voiceinput.conf.in      # Fcitx5 addon 配置模板（@PROJECT_VERSION@ 替换）
│   │   ├── config/
│   │   │   └── voiceinput-config.h         # FCITX_CONFIGURATION 宏定义（全局 + 6 个后端子配置；枚举由 backend_registry.h 驱动）
│   │   ├── capture/
│   │   │   ├── audio_capture.h             # 捕获后端抽象接口
│   │   │   ├── pulse_audio_capture.cpp/.h  # PulseAudio 优先（dlopen）
│   │   │   └── pipewire_capture.cpp/.h     # PipeWire fallback（dlopen）
│   │   ├── vad/
│   │   │   ├── silero_vad.cpp/.h           # Silero ONNX 封装
│   │   │   └── vad.cpp/.h                  # VADWorker 状态机（Idle/Speaking）
│   │   ├── pipeline/
│   │   │   ├── pipeline.cpp/.h             # 管道编排（2 队列 + 分发/回收线程）
│   │   │   ├── result_coordinator.cpp/.h   # 结果汇聚：保序 + LLM 后处理 + generation 过滤
│   │   │   └── ordered_result_buffer.h     # 并发会话结果保序缓冲
│   │   ├── asr/
│   │   │   ├── asr_engine.h / asr_engine.cpp   # 引擎工厂抽象
│   │   │   ├── asr_session.h                    # 会话抽象（FeedAudio/End/Cancel）
│   │   │   ├── batch_asr_session.h              # 整段上传型会话基类（OpenAI/DeepSeek）
│   │   │   ├── streaming_asr_session.h          # WS 流式会话骨架（队列/End 预算/异常边界）
│   │   │   ├── session_reaper.cpp/.h            # 会话回收线程
│   │   │   ├── openai_asr.cpp/.h                # OpenAI 兼容引擎（whisper/chat/realtime）
│   │   │   ├── deepseek_asr.cpp/.h              # DeepSeek 同步 ASR 引擎（整段 WAV 上传）
│   │   │   ├── realtime_asr.cpp/.h              # OpenAI Realtime WS 会话
│   │   │   ├── volcengine_asr.cpp/.h            # 火山引擎豆包引擎
│   │   │   ├── mistral_asr.cpp/.h               # Mistral Realtime 引擎
│   │   │   ├── sherpa_onnx_asr.cpp/.h           # Sherpa-ONNX 本地流式引擎（OnlineRecognizer）
│   │   │   ├── sherpa_offline_asr.cpp/.h        # Sherpa-ONNX X-ASR 本地离线引擎（OfflineRecognizer）
│   │   │   ├── utils/base64.cpp/.h              # Base64 编解码
│   │   │   ├── utils/wav_encoder.cpp/.h         # 浮点 PCM → 16-bit WAV（OpenAI/DeepSeek 共用）
│   │   │   ├── utils/curl_callbacks.h           # libcurl 写入/取消回调（同步上传共用）
│   │   │   ├── utils/sherpa_paths.cpp/.h        # 热词路径与编码（cjkchar/bpe）处理
│   │   │   ├── utils/sherpa_model_resolver.cpp/.h # 受控模型解析（清单 id/version → 路径）
│   │   │   ├── utils/sherpa_model_verify.cpp/.h   # 逐文件 SHA-256/尺寸校验
│   │   │   ├── utils/multipart_form.h           # multipart/form-data 请求体构造
│   │   │   ├── utils/text_utils.h               # ASCII 空白 trim（协议响应共用）
│   │   │   ├── utils/ws_connect.h               # connect-only WS 公共配置与 CLOSE 帧
│   │   │   ├── utils/ws_frame_receiver.h        # WS 消息重组（跨 TCP 分片保留前缀）
│   │   │   ├── utils/ws_frame_sender.h          # WS 发送（单次预算内失败）
│   │   │   └── utils/ws_deadline.h              # 发送/建连截止时间与中止条件
│   │   ├── llm/
│   │   │   ├── llm_client.cpp/.h               # LLM 后处理客户端（流式/非流式）
│   │   │   └── llm_request_cancellation.h      # generation 取消
│   │   └── utils/
│   │       ├── audio_buffer.h                  # Lock-free SPSC ring buffer
│   │       ├── pcm_convert.h                   # float↔int16 PCM 统一缩放
│   │       ├── timing.h                        # steady_clock 毫秒差（timing 日志）
│   │       └── thread_safe_queue.h             # mutex+cv 通用队列（有界；WaitPop + Stop/Resume）
│   ├── model_manager/              # 受控模型安装核心（清单/校验/解包/试加载/原子发布）
│   │   └── model_verify.h          # 受控模型单文件校验原语（addon/安装器共用）
│   └── model_gui/                  # fcitx5-configtool 的 Qt 模型管理插件（含 tests/）
│       └── qprocess_runner.cpp/.h  # 子进程运行器公共基类（安装器 / --check-model）
│
├── tests/                          # 单元/集成/协议测试（BUILD_TESTS=ON）
│   └── support/                    # 共享夹具：假 WS/Pulse/PipeWire 服务端 + 公共原语
│       ├── socket_util.h           # 阻塞 socket 原语（有界、可中断、无 SIGPIPE）
│       ├── test_wait.h             # 有界轮询等待
│       └── test_fs.h               # 临时目录/文本读写/环境变量
│
├── third_party/
│   ├── silero-vad/              # git submodule，VAD ONNX 模型
│   └── sherpa-onnx/             # git submodule，本地 ASR（可选，ENABLE_SHERPA_ONNX）
│
├── po/
│   └── zh_CN.po                 # 中文翻译
│
├── cmake/                       # 自定义 FindXXX.cmake
├── data/                        # 图标 + 输入法注册文件
├── scripts/                     # 构建/安装/热词导出辅助脚本
├── .github/workflows/
│   ├── build-matrix.yml         # workflow_call：6 发行版矩阵 + verify（链接校验），ci/release 复用
│   ├── ci.yml                   # PR/push：调用 build-matrix.yml + tests + build-no-pipewire
│   ├── release.yml              # tag v*：调用 build-matrix.yml + draft release（DEB/RPM 产物）
│   └── docs-deploy.yml          # GitHub Pages 文档站部署
```

> 本文档位于 `docs/architecture/index.md`。

---

## Route Map

交付进展与规划方向已独立成页：**[路线图](/roadmap)**。

---

## FAQ

### Q: Fcitx5 线程崩溃不就输入法没了？
A: ASR 会话 worker 独立运行，且 v4 起有完整的资源兜底：会话回收 `JoinWithTimeout`（默认 15s，由 `SessionReaper` 执行；会话析构内的短 join 为 2s~5s）、`SessionReaper` 独立回收线程、引擎容量上限 `kMaxActiveSessions=3`（超限取消最旧会话）。会话崩溃不会阻塞 dispatcher，pipeline 可继续处理后续语音段。

### Q: 主线程不是还卡？
A: 主线程只负责事件分发和上屏。音频捕获（实时音频）在独立线程，HTTP/WS ASR 请求（网络 IO 密集型）在会话 worker 线程。唯一的"卡"是主线程的 `PollResults()` 轮询，但只做队列读取和 `commitString()`，微秒级操作。

### Q: 默认用什么 ASR？本地 ASR 现在可用吗？

A: 默认仍是 OpenAI 兼容 API（中文准确率与免维护是主要原因）。仓库已接入两个本地后端：`sherpa_onnx`（流式，边说边出增量）与 `sherpa_offline`（X-ASR 非流式，整句解码）。模型不随包分发，在对应后端设置的「管理本地模型」中下载或导入官方压缩包。本地 ASR 不上传语音；另行启用的云端 LLM 后处理仍可能发送识别文本。

### Q: 没有高级 JSON 配置层了？
A: 是的。`FCITX_CONFIGURATION` 宏已能满足当前所有配置需求（ASR 后端 + OpenAI/DeepSeek/Mistral/Volcengine/Sherpa 本地子配置 + VAD 参数 + LLM 后处理）。将来场景系统需要复杂结构时可能重新引入 JSON 配置。

### Q: 会话结果会乱序吗？
A: 不会。v4 的 `ResultCoordinator + OrderedResultBuffer` 以 utteranceId 为序键重排并发会话的最终结果，并按 generation 过滤过期激活；连续语音段的最终结果永远按说话顺序上屏。若某段会话永久无终态，闸门会在其停滞超过 40s 后以超时错误放行该段并推进，后续段仍按序上屏（不会出现「后面全部消失」）。

---

*—— 架构设计 v4，反映实际代码（与 `src/addon/` 同步）。*

## 相关文档

- [组件详述](component-details.md)（engine / config / capture / VAD / pipeline / ASR / 队列的接口与实现细节）
- [运行时调用序列](runtime-call-sequence.md)（线程、队列与各阶段时序）
- [v4 会话模型设计](v4-asr-session-model.md)（AsrSession 抽象与线程模型的详细设计）
- [ADR-0001：GPT-Realtime 流式实时转录](adr/ADR-0001-gpt-realtime-asr.md)
- [架构评审（2026-07-05）](reviews/2026-07-05-architecture-review.md)
