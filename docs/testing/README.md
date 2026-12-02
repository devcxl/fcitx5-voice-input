# 测试现状

> 状态：当前实现文档。测试源在仓库 `tests/`，由 CMake 选项 `BUILD_TESTS`（默认 `OFF`）编译，`ctest` 运行。

## 运行方式

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DBUILD_TESTS=ON
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

CI 中 `ci.yml` 的 `tests` job 在具备 WS 能力的 Ubuntu 26.04 上开启 `BUILD_TESTS` 并执行 `ctest`；多发行版 build 矩阵不重复跑测试。

## 测试源码组织

- 共享源码用 OBJECT library 只编译一次：`tests/CMakeLists.txt` 的 `model_manager_test_objects`（6 个 `model_manager_*` 测试）与 `ws_asr_test_objects`（WS 会话共享的 ASR/Base64 源码）；`src/model_gui/tests/CMakeLists.txt` 的 `model_gui_test_shared_objects`（`plugin_test` / `poll_test` 共用的 GUI 源码）。目标专属定义（如 `VOICE_INPUT_MODEL_INSTALLER`）仍留在各自目标内编译。
- 共享测试夹具在 `tests/support/`：`socket_util.h` 提供假 WS 服务端的阻塞 socket 原语（超时兜底、可中断、`MSG_NOSIGNAL`），`test_wait.h` 提供有界轮询等待（含到期最终探测变体），`test_fs.h` 提供临时目录/文本读写/环境变量工具；协议交互与目录布局语义仍留在各自夹具头。
- model_gui 的两个子进程使用者 `InstallerRunner` 与 `ModelCheckRunner` 继承同一 `QProcessRunner` 基类（可执行性校验、QProcess 接线、stdout/stderr 分行、取消与阻塞收尾）；协议解析与结果信号由子类保留。Qt 页面测试共用 `src/model_gui/tests/support/plugin_test_support.h` 的检查与临时脚本工具。

## 测试清单

表按 `tests/CMakeLists.txt` 与 `src/model_gui/tests/CMakeLists.txt` 的 `add_test` 注册项维护；`*` 通配行对应同一测试可执行文件展开的多个场景用例，新增或删除测试须同步本表。

