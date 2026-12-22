# 开发指南

本指南面向希望参与 fcitx5-voice-input 开发的贡献者，覆盖环境准备、构建、测试与代码结构导航。架构细节见 [ARCHITECTURE](/architecture/)，用户侧安装配置见 [快速入门](/guide/getting-started)。

## 项目本质

Fcitx5 Addon（共享库），多线程架构（主线程 / Capture / VAD Worker / ASR Worker），无独立守护进程。addon 本体不依赖 Qt；本地模型管理界面是独立的 Qt 配置插件。许可证为 LGPL v3。

## 环境依赖

**必需：**

| 依赖 | 说明 |
|------|------|
| fcitx5 开发包 | Debian/Ubuntu `libfcitx5core-dev`，Fedora/openSUSE `fcitx5-devel`，Arch `fcitx5`；pkg-config 名 `fcitx5`（Debian/Ubuntu 回退 `Fcitx5Core`），CMake 目标 `Fcitx5Core` |
| gettext | 提供 `msgfmt`，编译 `po/` 翻译；`find_program(... REQUIRED)`，配置阶段硬性要求 |
| jsoncpp | 配置与协议解析 |
| libcurl (>= 7.86.0) | HTTP/WebSocket 客户端 |
| zlib | 压缩 |
| onnxruntime | Silero VAD 推理 |
| OpenSSL Crypto | 本地模型 SHA-256 校验 |
| libpulse | **必需**采集基线（PulseAudio 异步 mainloop，兼容 pipewire-pulse） |

启用 Sherpa 模型管理时还需要 libarchive、Qt 5 或 Qt 6 的 Widgets/DBus 开发文件，以及对应版本的 Fcitx5 Qt WidgetsAddons。模型安装器和配置插件独立于 addon 构建。

**可选：** `pipewire-0.3`（libpipewire-0.3）仅提供 PulseAudio 不可用时的直连回退；未安装其开发包时不编入该后端，构建不受影响。运行期两个录音库均为 dlopen 延迟加载，无链接期依赖。

