# AGENTS.md — fcitx5-voice-input

## 项目本质

Fcitx5 addon（共享库，多线程：主线程/Capture/VAD Worker/ASR Worker，无后台常驻 daemon），配套一次性受控模型安装进程（`voice-input-model-installer`）与面向 `fcitx5-configtool` 的可选 Qt5/Qt6 模型管理配置页插件（`libvoice-input-model-gui.so`，不进入 fcitx5 守护进程）。

**LICENSE**: LGPL v3。  
**默认 ASR 后端**: OpenAI 兼容 API（whisper-1），已接入 6 个后端（`openai` / `deepseek` / `volcengine` / `mistral` / `sherpa_onnx` / `sherpa_offline`）。

## 构建命令

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DBUILD_TESTS=OFF
cmake --build build -j"$(nproc)"
```

常用选项：
- `BUILD_TESTS`（默认 `OFF`）：构建单元测试与集成测试（`tests/` 与 `src/model_gui/tests/`，用 `ctest --test-dir build --output-on-failure` 运行）。
- `ENABLE_SHERPA_ONNX`（默认 `ON`）：启用 sherpa-onnx 本地 ASR（优先内嵌编译 `third_party/sherpa-onnx` 子模块，其次系统库；`OFF` 或库不可用时编为 stub）。
- `ENABLE_MODEL_MANAGER_GUI`（默认 `ON`）：在启用 Sherpa 时构建 Qt5/Qt6 模型管理配置页插件；无 Qt 依赖时可传 `OFF`。
- `ONNXRUNTIME_ROOT` / `SHERPA_ONNX_ROOT`：自定义依赖安装目录。

## 依赖

必需：`fcitx5` 开发包（Debian/Ubuntu `libfcitx5core-dev`，Fedora/openSUSE `fcitx5-devel`，Arch `fcitx5`；pkg-config 名 `fcitx5` 或 `Fcitx5Core`）、`jsoncpp`、`libcurl`（>= 7.86.0）、`zlib`、`OpenSSL`（Crypto，SHA-256 校验）、`onnxruntime`（Silero VAD）、`gettext`（`msgfmt` 编译 `po/`，配置期必需）、`libpulse`（PulseAudio 异步采集基线）。
可选：
- `pipewire-0.3`（libpipewire-0.3）：仅提供 PulseAudio 不可用时的直连回退；未安装其开发包时不编入该后端，构建不受影响。**运行时**两个录音库均为 dlopen 延迟加载（无链接期依赖），库升级/soname 变更不影响已安装 addon。
- `libarchive`：`ENABLE_SHERPA_ONNX=ON` 时必需（`voice-input-model-installer` 安全解包）。
- `Qt5` / `Qt6`（Core/Gui/Widgets/DBus）+ `Fcitx5Qt5/6WidgetsAddons`：`ENABLE_MODEL_MANAGER_GUI=ON` 时必需。

克隆后需执行：`git submodule update --init --recursive`。

## 代码结构

```
src/
├── addon/
│   ├── engine.cpp/.h              # Fcitx5 InputMethodEngineV2 入口与生命周期
│   ├── engine_results.cpp         # 识别结果上屏/状态栏/preedit（engine.cpp 拆分）
│   ├── engine_backend.cpp/.h      # 多后端构造、热切换与本地模型运行状态镜像
│   ├── engine_asr_prepare.cpp/.h  # 本地大模型后台异步装载（generation 过滤/离线程析构）
│   ├── backend_registry.h         # ASR 后端元数据单一注册表（名称/子配置/INI/枚举/本地标志）
│   ├── types.h                    # AudioFrame/SpeechEvent/AsrResult 类型定义
│   ├── voiceinput.conf.in         # addon 配置模板（@PROJECT_VERSION@ 替换）
│   ├── config/
│   │   └── voiceinput-config.h    # FCITX_CONFIGURATION 宏配置（7 块：全局 + 6 个后端子配置）
│   ├── capture/
│   │   ├── audio_capture.h        # 音频捕获抽象接口
│   │   ├── audio_frame_assembler.h  # 任意长度 float PCM → 固定 512 samples 帧
│   │   ├── audio_buffer_segments.h  # PipeWire SPA chunk 环形偏移/stride 遍历
│   │   ├── pulse_audio_capture.cpp/.h  # PulseAudio 音频捕获（优先，直推 FrameQueue）
│   │   └── pipewire_capture.cpp/.h     # PipeWire 音频捕获（fallback, ringbuffer+drain thread）
│   ├── vad/
│   │   ├── silero_vad.cpp/.h      # Silero ONNX 封装（int16 输入, predict() 返回概率）
│   │   └── vad.cpp/.h             # VADWorker（Idle/Speaking 状态机, pre-roll, 队列消费/生产）
│   ├── pipeline/
│   │   ├── pipeline.cpp/.h        # 管道编排（FrameQueue/SpeechEventQueue + 分发/回收线程）
│   │   ├── result_coordinator.cpp/.h  # 结果汇聚：保序 + LLM 后处理 + generation 过滤
│   │   └── ordered_result_buffer.h    # 并发会话结果按 utteranceId 保序
│   ├── asr/
│   │   ├── asr_engine.h / asr_engine.cpp  # 引擎工厂抽象（StartSession 返回 AsrSessionStart）
│   │   ├── asr_session.h               # 会话抽象（FeedAudio/End/Cancel/StartWorker/JoinWithTimeout）
│   │   ├── batch_asr_session.h         # 整段上传型会话基类（OpenAI/DeepSeek 共用）
│   │   ├── streaming_asr_session.h     # WS 流式会话骨架（音频队列/End 预算/异常边界）
│   │   ├── session_reaper.cpp/.h       # 会话回收线程（JoinWithTimeout 防僵尸线程）
│   │   ├── openai_asr.cpp/.h           # OpenAI 兼容引擎（whisper/chat/realtime，默认后端）
│   │   ├── deepseek_asr.cpp/.h         # DeepSeek 同步 ASR 引擎（整段 WAV 上传）
│   │   ├── realtime_asr.cpp/.h         # OpenAI Realtime WS 会话（16k→24k 上采样、周期 commit）
│   │   ├── volcengine_asr.cpp/.h       # 火山引擎豆包引擎（WS 流式）
│   │   ├── mistral_asr.cpp/.h          # Mistral Realtime 引擎（WS 流式）
│   │   ├── sherpa_onnx_asr.cpp/.h      # Sherpa-ONNX 本地流式引擎（OnlineRecognizer）
│   │   ├── sherpa_offline_asr.cpp/.h   # Sherpa-ONNX X-ASR 本地非流式引擎（OfflineRecognizer）
│   │   ├── protocol/                   # 纯协议编解码（无状态/无 I/O）
│   │   │   ├── deepseek_protocol.h     # DeepSeek ASR multipart 请求体构造
│   │   │   ├── realtime_protocol.h     # OpenAI Realtime 事件构建/解析
│   │   │   ├── mistral_protocol.h      # Mistral Realtime 事件构建/解析与类型校验
│   │   │   └── volcengine_protocol.h   # 火山引擎 SAUC 帧编解码
│   │   └── utils/                      # ASR 内部工具
│   │       ├── base64.cpp/.h           # Base64 编解码
│   │       ├── wav_encoder.cpp/.h      # 浮点 PCM → 16-bit WAV（OpenAI/DeepSeek 共用）
│   │       ├── curl_callbacks.h        # libcurl 写入/取消回调（同步上传共用）
│   │       ├── chat_asr_request.cpp/.h # OpenAI 兼容 chat 转录请求体构造
│   │       ├── curl_resources.h        # CURL 句柄/头部 RAII
│   │       ├── realtime_commit_tracker.h  # Realtime commit 在途 item 追踪与终态判定
│   │       ├── sherpa_paths.cpp/.h     # 本地热词探测、编码判定与 bpe-vocab 派生
│   │       ├── sherpa_model_resolver.cpp/.h  # 受控本地模型目录解析
│   │       ├── sherpa_model_verify.cpp/.h    # 本地模型目录防符号链接 + 逐文件 SHA-256 校验
│   │       ├── ws_connect.h            # connect-only WS 公共配置与 CLOSE 帧
│   │       ├── multipart_form.h        # multipart/form-data 请求体构造（无状态）
│   │       ├── text_utils.h            # ASCII 空白 trim（协议响应共用）
│   │       ├── ws_frame_receiver.h     # WS 消息重组（跨 TCP 分片保留已收前缀）
│   │       ├── ws_frame_sender.h       # WS 发送（单次预算内失败）
│   │       ├── ws_deadline.h           # 发送/建连截止时间与中止条件
│   │       └── asr_worker_boundary.h   # worker 异常边界（日志不含异常正文）
│   ├── llm/
│   │   ├── llm_client.cpp/.h      # LLM 后处理（流式/非流式，generation 取消）
│   │   └── llm_request_cancellation.h
│   └── utils/
│       ├── audio_buffer.h         # Lock-free SPSC ring buffer（仅 PipeWire 内部使用）
│       ├── pcm_convert.h          # float↔int16 PCM 统一缩放（超范围截断）
│       ├── timing.h               # steady_clock 毫秒差工具（timing 日志）
│       └── thread_safe_queue.h    # mutex + condition_variable 队列（有界；WaitPop + Stop/Resume）
├── model_manager/                 # voice-input-model-installer（受控清单/下载/解包/试加载/原子发布）
│   └── model_verify.h             # 受控模型单文件校验原语（addon/安装器共用）
└── model_gui/                     # fcitx5-configtool Qt5/Qt6 模型管理配置页插件（含 tests/）
    └── qprocess_runner.cpp/.h     # 子进程运行器公共基类（安装器 / --check-model）