| 测试 | 覆盖范围 | 类型 |
|------|---------|------|
| `model_gui_installer_protocol_test` / `model_gui_model_status_test` / `model_gui_installer_runner_test` / `model_gui_model_check_runner_test` / `model_gui_plugin_test` / `model_gui_poll_test` | Qt 模型管理配置页插件：安装器 JSON 行协议解析、运行状态解析、`QProcess` 启动与取消、安装状态查询、插件加载与页面交互、有界轮询（`ENABLE_MODEL_MANAGER_GUI=ON` 时注册） | 单元 + 集成（Qt/D-Bus mock） |
| `sherpa_paths_test` | 热词路径与编码判定（cjkchar/bpe）、逐字拆分与 ASCII 大写对齐、`PrepareSherpaBpeVocab` 派生词表分值与损坏回退、缺失/空文件回退、不可读文件降级（`chmod 000` 时三种编码均不把路径交给 sherpa，root 下报 77 记 SKIP） | 单元 |
| `sherpa_model_verify_test` | 受控模型解析与逐文件 SHA-256/尺寸校验：清单固定 id/version、缺文件、篡改、符号链接、流式/非流式错配 | 单元 |
| `model_manager_config_test` | 本地后端配置中的 `ModelManager` 外部入口与隐藏行为 | 单元 |
| `model_manager_test` / `model_manager_extract_test` / `model_manager_fs_test` / `model_manager_child_test` / `model_manager_publish_test` / `model_manager_safe_remove_test` | 清单/路径/摘要、归档白名单解包、安全文件系统与删除、安装锁与原子发布、试加载子进程及状态查询 | 单元 + 子进程 |
| `model_manager_status_absent` / `model_manager_status_unknown` | `--check-model` 只读查询：未安装输出 `absent`、未知 id 失败 | 集成（真实安装器） |
| `engine_backend_prepare_test` | 本地模型异步准备：代次过滤、单在途、取消不 join、结果引擎离主线程析构 | 单元 |
| `engine_backend_*` | 后端切换：云端同步、非活跃子配置不重载、模型通知、失败保留旧引擎/不回退云端、加载中销毁、快速本地↔云端切换、状态只读 | 集成（真实引擎） |
| `engine_llm_hot_reload_test` | LLM 配置热更新：启动禁用、运行期启用与修改模型/流式标志、非 openai 活跃后端下保存 `asr/openai` 仍热更新 LLM 且不重建 ASR、运行期关闭或清空模型时清空 `LLMClient` | 集成（真实引擎） |
| `session_worker_completion_test` | worker 完成标志的等待语义（`WaitForWorkerCompletion`） | 单元 |
| `audio_frame_assembler_test` | 音频帧组装（16kHz/512 samples 窗口） | 单元 |
| `llm_request_cancellation_test` | LLM 请求按 generation 取消/发布门 | 单元 |
| `result_coordinator_test` | 结果汇聚：保序、跳过、LLM 回退、终态不丢 | 单元 + 并发 |
| `asr_ordering_test` | `OrderedResultBuffer` 保序与引擎容量取消 | 单元 |
| `realtime_terminal_state_test` | Realtime 终态判定与传输失败决策表 | 单元 |
| `ws_frame_reassembly_test` | WS 消息重组：跨 TCP 分片保留前缀、超限整条丢弃且边界恢复、类型过滤、CLOSE 复位；真实 `RealtimeAsrSession` / `VolcengineAsrSession` 分片端到端 | 单元 + 集成（本地假 WS 服务端） |
| `realtime_commit_tracking_test` | Realtime 终态判定：按 `item_id` 追踪在途 item、`error` 不造成计数漂移、缺失 ack 时仍能识别最终、`failed` 精确移除、End 空闲超时常量关系 | 单元 |
| `realtime_commit_e2e_test` | 复刻 issue #44 场景：周期 commit 被 `error` 拒绝 + End 后补发最终 `completed` → final 在 3s 内到达且文本正确 | 集成（真实会话 + 假 WS 服务端） |
| `ordered_buffer_stall_test` | 保序闸门停滞放行：卡死段在阈值内不误伤、超阈值后以超时错误放行、后续段按序交付、迟到结果被丢弃、显式 `Skip` 语义不变；`ResultCoordinator` 端到端交付 | 单元 + 并发 |
| `deepseek_protocol_test` | DeepSeek ASR 请求体与 WAV 编码：multipart 仅含 `file` 字段（不发 model/language）、边界闭合、16kHz 单声道 16-bit 头与采样值 | 单元 |
| `chat_asr_request_test` | chat 模式请求体构造：language 按配置发送、`enable_itn` 可关、空 `asr_options` 省略、model/messages/data URL 形状 | 单元 |
| `ws_send_budget_test` | WS 发送预算：单次发送到期即失败（不无限重试）、取消优先；真实 Realtime/Mistral/Volcengine 会话在「上游不读 socket」下 `End()` 有界收敛、产出终态、`JoinWithTimeout` 不超时 | 单元 + 集成（本地假 WS 服务端） |
| `engine_ui_*` | 输入框销毁、有效面板清空、worker 回调排队后销毁、快速重新激活时过滤旧 UI 任务、待提交文本只提交给原输入框 | 集成（真实引擎 + Fcitx dispatcher） |
| `ws_invalid_response_*` | Realtime/豆包异常 JSON、字段类型/数值溢出、嵌套结果深度、非法 gzip；断言一次错误/一次空 final、无非法文本、worker 在 Cancel 前自行完成；可空字段后仍交付正常 delta | 集成（真实会话 + 本地假 WS 服务端） |
| `ws_worker_*` | partial/error/final callback 抛异常、非标准异常、final 不重试；豆包空确认帧后仍正常交付 | 集成（真实会话 + 本地假 WS 服务端） |
| `mistral_session_*` | HTTP 握手状态码与永久拒绝、创建/配置/推流/flush/end 顺序、正常全文、嵌套错误/非法字段、回调异常、取消与断连收尾 | 集成（真实 Mistral 会话 + 本地交互式 WS 服务端） |
| `engine_ui_focus-*` | 失焦保流、回焦复用、新旧 generation、无焦点关闭、死亡流关闭、其他上下文切换/停用 Voice Input 不误关 | 集成（真实引擎 + Fcitx dispatcher） |
| `pulse_capture_routing_test` | dev=nullptr/可移流/身份/格式、无 pactl、建流失败与重试、暂停丢弃与半帧清空、设备挂起（5s 无帧）下 `Stop()` <200ms 有界返回、context/stream 建连超时清理与恢复、运行期流失败恢复、非对齐分片与 hole、libpulse 线程/锁协议零违规（#54 / #95） | 集成（真实 capture + dlopen 假库） |
| `pipeline_capture_lifecycle_test` | 保流期间无识别、取消会话、清旧应用缓存、健康流复用、死流恢复、幂等关闭、设备挂起下有界 `Stop()` 与 DEBUG timing 校验 | 集成（真实 Pipeline/Capture + 外部边界替身） |
| `pipewire_capture_lifecycle_test` | 保流/丢弃、新音频恢复、旧 RT callback 跨 epoch、空 buffer 后首帧、error 后 liveness 与资源回收 | 集成（真实 capture + dlopen 假库；PipeWire 可选编译） |