各发行版安装命令可参考 [`.github/actions/build/distro/*.sh`](https://github.com/devcxl/fcitx5-voice-input/tree/main/.github/actions/build/distro)（CI 在 6 个发行版容器中验证过：Ubuntu 24.04/26.04、Debian 12/13、Fedora 44、openSUSE Tumbleweed）。

## 获取源码

```bash
git clone https://github.com/devcxl/fcitx5-voice-input.git
cd fcitx5-voice-input
git submodule update --init --recursive
```

## 构建

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DBUILD_TESTS=OFF
cmake --build build -j"$(nproc)"
```

构建产物为 `build/voice-input-addon.so`（无 `lib` 前缀）。

**CMake 选项：**

| 选项 | 默认 | 说明 |
|------|------|------|
| `BUILD_TESTS` | `OFF` | 编译 `tests/` 与 `src/model_gui/tests/` 下的测试 |
| `ENABLE_SHERPA_ONNX` | `ON` | 本地 ASR。优先内嵌编译 `third_party/sherpa-onnx`，其次系统库；`OFF` 时两个本地后端编译为 stub |
| `ENABLE_MODEL_MANAGER_GUI` | `ON` | 编译本地模型配置插件；关闭后不显示管理入口 |
| `ONNXRUNTIME_ROOT` | (自动探测) | 自定义 ONNX Runtime 安装路径 |
| `SHERPA_ONNX_ROOT` | (自动探测) | 系统 sherpa-onnx 自定义安装路径（子模块缺失时使用） |

音频捕获后端由依赖探测自动决定，不提供 CMake 开关（`HAVE_PULSEAUDIO` / `HAVE_PIPEWIRE` 只是由探测结果定义的编译宏，`-D` 设置无效）；不安装 `pipewire-0.3` 开发包即不会编入 PipeWire 直连。

::: warning 不要随意安装
除非明确需要，构建即可，不要执行 `cmake --install`——安装会写入 `/usr` 等系统路径，覆盖现有 fcitx5 环境。
:::

## 测试

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DBUILD_TESTS=ON
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

测试覆盖 WS 帧重组、结果保序、Realtime 终态判定、会话生命周期等关键路径，完整清单见[测试概览](/testing/)。CI 中 `ci.yml` 的 tests job 在 Ubuntu 26.04 上开启 `BUILD_TESTS` 并执行 `ctest`。

测试源码按复用组织：`tests/CMakeLists.txt` 与 `src/model_gui/tests/CMakeLists.txt` 用 OBJECT library（`model_manager_test_objects`、`ws_asr_test_objects`、`model_gui_test_shared_objects`）让多个测试目标只编译一次共享源码；网络/文件/等待夹具集中在 `tests/support/`（`socket_util.h`、`test_wait.h`、`test_fs.h`），model_gui 的安装器与 `--check-model` 运行器共用 `QProcessRunner` 基类。

## 代码结构导航

```
src/addon/
├── engine.cpp/.h          # Fcitx5 InputMethodEngineV2 入口
├── engine_results.cpp     # 识别结果上屏/状态栏/preedit（engine.cpp 拆分）
├── engine_backend.cpp/.h  # 后端快照、工厂与热切换
├── engine_asr_prepare.cpp/.h # 本地模型异步准备
├── backend_registry.h     # ASR 后端元数据单一注册表（名称/子配置/INI/枚举/本地标志）
├── types.h                # AudioFrame/SpeechEvent/AsrResult 类型定义
├── config/                # FCITX_CONFIGURATION 配置定义（全局 + 6 个后端子配置）
├── capture/               # 音频捕获：PulseAudio（优先）/ PipeWire（fallback）
├── vad/                   # Silero ONNX VAD + Idle/Speaking 状态机
├── pipeline/              # 管道编排、结果汇聚（保序 + LLM 后处理）
├── asr/                   # AsrEngine/AsrSession 抽象与各后端实现
│   ├── batch_asr_session.h      # 整段上传型会话基类（OpenAI/DeepSeek 共用）
│   ├── streaming_asr_session.h  # WS 流式会话骨架（音频队列/End 预算/异常边界）
│   └── utils/             # Base64、WS 帧收发（ws_frame_*/ws_deadline/ws_connect）、multipart_form、text_utils、受控模型解析/校验
├── llm/                   # LLM 后处理（流式/非流式，generation 取消）
└── utils/                 # audio_buffer、thread_safe_queue、pcm_convert、timing

src/model_manager/         # 受控模型安装器（清单/校验/解包/试加载/原子发布；model_verify.h 与 addon 共用）
src/model_gui/             # fcitx5-configtool 的 Qt 模型管理插件（含 tests/；qprocess_runner.cpp/.h 子进程运行器基类）
tests/                     # 单元/集成/协议测试（BUILD_TESTS=ON）
└── support/               # 共享夹具：假 WS/Pulse/PipeWire 服务端、socket/wait/fs 原语
```

数据流：`FrameQueue → VADWorker → SpeechEventQueue → AsrSession worker → ResultCoordinator → eventDispatcher → 主线程上屏`。

深入阅读：
- 系统组成与线程模型 → [ARCHITECTURE](/architecture/)
- AsrSession 生命周期设计 → [v4 会话模型](/architecture/v4-asr-session-model)
- 各模块实现细节 → [组件细节](/architecture/component-details)
- 历史设计决策 → [ADR 目录](/architecture/adr/ADR-0001-gpt-realtime-asr)

## 关键约定（改代码前必读）

- **Addon 注册**：`FCITX_ADDON_FACTORY(...)` 必须在 `namespace fcitx` 外部。
- **PipeWire 回调**：`on_process` 内 ≤100μs，只写 ring buffer，禁止阻塞/VAD/分配。
- **音频格式统一**：16kHz mono、int16、512 samples/window（32ms）。
- **WS 收发有界**：收包用 `WsFrameReceiver`，发送有单次/总预算（`WsDeadline`），保证 `End()` 在 SessionReaper 的 15s join 内收敛。
- **Ring buffer**：故意不提供 `Clear()`（避免与回调 data race），清空用 `Read()` drain 模式。
- **配置热加载**：`setConfig()` → 保存 `voiceinput.conf` + `pipeline_->SetConfig()`；仅后端变化或当前无可用引擎时重建 ASR，子配置也只重载对应活跃后端。
- **本地模型**：只从编译期清单解析固定 id/version，`Init` 前逐文件校验 SHA-256；不在 addon 中扫描目录或接受用户模型路径。模型加载必须在 `AsrPrepareCoordinator` 后台线程完成，主线程只轮询结果。
- **ASR 后端注册表**：`src/addon/backend_registry.h` 的 `kAsrBackends` 是名称、子配置路径、INI 文件、引擎类型、本地标志、状态槽与 AutoCommit 能力的唯一来源，数组顺序即配置枚举。
- **分发/回收等待**：`AsrDispatcherLoop` 用 `ThreadSafeQueue::WaitPop`（500ms 上限）替代忙等，`Pause()` 唤醒等待者；会话 join 等 `WorkerCompletion` 条件变量，不做固定间隔轮询。

## CI 与发布

- **`build-matrix.yml`**：可复用工作流（`workflow_call`），定义 6 发行版容器矩阵（ubuntu 24.04/26.04、debian 12/13、fedora、opensuse）原生包（DEB/RPM）构建与 `verify` 链接校验/硬化加载校验。
- **`ci.yml`**：PR/push 触发，通过 `uses` 调用 `build-matrix.yml`，另含独立 `tests` job 与 `build-no-pipewire` 回归防护。
- **`release.yml`**：打 `v*` tag（及手动 `workflow_dispatch`）触发，复用 `build-matrix.yml` 并生成 draft release（全部发行版 DEB/RPM 产物）。
- **AUR 包**：[aur.archlinux.org/packages/fcitx5-voice-input](https://aur.archlinux.org/packages/fcitx5-voice-input)，在仓库外部单独维护，不随 CI/Release 构建。
- **`docs-deploy.yml`**：`docs/` 变更推送主分支后自动构建并部署 GitHub Pages 文档站。
- onnxruntime 双策略：`system`（发行版系统包）或 `download`（官方 NuGet 包 `Microsoft.ML.OnnxRuntime` 1.28.0，含 SHA-256 校验与缓存）。

## 提交变更

1. 从最新的 `main` 切出分支。
2. 改动保持手术式：每行 diff 能追溯到要解决的问题；不顺手重构无关代码。
3. 行为修复先补能复现失败的测试，再修复使其通过。
4. 若改动涉及架构（新增线程、修改管道阶段、更换协议），同步更新 `docs/architecture/index.md`，必要时新增 ADR。
5. 提交 PR 后 CI 会跑全发行版矩阵与测试，全绿后等待评审。