tests/                           # 单元/集成/协议测试（BUILD_TESTS=ON）
└── support/                     # 共享夹具：假 WS/Pulse/PipeWire 服务端与公共原语
    ├── socket_util.h            # 阻塞 socket 原语（有界、可中断、无 SIGPIPE）
    ├── test_wait.h              # 有界轮询等待
    └── test_fs.h                # 临时目录/文本读写/环境变量
po/
└── zh_CN.po                       # 中文翻译文件
```

## 关键约定

- **构建产物**: `voice-input-addon.so`（无 `lib` 前缀，`PREFIX ""`）；启用 Sherpa 时附带 `libsherpa-onnx-c-api.so`、`voice-input-model-installer` 与 `qt5|qt6/libvoice-input-model-gui.so`
- **Addon 注册**: `FCITX_ADDON_FACTORY(VoiceInputAddonFactory)` — 必须在 `namespace fcitx` 外部
- **禁止安装**: 除非用户明确要求 `cmake --install`，否则只构建不安装。勿动 `/usr`、`~/.local` 等路径。
- **PipeWire 回调**: `on_process` 内 ≤100μs，只写 ring buffer，禁止阻塞/VAD/分配
- **音频捕获后端**: PulseAudio 是必需基线（兼容 PulseAudio 和 pipewire-pulse），PipeWire 为可选回退（由 pkg-config 探测自动定义编译宏 `HAVE_PIPEWIRE`，不提供 CMake 开关）；PulseAudio 不可用时回退到 PipeWire 直连
- **录音库运行期加载（dlopen + dlsym 函数指针表）**: libpulse/libpipewire **不链接**（无 DT_NEEDED、无未定义符号），各 capture 的 `LoadLib()` 在 Start 时 dlopen（RTLD_NOW|RTLD_GLOBAL，候选 soname 列表）并逐个 dlsym 填充函数指针表，所有 `pa_*`/`pw_*` 调用经函数指针间接调用。库缺失/soname 变更/符号不完整时后端优雅降级，addon 本体不受影响。兼容 Arch 构建的 `-z,now`（DF_1_NOW 强制立即绑定也无不解析符号，见 PR #20）
- **本地 ASR 与受控模型**: 默认开启（`ENABLE_SHERPA_ONNX=ON`，`-DENABLE_SHERPA_ONNX=OFF` 编为 stub）。模型仅接受编译期清单固定版本并逐文件校验 SHA-256；加载在后台线程异步完成，不阻塞主线程；热词文件前置校验可读性，X-ASR 由已校验 `tokens.txt` 派生 `bpe-vocab.txt`
- **PipeWire**: on_process→ringbuffer(float32)→DrainLoop thread→int16 AudioFrame→FrameQueue
- **Ring buffer**: `Clear()` 被故意省略（与 PipeWire 回调 data race），清空用 `Read()` drain 模式
- **音频格式统一**: 16kHz mono, int16, 512 samples/window (32ms)
- **VAD**: 仅 Silero ONNX, predict() 返回 0~1 概率, Idle/Speaking 状态机
- **Pipeline 管道**: FrameQueue → VADWorker → SpeechEventQueue → AsrDispatcherLoop → AsrSession worker → ResultCoordinator(保序/LLM) → ResultQueue → eventDispatcher → 主线程
- **分发/回收等待**: `AsrDispatcherLoop` 用 `ThreadSafeQueue::WaitPop`（上限 500ms，事件到达即醒）替代忙等，`Pause()` 先 `Stop()` 唤醒等待者；会话 join 等 `WorkerCompletion` 条件变量，不做固定间隔轮询
- **ASR 后端注册表**: `src/addon/backend_registry.h` 的 `kAsrBackends` 是后端名、子配置路径、INI 文件名、引擎类型、本地标志、状态槽与 AutoCommit 能力的唯一来源；数组顺序即配置枚举 `Enum/0..N`
- **测试源码复用**: 共享测试源码用 OBJECT library 只编译一次；网络/文件/等待夹具在 `tests/support/`，model_gui 的安装器与检查器 runner 共用 `QProcessRunner` 基类
- **WS 收发有界**: 收包用 `WsFrameReceiver`（跨分片保留前缀）；发送用 `SendWsMessage` + `WsDeadline`（单次预算）；`End()` 武装 `WsEndBudget`（总预算）保证收尾路径在 `SessionReaper` 的 15s join 内收敛，且 End 后不重连
- **Config 热加载**: `setConfig()` → `voiceinput.conf` 保存 + `pipeline_->SetConfig()` + 按需 `ReloadAsrBackend()`
- **交互方式**: 切换到 Voice Input 即启动 pipeline；VAD 检测到人声分段，静音后提交 ASR；主线程 eventDispatcher 接收结果 commit

## 与 ARCHITECTURE.md 的关系

项目文档位于 `docs/` 文档站（VitePress）：`docs/architecture/index.md`（ARCHITECTURE，当前实现，与代码同步）。
`docs/architecture/v4-asr-session-model.md`（AsrSession 详细设计，已实现）、
`docs/architecture/adr/`（ADR 历史决策）与 `docs/architecture/reviews/`（评审记录）。

ARCHITECTURE.md 已同步至 v4 会话模型。本地 ASR（`sherpa_onnx` 本地流式 / `sherpa_offline` 本地非流式）与受控模型管理、本地热词、LLM 后处理、多发行版打包与单元测试（`tests/` + `src/model_gui/tests/`）均已实现；[路线图](docs/roadmap.md)中待实现项为 Command 引擎、场景系统与云端热词增强。

## CI

GitHub Actions（详见 `.github/workflows/` 与 `.github/actions/build/distro/*.sh`）：

- `build-matrix.yml`：可复用工作流（`workflow_call`），定义 **6 发行版容器矩阵**（ubuntu-24.04 / ubuntu-26.04 /
  debian-12 / debian-13 / fedora-44 / opensuse-tumbleweed），每发行版在原生容器内构建原生包（DEB/RPM）；并含 `verify`（链接校验 `nm`/`readelf`/`dlopen` smoke + Ubuntu 24.04 `ctest`）。
- `ci.yml`：PR/push 触发。通过 `uses` 调用 `build-matrix.yml`，另含 `build-no-pipewire` 回归防护与独立 `tests` job。
- `release.yml`：tag `v*`（及手动 `workflow_dispatch`）触发。通过 `uses` 复用 `build-matrix.yml`，`softprops/action-gh-release`
  v3 生成 draft release（含全部发行版 DEB/RPM 产物）。
- onnxruntime 双策略：`system`（发行版系统包，DEB 开 dpkg-shlibdeps 自动依赖，
  RPM 由 rpmbuild 自动依赖）或 `download`（官方 NuGet 包 `Microsoft.ML.OnnxRuntime` 1.28.0，含 SHA-256 校验与缓存加速）。
- 测试：6 发行版 build 矩阵只构建打包；`verify` job 在 Ubuntu 24.04 上执行无 WS 测试与硬化加载校验；全量单元/集成/协议测试（含 WebSocket 用例与 `model_gui` 测试）在独立 `tests` job（Ubuntu 26.04 容器，`-DBUILD_TESTS=ON`）中执行 `ctest --test-dir build --output-on-failure`。

## 打包

- Arch: AUR 包在仓库外部单独维护（https://aur.archlinux.org/packages/fcitx5-voice-input），不在 CI/Release 中构建
- DEB / RPM: CPack 自动生成（6 发行版 CI 矩阵）
