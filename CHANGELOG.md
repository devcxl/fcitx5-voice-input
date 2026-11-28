# Changelog

> 早期补丁版本 v0.1.1–v0.1.4 未单独维护条目，变更历史见对应 Git tag 与 GitHub Releases。

## [Unreleased]

### Added
- 本地模型管理：新增 `voice-input-model-installer` 一次性安装进程与 fcitx5-configtool 的 Qt 模型管理页，支持下载或导入官方压缩包、进度与取消、安装校验及运行状态展示（流式 `online-zipformer` / 非流式 `offline-x-asr`）
- 受控模型加载：本地后端只从编译期清单解析固定 id/version，`Init` 前逐文件校验 SHA-256 与字节数；版本目录从 `models` 起拒绝符号链接，`install.json` 不作为信任依据
- 本地模型异步准备：首次激活与热切换在后台线程加载模型，主线程按 generation 取回结果；加载期间显示「本地模型加载中...」，仍在语音输入上下文时完成后自动启动 pipeline
- 模型运行状态只读镜像（`model/status/online|offline`）：`idle` / `loading` / `ready` / `failed` 与实际加载的模型 id/version，供 GUI 轮询；`setSubConfig("model/online|offline")` 作为安装完成通知触发重载

### Changed
- 本地 ASR 配置移除 `ModelDir`，改为「管理本地模型」入口；不再扫描模型目录或接受用户指定的模型文件路径
- 云端后端保持主线程同步初始化；本地后端切换会先摘除旧引擎，同一后端重载失败保留旧引擎，云端切本地失败不回退云端
- 仅当前后端相关的配置变化才重建引擎；无关子配置保存不再触发本地模型重载
- 热词编码按已校验模型词表判定；X-ASR 非流式后端由已校验 `tokens.txt` 派生合法分值的 `bpe-vocab.txt`，不加载未纳入清单的 `bpe.vocab`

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
