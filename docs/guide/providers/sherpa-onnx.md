# Sherpa-ONNX 本地流式后端

sherpa-onnx 本地流式后端（`sherpa_onnx`）使用流式 zipformer transducer 模型，在本机 CPU 上完成识别：语音不离开计算机，断网可用，无需 API Key，说话过程中候选栏会持续刷新增量结果。配置保存在 `~/.config/fcitx5/conf/voiceinput-sherpa-onnx.conf`。

选择此后端：主配置中将 `ActiveBackend` 设为 `sherpa_onnx`（界面显示「Sherpa-ONNX 本地流式」），再点击齿轮 ⚙ 配置模型与热词。后端选择与其他全局参数见[配置总览](/guide/configuration)。

## 配置参数项

| 参数项 | 说明 | 默认值 | 描述 |
|---|---|---|---|
| `ModelManager` | 管理本地模型 | — | 打开 Qt 模型管理页，查看安装/加载状态、下载或导入官方模型压缩包（仅在构建时启用 `ENABLE_MODEL_MANAGER_GUI` 时显示） |
| `NumThreads` | CPU 推理线程数 (1-16) | `2` | 线程越多解码越快，CPU 占用也越高 |
| `HotwordsFile` | 热词文件路径 | (空，自动探测) | 留空时自动查找默认热词文件；显式配置但文件不存在或不可读时仅告警并关闭热词，不回退默认位置 |
| `HotwordsScore` | 热词提权分值 (1-10) | `2` | 作为 `hotwords_score` 传给 sherpa-onnx，数值越大热词权重越高 |
| `AutoCommit` | 无 LLM 时自动上屏 | `true` | 关闭后识别结果保留在预编辑区（preedit），不自动 commit 上屏 |

## 获取与管理模型

模型不随安装包分发，且**不接受任意本地路径或目录扫描**：本地后端只加载内置受控清单固定版本的模型（流式默认 `online-zipformer` / `sherpa-onnx-streaming-zipformer-zh-xlarge-int8-2025-06-30`），在 `Init` 前逐文件校验 SHA-256 与字节数，并从 `models` 目录起拒绝符号链接。

推荐通过配置页内的**「管理本地模型」**按钮安装：
- **下载并安装**：由独立一次性进程 `voice-input-model-installer` 从官方 Releases 下载归档、校验归档与逐文件 SHA-256、在子进程中试加载通过后原子发布至 `$XDG_DATA_HOME/fcitx5/voice-input/models/<id>/<version>`，完成后自动通知引擎后台重载。
- **从官方压缩包导入**：离线环境可提前下载官方 `.tar.bz2` 归档，通过「从官方压缩包导入…」导入，校验强度与在线下载完全相同。

也可通过命令行直接调用与 addon 同目录安装的 `voice-input-model-installer`：

```bash
# 在线下载并安装流式模型
/usr/lib/fcitx5/voice-input-model-installer --model online-zipformer
# 或导入本地官方压缩包
/usr/lib/fcitx5/voice-input-model-installer --model online-zipformer --archive /path/to/archive.tar.bz2
```

> 多架构发行版（如 Ubuntu / Debian）下安装器位于 `/usr/lib/x86_64-linux-gnu/fcitx5/voice-input-model-installer`；Fedora / openSUSE 位于 `/usr/lib64/fcitx5/voice-input-model-installer`。

## 热词

`HotwordsFile` 留空时，依次探测：

1. `$XDG_DATA_HOME/fcitx5/voice-input/hotwords.txt`（未设置时为 `~/.local/share/fcitx5/voice-input/hotwords.txt`）
2. `~/.config/fcitx5/hotwords.txt`

也可以用 `scripts/export-hotwords.sh` 从 fcitx5 自定义短语与用户词库导出默认位置的热词文件。

热词文件为 UTF-8 纯文本，每行一个热词（如 `深度学习`）；可在词后加空格和 `:分值` 覆盖该词权重（如 `会话 :6.0`，分值必须与词之间用空白分隔）。流式后端固定使用 `modeling_unit=cjkchar`，并在交给 sherpa 前统一校验文件是否为可读且非空的普通文件；不可读或为空时告警并自动退回 `greedy_search`，避免触发 sherpa 异常退出。有效热词存在时切换为 `modified_beam_search`。热词仅参与本地解码，不上传服务器。

## 行为说明

- **后台异步加载**：首次激活或切换至本地后端时在后台线程加载模型（状态区显示「本地模型加载中...」），不阻塞 Fcitx5 主线程；加载完成后若仍处于语音输入上下文会自动启动识别。
- **断句由插件统一负责**：sherpa-onnx 内置的 endpoint 检测被关闭，语音起止完全由 Silero VAD 决定，避免双重切分。
- **增量输出**：识别过程中每次文本变化都会更新预编辑区，语音结束时提交最终结果。
- **纯 CPU 推理**：固定使用 CPU provider，`NumThreads` 控制线程数，不依赖 GPU。
- **无需重采样**：音频以 16kHz 单声道送入模型，与采集格式一致。

## 编译开关

本地后端由 CMake 选项 `ENABLE_SHERPA_ONNX` 控制，默认 `ON`：

- 存在 `third_party/sherpa-onnx` 子模块时优先内嵌编译（先执行 `git submodule update --init --recursive`），`libsherpa-onnx-c-api.so` 与 `voice-input-model-installer` 随插件安装到同一目录。
- 没有子模块时查找系统库：pkg-config `sherpa-onnx`，或 `SHERPA_ONNX_ROOT` / 系统路径下的 `sherpa-onnx/c-api/c-api.h` 与 `libsherpa-onnx-c-api`。
- 两者都不可用或传 `-DENABLE_SHERPA_ONNX=OFF` 时编译为 stub：后端仍出现在下拉框中，但初始化失败（状态栏提示「语音识别失败」），插件本体正常加载。

## 运行排查

查看日志中 `[voice-input:sherpa_onnx]` 与 `[voice-input]` 前缀的行，确认模型校验状态（`ok` / `not_installed` / `tampered` / `unreadable`）与热词状态。其他通用问题见[常见问题与排查](/guide/troubleshooting)。