## 约定

- 测试不依赖外部网络与真实 API Key：网络类用例在进程内起假服务端（回环端口），协议握手由测试自实现。
- 并发/线程用例必须有界：等待使用固定上限轮询，会话统一 `Cancel()` + `JoinWithTimeout`。
- 修复缺陷时遵循 RED → GREEN：先在未修复代码上运行同一用例确认失败，再实施修复并确认通过。
- 涉及「永久阻塞」类缺陷的用例显式设置 `ctest` `TIMEOUT`（`ws_frame_reassembly_test` 120s、`ws_send_budget_test` 90s）：回归时表现为超时失败，而不是挂住 CI。
- UI 测试链接本次构建的 addon，以 Linux ELF 符号替换隔离 `Pipeline` 启动/暂停/停止/采集状态和两个公开回调注册入口；不访问引擎私有状态，不启动录音/云端。每个用例使用构建目录下独立的 XDG 路径，不能读取真实用户配置。若改用 `-Bsymbolic` 等禁用符号替换的链接选项，需同步调整该测试边界。
- 假录音库仅在构建目录，不安装或覆盖系统库；capture 测试子进程用 LD_LIBRARY_PATH 在真实 dlopen 边界加载。Pipeline 测试仅替换 VAD 模型入口及 ASR 引擎，不替换 Pipeline 编排；测试不能改变用户默认输入或应用路由。
- WS 回归共用 `tests/support/fake_ws_server.h`（底层 socket 原语由 `socket_util.h` 提供）：停用可中止收发/accept，join 后回收 socket；投递后保留连接，避免 EOF 触发的重连让未处理消息假通过。异常响应必须先观察 `workerDone` 再清理，不能先 Cancel 掩盖错误；回调观察值由共享测试夹具持有，超时也不能留下悬空捕获。
- `ws_invalid_response_*` / `ws_worker_*` 缺少运行期 WS 能力时返回 77，由 CTest 明确记录为跳过，不能据此宣称后端已通过协议验证。
- `mistral_session_*` 同样以 77 表示缺少 WS；交互夹具复用共用帧编码与握手工具，验证客户端发送事件，而不只预置返回文本。测试只覆盖本地协议/生命周期，真实 HTTP 拒绝的账户/模型原因必须结合更新后的状态码日志排查。

## 崩溃修复验证记录（2026-10-09）

