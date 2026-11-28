# Sherpa-ONNX X-ASR 本地非流式后端

sherpa-onnx X-ASR 本地非流式后端（`sherpa_offline`）使用中英混说非流式 zipformer transducer 模型，在本机 CPU 上整句解码：语音不离开计算机，断网可用，无需 API Key。该后端在静音分段后一次性返回最终文本，不提供说话过程中的增量预编辑。配置保存在 `~/.config/fcitx5/conf/voiceinput-sherpa-offline.conf`。

选择此后端：主配置中将 `ActiveBackend` 设为 `sherpa_offline`（界面显示「Sherpa-ONNX X-ASR 本地非流式」），再点击齿轮 ⚙ 配置模型与热词。后端选择与其他全局参数见[配置总览](/guide/configuration)。

## 配置参数项

| 参数项 | 说明 | 默认值 | 描述 |
|---|---|---|---|
| `ModelManager` | 管理本地模型 | — | 打开 Qt 模型管理页，查看安装/加载状态、下载或导入官方模型压缩包（仅在构建时启用 `ENABLE_MODEL_MANAGER_GUI` 时显示） |
| `NumThreads` | CPU 推理线程数 (1-16) | `2` | 线程越多解码越快，CPU 占用也越高 |
| `HotwordsFile` | 热词文件路径 | (空，自动探测) | 留空时自动查找默认热词文件；显式配置但文件不存在或不可读时仅告警并关闭热词，不回退默认位置 |
| `HotwordsScore` | 热词提权分值 (1-10) | `2` | 作为 `hotwords_score` 传给 sherpa-onnx，数值越大热词权重越高（通常 2~4 即可明显生效） |
| `AutoCommit` | 无 LLM 时自动上屏 | `true` | 关闭后识别结果保留在预编辑区（preedit），不自动 commit 上屏 |

## 获取与管理模型

模型不随安装包分发，且只接受内置受控清单固定版本（非流式默认 `offline-x-asr` / `sherpa-onnx-x-asr-zipformer-transducer-zh-en-int8-2026-06-03`，约 130 MiB），在 `Init` 前逐文件校验 SHA-256 与字节数，防止流式/非流式模型串用导致进程异常退出。

在配置页点击**「管理本地模型」**下载或导入官方压缩包，或通过命令行安装：

```bash
# 在线下载并安装非流式 X-ASR 模型
/usr/lib/fcitx5/voice-input-model-installer --model offline-x-asr
# 或导入本地官方压缩包
/usr/lib/fcitx5/voice-input-model-installer --model offline-x-asr --archive /path/to/archive.tar.bz2
```

## 热词与建模单元

`HotwordsFile` 留空时，依次探测：

1. `$XDG_DATA_HOME/fcitx5/voice-input/hotwords.txt`（未设置时为 `~/.local/share/fcitx5/voice-input/hotwords.txt`）
2. `~/.config/fcitx5/hotwords.txt`

热词文件为 UTF-8 纯文本，每行一个热词；可在词后加空格和 `:分值` 覆盖该词权重（如 `深度学习 :3.5`）。非流式后端会根据已校验 `tokens.txt` 的词表形态自动选择编码：

- **裸汉字词表（`cjkchar`）**：直接使用热词文件，`bpe_vocab` 留空。
- **`▁汉字` 前缀词表（X-ASR）**：
  - 将每行汉字逐字拆开、以空格连接，ASCII 英文自动转为大写（对齐 X-ASR 全大写英文词表），保留行尾 `:score`，原子写入 `$XDG_CACHE_HOME/fcitx5/voice-input/hotwords-bpe.txt`；
  - 由已校验的 `tokens.txt` 重写合法分值（给单字符 `▁` 与特殊符号赋负分，正常词表按长度与高频赋正分），原子派生 `$XDG_CACHE_HOME/fcitx5/voice-input/bpe-vocab.txt` 作为 `bpe_vocab`，绝不加载目录中未纳入清单校验的 `bpe.vocab`。

热词文件不可读、为空或派生失败时，插件统一告警并退回 `greedy_search` 继续识别；热词生效时使用 `modified_beam_search` 并应用 `HotwordsScore`。

## 行为说明

- **后台异步加载**：首次激活或热切换时在后台线程完成模型校验与加载（状态区提示「本地模型加载中...」），不阻塞主线程；同一后端重载失败时保留旧模型继续服务。
- **整句解码，无增量**：说话期间音频先缓存在内存，VAD 判定句子结束后一次性解码并提交最终文本；预编辑区不会出现中间结果。
- **断句仍由 Silero VAD 负责**：`SilenceThresholdMs`、`MaxSpeechMs` 等参数决定一句话的边界。
- **纯 CPU 推理**：固定使用 CPU provider，`NumThreads` 控制线程数。
- **取消即丢弃**：句子被取消（如切窗暂停）时，解码前会检查取消标记；已完成的解码结果也会被丢弃，不会上屏。

## 编译开关

两个本地后端共用 CMake 选项 `ENABLE_SHERPA_ONNX`（默认 `ON`）。完整说明见 [流式后端的编译开关](/guide/providers/sherpa-onnx#编译开关)。

## 运行排查

查看日志中 `[voice-input:sherpa_offline]` 与 `[voice-input]` 前缀的行（热词启用时会打印派生路径、编码方式与分值）。其他通用问题见[常见问题与排查](/guide/troubleshooting)。
