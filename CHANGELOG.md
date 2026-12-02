# Changelog

> 早期补丁版本 v0.1.1–v0.1.4 未单独维护条目，变更历史见对应 Git tag 与 GitHub Releases。

## [0.8.0] - 2026-12-02

### Added
- 新增 DeepSeek ASR 后端（`deepseek`）：调用 DeepSeek 非流式 ASR API（`POST {BaseUrl}/tools/asr`），每段静音后整段上传 16-bit PCM WAV，服务端自动识别语种并返回整段文本；新增 `voiceinput-deepseek.conf` 子配置（`BaseUrl` / `ApiKey` / `AutoCommit`）与 GUI 后端入口
- 新增共享上传工具：`asr/utils/wav_encoder`（浮点 PCM → 16-bit WAV）与 `asr/utils/curl_callbacks`（libcurl 写入/取消回调），OpenAI Whisper 与 DeepSeek 共用，避免重复实现

### Changed
- 文档与测试同步：新增 DeepSeek 后端指南，更新配置总览、架构/组件详述、路线图与中英文 README；新增 `deepseek_protocol_test` 覆盖 multipart 请求体（仅 `file` 字段）与 WAV 编码

## [0.7.0] - 2026-11-29

### Added
- 本地离线/流式 ASR（sherpa-onnx）：新增 `sherpa_onnx`（流式 Zipformer）与 `sherpa_offline`（非流式 X-ASR）两个本地语音识别后端，支持本地热词提权（`HotwordsFile` / `HotwordsScore`）与断网识别（#71）
- 本地模型管理：新增 `voice-input-model-installer` 一次性受控安装进程与 `fcitx5-configtool` 的 Qt5/Qt6 模型管理配置页插件（`libvoice-input-model-gui.so`），支持下载或导入官方压缩包、进度与取消、安装校验及运行状态展示（流式 `online-zipformer` / 非流式 `offline-x-asr`）（#71）
- 受控模型加载与异步准备：本地后端只从编译期清单解析固定 id/version，`Init` 前逐文件校验 SHA-256 与字节数（防符号链接）；首次激活与热切换在后台线程加载模型，加载期间显示「本地模型加载中...」，不阻塞 Fcitx5 主线程（#71）
- 模型运行状态只读镜像（`model/status/online|offline`）：向配置界面暴露 `idle` / `loading` / `ready` / `failed` 与实际加载的模型版本；`setSubConfig("model/online|offline")` 在安装完成后自动触发热重载（#71）

### Fixed
- 修复 PulseAudio 设备挂起/服务无响应时 `Stop()` 可能无界阻塞主线程的问题：从同步 `libpulse-simple`（`pa_simple_read` + `join`）迁移至 `libpulse` 异步 `pa_threaded_mainloop` + `pa_stream`，建连受 2s 超时约束、`Stop()` 有界退出（<200ms），保持零链接依赖 `dlopen`、系统委托路由与单锁线程安全（#95, #104）
- 修复 Mistral Realtime 握手错误诊断、协议防护与文本收尾：安全记录 HTTP 状态码且对 401/403/404 等永久拒绝不重试，新增独立协议模块 `mistral_protocol.h` 严格校验字段类型（防 `Json::LogicError` 崩溃），接入 `RunAsrWorker` 异常边界并等待 `session.created` 后推流（#53）
- 修复保存 `asr/openai` 子配置后 LLM 后处理开关、模型、提示词与流式选项未热更新的问题，跨全部活跃 ASR 后端即时生效（#84, #103）
- 修复日志隐私合规问题：OpenAI ASR 调试日志与 LLM 解析失败警告改为仅输出字符长度与 HTTP 状态码，不再记录语音转写或润色正文（#94, #103）
- 修复 `voiceinput.conf.in` 将插件版本号误填为 Fcitx5 Core 依赖版本的问题，统一 Fcitx5 最低版本口径为 `5.0.21`（#66, #103）
- 修复 X-ASR 本地热词 `bpe_vocab` 失效问题：由已校验 `tokens.txt` 派生合法分值的 `bpe-vocab.txt`，并对不可读热词文件做前置校验与安全降级（#71）