- 未修复时：公开 UI 销毁场景 SIGSEGV；两个非法字段场景均因 `Json::LogicError` SIGABRT。旧基线上的 8 个回调异常场景也均 SIGABRT。
- 修复后：Release 全套 28/28 通过；独立 Debug + AddressSanitizer/UndefinedBehaviorSanitizer 构建全套 28/28 通过。初版遗漏豆包空确认帧的兼容性，新增用例先失败后修复。
- UI 核心 5 个场景连续 10 轮通过；无真实账号、云端、录音或安装操作。这不等于真实云端兼容性/七发行版 WS 运行矩阵已经验证，见下方平台限制和 [后续任务](../development/tasks/asr-crash-follow-ups.md)。

## Mistral 修复验证记录（2026-10-11）

- 新增 17 个会话场景：旧实现 16 个失败、合法取消对照通过，其中非法 text/root 与三个回调异常共 5 个 SIGABRT。HTTP 401/404 原样重试三次、正常终态文本重复、End 重试覆盖真实 HTTP 拒绝均已复现。
- 测试 callback 共享持有观测状态，失败清理也不能留下悬空栈引用；客户端事件时序检查包含 delayed-created 前是否已发送数据。
- 这些测试没有使用真实账户或安装 addon；用户实际握手拒绝的 HTTP 状态码与云端正常转写仍需更新后人工复测。

## 系统路由/保流验证记录（2026-10-12）

- 旧猜源、200ms 失焦停流、未接投递门闸及旧 PipeWire 缓存分别由公开边界测试确认失败后修复。
- Release 完整构建与 38 项 ctest 通过；10 项核心生命周期测试重复 20 轮通过，无 PipeWire 可选构建与相关测试通过。复核补充的其他 Voice Input 上下文误关和空 buffer 后首帧均先失败后修复。链接卫生仍满足无录音库直接符号/DT_NEEDED。
- 用户于 2026-10-13 在自己的 XFCE 电脑上确认双麦克风正常、可通过音频管理器切换设备，接受该环境下的基本可用性。此为用户实测反馈，不是代理硬件测试；音频服务、实际采集后端和设备型号未提供，不推定 PulseAudio 与原生 PipeWire 均已覆盖。
- 其他桌面、未确认的采集后端，以及失焦无上传/回焦无旧音频/托盘关闭的逐项现场结果仍未验证。详见 [调研与限制](../development/research/issue-54-audio-source-routing.md)。

## PulseAudio 异步有界停止验证记录（#95）

- `PulseAudioCapture` 由同步 `libpulse-simple`（`pa_simple_read` + `join`）迁移至 `libpulse` 异步 `pa_threaded_mainloop` + `pa_context` + `pa_stream`，保持 dlopen 零链接依赖、`dev=nullptr` 委托路由与既有应用/流身份。
- `fake_pulse`（`libpulse.so.0`）内置线程/锁协议哨兵，校验所有 context/stream 调用持 mainloop 锁、先 `stop` 再 `free`、空 buffer 不调用 `drop`。
- 新增 4 项专项回归（设备 5000ms 挂起下 `Stop()` <200ms 返回并可重启、context/stream 建连 2s 超时清理并可恢复、运行期流失败恢复、300 字节非对齐分片与静音 hole）；Release 与 Debug ASan/UBSan 均全绿通过。

## 平台限制（已实测）

流式 WS 后端需要 libcurl 编译时启用 WebSocket。实测：

| 发行版 | 系统 libcurl | `ws`/`wss` 协议 |
|--------|-------------|----------------|
| Ubuntu 24.04 | 8.5.0 | 不可用 |
| Debian 12 | 7.88 | 不可用 |
| Ubuntu 26.04 / Debian 13 / Fedora 44 / openSUSE Tumbleweed | 8.x 新版 | 可用 |

`ws_frame_reassembly_test` 通过 `curl_version_info()` 探测 `ws` 协议：不具备时打印 `SKIP` 并跳过协议级用例（接收器状态机单测仍然执行），避免把平台限制误报为回归。CI 中新增 `tests` job（容器 `ubuntu-26.04`）保证协议级用例在具备 WS 的环境中真实执行。
