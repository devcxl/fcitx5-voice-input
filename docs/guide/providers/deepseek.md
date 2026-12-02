# DeepSeek ASR 后端

DeepSeek ASR 提供整段音频转写：一次请求发送完整音频，返回完整转写文本，不支持流式识别。语种由服务端自动识别（无语言参数）。配置保存在 `~/.config/fcitx5/conf/voiceinput-deepseek.conf`。

选择此后端：主配置中 `ActiveBackend=deepseek`。后端选择与其他全局参数见[配置总览](/guide/configuration)。

## 配置参数项

| 参数项 | 说明 | 默认值 |
|---|---|---|
| `BaseUrl` | 接口基础地址 | `https://api.deepseek.com/v1` |
| `ApiKey` | DeepSeek API 密钥 | (空，必填) |
| `AutoCommit` | 无 LLM 时自动上屏 | `true` |

请求端点为 `POST {BaseUrl}/tools/asr`，使用 `multipart/form-data` 的 `file` 字段上传 16-bit PCM WAV。addon 按 VAD 分段，每段静音结束后整段上传一次。

## 服务端限制

| 项目 | 限制 |
|---|---|
| 音频格式 | 16-bit PCM WAV 或 Ogg Opus（按内容判断）；addon 固定发送 WAV |
| 采样率 | 8000 / 16000 / 22050 / 24000 / 32000 / 44100 / 48000 Hz；addon 固定发送 16kHz |
| 声道 | 单声道或双声道（双声道只识别左声道）；addon 固定发送单声道 |
| 文件大小 | 最大 8 MiB，上传需在 10 分钟内完成 |
| 音频时长 | 最长 120 秒 |
| 并发 | 每账号最多 50 个同时请求；addon 最多 3 个活跃会话，不会触达 |

addon 的 `MaxSpeechMs` 默认 30 秒、上限 60 秒，对应 WAV 约 1.9 MiB，均在限制内。

## 错误码

| HTTP 状态码 | 原因 |
|---|---|
| `400` | 音频不是 16-bit PCM WAV / Ogg Opus，或缺少 `file` 字段 |
| `408` | 上传未在 10 分钟内完成 |
| `413` | 文件大于 8 MiB |
| `429` | 账号同时进行的请求数超过上限 |
| `503` | 服务繁忙，请稍后重试 |
| `504` | 识别超时 |

请求失败时该段以「语音识别失败」结束，继续监听下一段；日志记录 HTTP 状态码，不打印音频或转写内容。addon 不对 `429`/`503` 自动重试，避免放大账号并发压力。

## LLM 后处理

LLM 后处理是全局能力，配置位于 OpenAI 子配置（见[配置总览](/guide/configuration#llm-智能后处理配置)），启用后对所有 ASR 后端生效，包括 DeepSeek。