### Changed
- 本地 ASR 配置移除 `ModelDir`，改为「管理本地模型」入口；配置与界面文案统一为「本地流式 / 本地非流式」；仅当前活跃后端相关子配置变更才重载 ASR 引擎，同一后端重载失败保留旧引擎、云端切本地失败不回退云端（#71）
- CI ONNX Runtime 下载策略改用官方 NuGet 包 `Microsoft.ML.OnnxRuntime` 1.28.0（SHA-256 校验），适配上游 GitHub Releases 不可用问题；`ci.yml` 的 `pull_request` 触发移除 `paths-ignore` 以满足分支保护门禁（#71, #102）
- 全量文档同步最新实现：新增本地流式/非流式后端指南与 `ADR-0005` / `ADR-0006`，补齐老发行版（Ubuntu 24.04 / Debian 12）DEB 的 onnxruntime 运行时说明与 `ldd` 排查步骤，修复 VitePress 站点 logo 路径与文档死链（#77, #101, #102, #103, #104）

## [0.6.1] - 2026-11-06

### Added
- 增加输入法切换阶段耗时的 DEBUG 计时打点（`[voice-input:timing]`），便于排查冷启动、音频流协商与启停时延

### Fixed
- 修复 UI 生命周期与输入框销毁导致的宿主崩溃（SIGSEGV）：`activeIc_` 改用弱引用安全追踪，输入法停用时同步清理并提交原输入框内容（#52）
- 修复 WebSocket 异常响应导致的 worker 崩溃（SIGABRT）：严格校验 OpenAI Realtime 与火山引擎豆包非标返回，协议异常收敛为一次空终态且不重试（#52）
- 修复录音设备切换与焦点管理：移除 PulseAudio 猜源，音频路由交由系统接管；实现失焦保流与回焦无缝恢复，避免频繁启停音频设备（#55）

### Changed
- 完善自动化测试：引入 PipeWire / PulseAudio / WebSocket 回环 Mock 夹具与故障注入，覆盖 UI 销毁、失焦恢复与协议异常等场景（#52, #55）
- CI 与发版矩阵重构：移除仓库内 AUR 打包脚本（改为外部单独维护），CI 矩阵收拢为 6 发行版原生构建（#57）
- 基础设施清理：移除 `.cabbage` 门禁工具链，重构 VitePress 文档站并补齐开发指南（#56）

## [0.6.0] - 2026-10-01

### Added
- OpenAI 兼容 `chat` 模式支持小米 MiMo ASR（`mimo-v2.5-asr`）：新增 `EnableItn`
  开关（默认开；MiMo 的 `asr_options` 仅定义 `language`，建议关闭）

### Fixed
- 修复 `chat` 模式 `asr_options.language` 被整体覆盖、实际从未发送的问题；
  请求体构造抽至 `asr/utils/chat_asr_request` 并加单元测试
- 修复 Realtime 终态判定：按 `item_id` 追踪在途 item，`error` 不再导致 30s
  兜底等待（#44）
- 修复保序闸门单段卡死阻塞后续所有语音段：新增停滞放行（#43）
- 修复 WS 发送与 End 路径无界阻塞：在发送预算与 End 预算内收敛，上游不读
  socket 时不再拖住会话回收（#42）
- 修复跨 TCP 分片的 WS 事件消息丢弃已收前缀（#41）

### Changed
- CI 新增 `tests` job：在具备 WebSocket 的容器中真实执行协议级用例；
  `BUILD_TESTS` 使用说明同步
- 文档：入门/安装/配置/排障指南（#40）、产品 PRD 现状基线、测试现状、流式
  后端运行排查；小米 MiMo 配置融合进 Chat 模式文档（#50）

## [0.5.0] - 2026-08-26

