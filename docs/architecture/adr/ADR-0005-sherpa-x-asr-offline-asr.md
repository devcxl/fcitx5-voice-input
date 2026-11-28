# ADR-0005：sherpa-onnx 离线后端支持 X-ASR 非流式模型

> 状态：已实现（PoC 已通过；代码见 `sherpa_offline_asr.{h,cpp}`）
> 日期：2026-09-02
> 决策方：@architect
> 关联：调研报告 `docs/architecture/reviews/2026-09-02-sherpa-x-asr-offline-research.md`；sherpa-onnx PR #3656/#3662；`docs/architecture/v4-asr-session-model.md`、`docs/architecture/runtime-call-sequence.md`

## 背景

用户要求本地运行 X-ASR zipformer transducer 离线模型（`sherpa-onnx-x-asr-zipformer-transducer-zh-en-int8-2026-06-03.tar.bz2`，~170MB，int8）。现有代码仅有 sherpa-onnx **流式**（OnlineRecognizer）后端，接口与离线模型不匹配。目标：零新依赖、保留现有云/流式后端，为隐私敏感或无网环境提供本地 ASR。

## 决策

### D1：X-ASR 包为非流式模型，现有 OnlineRecognizer 无法直接加载
- 证据：sherpa-onnx PR #3656 标题明确 "non-streaming zipformer transducer"；官方 `test_onnx.py` 为整段音频一次性 encoder + 逐帧 joiner/decoder 的离线解码流程。
- 现有 `sherpa_onnx_asr.cpp` 使用 `SherpaOnnxCreateOnlineRecognizer` + `AcceptWaveform`，**不兼容**该模型。
- 结论：必须走 sherpa-onnx **OfflineRecognizer** 接口。

### D2：新增独立离线后端文件，不改写现有流式实现
- 新建 `src/addon/asr/sherpa_offline_asr.cpp/.h`，包含：
  - `SherpaOfflineRecognizerHolder`：共享持有 `SherpaOnnxOfflineRecognizer`，仿现有 holder 生命周期（防热重载 UAF）。不加锁：每次解码使用独立 stream，recognizer 只读，onnxruntime session 线程安全。
  - `SherpaOfflineAsrSession`：`FeedAudio` 缓冲 PCM；`StartWorker()` 起等待线程，`End()` 唤醒后一次性 `AcceptWaveformOffline` → `DecodeOfflineStream` → `GetOfflineStreamResult` → 回调 `(text, isFinal=true)`。
  - `SherpaOfflineAsrEngine`：`Name()="sherpa_offline"`。
- 理由：与 RealtimeAsrEngine 先例一致（ADR-2026-08-07 D3，SRP）；现有流式 zipformer 在线模型（download-model.sh 的 xlarge）继续可用。

### D3：非流式模型配置与热词 bpe_vocab 规则
- `SherpaOnnxOfflineRecognizerConfig.model_config`：
  - `transducer.{encoder,decoder,joiner}` 指向 X-ASR 三件套。
  - `tokens` = tokens.txt。
  - `modeling_unit` 与 `bpe_vocab`：
    - 无热词时保持默认 `modeling_unit="cjkchar"`、`bpe_vocab` 留空、`decoding_method="greedy_search"`。
    - 启用热词时按已校验的 `tokens.txt` 形态决定编码：裸汉字词表用 `cjkchar`（`bpe_vocab` 留空）；X-ASR 这类只有 `▁汉字` 的词表用 `bpe`，把热词逐字拆开并大写化英文（见 `sherpa_paths.cpp`），并由已校验的 `tokens.txt` 在用户缓存目录派生带合法分值的 `bpe-vocab.txt`（`PrepareSherpaBpeVocab`：给单 `▁` 及特殊符号赋负分，防止 `tokens.txt` 中 `▁` 的正整数 ID `4997` 在 `Ssentencepiece` DP 中截胡 `▁汉字` 导致全部退化为 `<unk>`）。
    - **严禁**把 `bpe.model`（sentencepiece 二进制 proto）或原始 `tokens.txt` 直接传给 `bpe_vocab`；同时也绝不加载目录中未纳入清单校验的 `bpe.vocab`。派生失败时优雅退回 `greedy_search`。
  - `num_threads`/`provider="cpu"` 沿用现有配置。
  - `decoding_method`：无热词 `greedy_search`，有热词 `modified_beam_search`。
  - `enable_endpoint` 概念不存在于非流式；断句仍由 Pipeline VAD 主导。
- 热词探测与编码逻辑抽到 `src/addon/asr/utils/sherpa_paths.{h,cpp}`，与流式后端共用。

### D4：配置层新增非流式后端开关
- `voiceinput-config.h` 后端枚举新增 `sherpa_offline`（与现有后端平级），UI 展示文案为「Sherpa-ONNX X-ASR 本地非流式」（`Sherpa-ONNX X-ASR (Local Non-streaming)`）。
- `engine_backend.cpp::CreateAsrEngine` 增加对应分支；模型路径不再由 `ModelDir` 手填，改由内置受控清单与模型管理页统一管理（仅保留 `numThreads`/`hotwords*`/`autoCommit` 配置项）。

### D5：CMake 与依赖零改动
- 本地 submodule（34eba5a，上游 master）已含离线 zipformer2 transducer 编译单元与 C API；`HAVE_SHERPA_ONNX` 编译定义已覆盖。
- 仅需确认 target 源文件收集方式（glob 或显式列表），新增 .cpp 纳入编译。

### D6：交互语义 = 整句出结果（无增量 preedit）
- 离线后端仅产生 `isFinal=true` 回调（ResultCoordinator 已支持，partial 为可选增强）。
- 期望管理：VAD 静音切分 → 整句提交 → 全文上屏；不承诺流式增量。
- 若未来有增量需求，优先评估流式 X-ASR 包（sherpa-onnx-x-asr-streaming-*，2026-06 已发布）而非改造离线后端。

### D7：下载脚本补充 X-ASR 选项
- `scripts/download-model.sh` 增加第二个模型选项（X-ASR int8，默认目录不变），便于用户一键获取。

## 后果

**正面**：本地零依赖 ASR；隐私（语音不出机）；无 API 费用；现有后端不受影响。
**负面**：无增量 preedit（交互回退）；CPU 解码延迟高于流式；模型 ~170MB 磁盘占用。
**风险与缓解**：
- CPU 延迟过高 → PoC 实测，必要时限制单句时长。
- BPE 配置错误 → Init 校验 + 测试音频回归。
- 取消不可中断 → 解码前检查 cancelled；解码完成后发现取消则丢弃结果。

## 待办（实施前置）
- [x] PoC：本地 onnxruntime 跑官方 test_onnx.py + sherpa 离线 demo，验证解码与延迟（调研报告 §7）—— **已通过**：RTF≈0.04，热词 bpe_vocab 格式限制已记录。
- [x] 确认 CMake 源文件收集方式（ADDON_SOURCES 显式列表，需手动加新 .cpp）。
- [ ] 实施 D2~D7 后补测试音频回归（中英混说、热词）。

## 相关文档
- 调研报告：`docs/architecture/reviews/2026-09-02-sherpa-x-asr-offline-research.md`
- 会话模型：`docs/architecture/v4-asr-session-model.md`
- 历史 ADR：`docs/architecture/adr/ADR-0001-gpt-realtime-asr.md`（D3 独立引擎先例）