### Added
- Mistral Realtime 流式语音转写（`voxtral-mini-transcribe-realtime-2602`），
  支持 `target_streaming_delay_ms` 延迟配置（#33）

### Fixed
- 修复多会话并发结果乱序：按 utteranceId 保序交付（#28）
- 修复 PipeWire 非对齐采样点被丢弃导致的音频截断（#29）
- 修复 LLM 请求取消后无法再次发起的问题（#30）
- 修复已完成会话的 worker 线程未回收（#31）

### Changed
- 打包/依赖：PulseAudio 捕获列为必需基线，PipeWire 保留为可选回退（#27）
- release workflow 支持 `workflow_dispatch` 手动触发（tag 参数）

## [0.4.1] - 2026-08-12

### Changed
- CI 重构：7 发行版容器矩阵构建（Ubuntu 24.04/26.04、Debian 12/13、Fedora 44、
  openSUSE Tumbleweed、Arch），产出 DEB/RPM/pkg.tar.zst 原生包（#22）
- onnxruntime 双策略：发行版系统包优先（DEB 开 dpkg-shlibdeps 自动依赖、
  RPM 由 rpmbuild 自动生成），无系统包的发行版下载 upstream release（1.28.0）
- AUR 构建去除 Docker daemon（archlinux 容器内 makepkg）
- release 改用 softprops/action-gh-release v3 创建 draft release

### Fixed
- 修复 curl >= 8.2.0 的 `curl_ws_recv` metap 参数 const 化导致的编译失败
  （Debian 12 curl 7.88 等老版本，按 LIBCURL_VERSION_NUM 条件分支）

## [0.4.0] - 2026-08-11

### Added
- OpenAI GPT-Realtime 流式实时转录（#10/#11）
- 输入法图标 SVG + 多尺寸 PNG（#13）
- 录音后端可选依赖：PipeWire/PulseAudio 任一缺失时仅失去对应后端，addon 仍可构建（#19）
- 录音库运行期 dlopen 延迟加载：无链接期 DT_NEEDED 依赖，库升级/soname 变更不影响已安装 addon（#19）
- DEB 包补齐 Depends/Recommends 依赖声明；CI 新增 build-no-pipewire 降级构建验证（#19）

### Fixed
- 修复会话线程 UAF 与多处数据竞争（#14/#15）
- 日志降级、配置权限、停止路径与资源上限加固（#14/#16）
- Realtime 引擎周期 commit 失效 / End 尾部音频丢失 / preedit 回退（#12）
- 修复 PulseAudio Stop 跨线程 `pa_simple_free` 导致的 `free(): invalid pointer` 崩溃（#17）
- 修复 classicui 不显示图标问题（#13）

## [0.3.1] - 2026-07-14

### Changed
- 构建/安装脚本移至 `scripts/`

## [0.3.0] - 2026-07-13

### Added
- 输入法图标：SVG 矢量图标 + 多尺寸 PNG（16/22/24/32/48）
- `voiceinput.conf` 输入法注册配置文件
- 输入法注册采用 `OnDemand=True` conf 模式，对齐 fcitx5 官方做法

### Fixed
- 修复 classicui 不显示图标问题（仅 SVG 不被 GTK 图标主题识别）
- 修复 conf + C++ `listInputMethods()` 双重注册冲突
- 清理无意义的假多语言占位

## [0.2.0] - 2026-06-30

### Added
- 火山引擎 WebSocket ASR 支持
- LLM 后处理客户端（文本润色）
- ASR Session Reaper（会话回收机制）

## [0.1.5] - 2026-06-15

### Added
- PulseAudio 音频捕获后端
- Silero VAD 集成
- 管道编排（FrameQueue → VADWorker → UtteranceQueue → ASRWorker）

## [0.1.0] - 2026-06-01

### Added
- 初始版本：OpenAI 兼容 API ASR
- PipeWire 音频捕获
- Fcitx5 InputMethodEngineV2 集成
