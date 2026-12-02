<div align="center">

<p align="center">
  <img width="1774" alt="Banner" src="https://github.com/user-attachments/assets/ecd6665e-937a-4e81-8472-bd065dd5261f" />
</p>

# fcitx5-voice-input

<p>
  <a href="https://github.com/devcxl/fcitx5-voice-input/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/devcxl/fcitx5-voice-input/ci.yml?branch=main&logo=github&label=build" alt="Build"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-LGPL%20v3-blue.svg" alt="License"></a>
  <img src="https://img.shields.io/badge/platform-Linux-important" alt="Platform">
  <img src="https://img.shields.io/badge/fcitx5-%3E%3D5.0.21-blueviolet" alt="Fcitx5">
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus" alt="C++20">
</p>

[中文](README.zh-CN.md)

---

</div>

**fcitx5-voice-input** is a Fcitx5 addon for voice input. Captures audio via PulseAudio (or PipeWire fallback), detects speech segments with Silero ONNX VAD, and transcribes via OpenAI-compatible API, DeepSeek ASR, Volcengine Doubao streaming ASR, Mistral Realtime streaming transcription, or fully local sherpa-onnx backends (streaming / X-ASR non-streaming).

## Features

- Voice input (OpenAI Whisper API / compatible services, DeepSeek ASR, Volcengine Doubao streaming ASR, Mistral Realtime streaming, or local sherpa-onnx streaming / X-ASR non-streaming recognition)
- Silero ONNX VAD for automatic speech segmentation (no push-to-talk required)
- Real-time partial transcript update during speech (Volcengine / Mistral Realtime / OpenAI Realtime / local sherpa-onnx streaming backends)
- Fully local operation with the sherpa-onnx backends — audio never leaves the machine, works offline, with built-in controlled model management in `fcitx5-configtool`
- Queue-based pipeline: Audio Capture → VAD → ASR → EventDispatcher → commit
- Graphical configuration via `fcitx5-configtool`
- Focus-aware capture: switching windows pauses recognition immediately while keeping the audio stream; returning to Voice Input resumes without a restart

<p align="center">
  <img width="720" alt="Demo" src="https://github.com/user-attachments/assets/48164962-deba-4328-bf26-70cd258f86a6" />
</p>

## Usage

### 1. Installation

#### [AUR (Arch Linux)](https://aur.archlinux.org/packages/fcitx5-voice-input)

Maintained externally in the AUR:

```bash
yay -S fcitx5-voice-input
# or
paru -S fcitx5-voice-input
# or build manually
git clone https://aur.archlinux.org/fcitx5-voice-input.git
cd fcitx5-voice-input
makepkg -si
```

#### Build from source

See [Build](#build) below.

### 2. Configuration

After installation, open `fcitx5-configtool`, find **Voice Input** in the Input Method list and add it.

Then open the Addon config for **VoiceInput**:

#### Main Config

| Option | Description | Default |
|--------|-------------|---------|
| `ActiveBackend` | ASR backend | `openai` |
| `VADThreshold` | VAD sensitivity (0-100), higher = less sensitive | `20` |
| `SilenceThresholdMs` | Silence duration to end utterance (ms) | `800` |
| `StartFrames` | Consecutive speech frames to trigger onset | `2` |
| `PreRollMs` | Audio before onset to include (ms) | `300` |
| `MinSpeechMs` | Minimum utterance duration (ms) | `300` |
| `MaxSpeechMs` | Maximum utterance duration (ms) | `30000` |

Select your backend from the `ActiveBackend` dropdown, then click the gear button ⚙ to open that backend's config page.

#### OpenAI Backend (sub-config)

| Option | Description | Default |
|--------|-------------|---------|
| `BaseUrl` | API base URL | `https://api.openai.com/v1` |
| `ApiKey` | API Key | **(required)** |
| `Model` | Model name | `whisper-1` |
| `Language` | Output language | `auto` (English/中文) |
| `ApiMode` | API mode: `whisper` (standard Whisper API), `chat` (OpenAI-compatible Chat Completions audio, e.g. DashScope/Xiaomi MiMo) or `realtime` (GPT Realtime streaming transcription) | `whisper` |
| `EnableItn` | Send DashScope-specific `asr_options.enable_itn`; recommended off for Xiaomi MiMo (its API only defines `language`; `true` was also accepted in testing, but relies on undocumented behavior) | `true` |
| `CommitIntervalMs` | Periodic commit interval (ms) in realtime mode; keeps emitting partials for long speech with no pauses | `5000` |
| `LLMEnabled` | LLM post-processing | `false` |
| `LLMModel` | Post-processing LLM model | (empty) |
| `LLMSystemPrompt` | Post-processing system prompt | (empty) |
| `LLMStream` | LLM streaming output | `true` |
| `AutoCommit` | Auto-commit when no LLM | `true` |

Set `ActiveBackend=openai`, click the gear button, and fill in your API Key. Compatible with any OpenAI-format service:

- [OpenAI](https://platform.openai.com/) — `https://api.openai.com/v1`
- [Groq](https://console.groq.com/) — `https://api.groq.com/openai/v1`
- [SiliconFlow](https://cloud.siliconflow.com) — `https://api.siliconflow.com/v1`
- [Xiaomi MiMo](https://mimo.mi.com/docs/zh-CN/api/audio/Speech-Recognition) — `https://api.xiaomimimo.com/v1`
- [Alibaba Cloud DashScope](https://help.aliyun.com/zh/model-studio/qwen-asr-api-reference) — `https://dashscope.aliyuncs.com/compatible-mode/v1`

  **Chat mode (OpenAI-compatible Chat Completions):** DashScope's `qwen3-asr-flash` and Xiaomi MiMo's `mimo-v2.5-asr` are batch endpoints that use the Chat Completions API instead of the standard Whisper API: the addon uploads one WAV segment per utterance and gets the transcript back in a single response (no realtime streaming). Set `ApiMode=chat` for both; for MiMo also set `EnableItn=false` (its `asr_options` only defines `language`; `true` was also accepted in testing, but relies on undocumented behavior).
  ```
  # DashScope
  BaseUrl=https://dashscope.aliyuncs.com/compatible-mode/v1
  ApiKey=your_dashscope_api_key
  Model=qwen3-asr-flash
  ApiMode=chat
  Language=zh
  ```
  ```
  # Xiaomi MiMo
  BaseUrl=https://api.xiaomimimo.com/v1
  ApiKey=your_mimo_api_key
  Model=mimo-v2.5-asr
  ApiMode=chat
  Language=zh
  EnableItn=false
  ```

  **GPT Realtime streaming (optional):** Set `ApiMode=realtime` to transcribe incrementally (partials update the preedit live, final commits on speech end) via the OpenAI Realtime transcription session. With an OpenAI account, use `gpt-live-transcribe` (recommended, true continuous deltas) or `gpt-realtime-whisper` (compatible alternative).
  ```
  BaseUrl=https://api.openai.com/v1
  ApiKey=your_openai_api_key
  Model=gpt-live-transcribe
  ApiMode=realtime
  Language=zh
  ```
  **Note:** Realtime mode requires a WebSocket-capable endpoint, and `gpt-live-transcribe` / `gpt-realtime-whisper` need a paid-tier account (Free is not supported). Audio is sent at 24kHz (the addon automatically upsamples the captured 16kHz).

#### DeepSeek ASR Backend (sub-config)

Set `ActiveBackend=deepseek`, click the gear button to open the DeepSeek config page.

| Option | Description | Default |
|--------|-------------|---------|
| `BaseUrl` | API base URL | `https://api.deepseek.com/v1` |
| `ApiKey` | DeepSeek API Key | **(required)** |
| `AutoCommit` | Auto-commit when no LLM | `true` |

This backend uses DeepSeek's non-streaming ASR API (`POST /v1/tools/asr`): one WAV segment is uploaded per utterance and the transcript comes back in a single response. The API has no language or model parameter — the language is detected automatically. It accepts 16-bit PCM WAV up to 8 MiB / 120 seconds; the addon's `MaxSpeechMs` default (30 s) and maximum (60 s) stay well within both limits. LLM post-processing is configured globally in the OpenAI sub-config (see above) and also applies to this backend.

#### Volcengine Doubao Backend (sub-config)

Set `ActiveBackend=volcengine`, click the gear button to open the Volcengine config page.

| Option | Description | Default |
|--------|-------------|---------|
| `Endpoint` | WebSocket endpoint | `wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_async` |
| `AuthMode` | Auth mode: `api_key` or `app_access_key` | `api_key` |
| `ApiKey` | API Key (new console) | **(required for api_key mode)** |
| `AppKey` | App Key (legacy console) | **(required for app_access_key mode)** |
| `AccessKey` | Access Token (legacy console) | **(required for app_access_key mode)** |
| `ResourceId` | Resource ID | `volc.seedasr.sauc.duration` |
| `ChunkMs` | Audio chunk size per packet (ms) | `200` |
| `EnableITN` | Enable ITN text normalization | `true` |
| `EnablePunc` | Enable punctuation | `true` |
| `EnableDDC` | Enable DDC smoothing | `false` |
| `EnableNonstream` | Enable second-pass recognition | `true` |
| `EndWindowMs` | Server-side end-of-speech window (ms) | `800` |

Volcengine authentication requires a resource purchased from the [Volcengine console](https://console.volcengine.com/). The Resource ID depends on your model and purchase plan:

- Model 2.0 hourly: `volc.seedasr.sauc.duration`
- Model 2.0 concurrency: `volc.seedasr.sauc.concurrent`
- Model 1.0 hourly: `volc.bigasr.sauc.duration`
- Model 1.0 concurrency: `volc.bigasr.sauc.concurrent`

**Troubleshooting:** If recognition fails, check the addon log for `X-Tt-Logid` and provide it to Volcengine support.

#### Mistral Realtime Backend (sub-config)

Set `ActiveBackend=mistral`, click the gear button to open the Mistral config page.

| Option | Description | Default |
|--------|-------------|---------|
| `BaseUrl` | API base URL | `https://api.mistral.ai/v1` |
| `ApiKey` | API Key | **(required)** |
| `Model` | Model name | `voxtral-mini-transcribe-realtime-2602` |
| `CommitIntervalMs` | Periodic commit interval (ms); keeps emitting partials for long speech | `5000` |
| `TargetStreamingDelayMs` | Target streaming delay (ms, 0-1000); higher = waits for more context, so text arrives later but is more accurate; lower = faster but less accurate | `0` |

This backend uses the [Mistral Realtime transcription API](https://docs.mistral.ai/capabilities/transcription/) over WebSocket. Audio is sent as 16kHz PCM directly (no resampling needed). Partial `transcription.text.delta` events update the preedit live; the final `transcription.done` commits on speech end. Connection drops are handled with automatic reconnection keeping the same session.

### 3. How to Use

1. Switch to **Voice Input** IME
2. Start speaking — VAD automatically detects speech and records
3. With **Volcengine**, **Mistral Realtime**, **OpenAI Realtime**, or **Sherpa-ONNX Local Streaming** (`sherpa_onnx`), partial recognition text appears in the preedit area in real-time as you speak
4. Stop speaking (default 800ms silence timeout) — final recognition result is committed
5. Stay in Voice Input mode and continue speaking for consecutive recognition

When you switch windows, the plugin pauses recognition immediately: new audio is discarded and in-flight sessions are cancelled, but the capture stream stays open. Switching back to Voice Input resumes with the same stream. The stream is released only when you explicitly switch to another input method, change the input method group, disable Voice Input, or quit Fcitx5.

## Build

### Dependencies

**Required:**

- `fcitx5` development package — Input method framework (`libfcitx5core-dev` on Debian/Ubuntu, `fcitx5-devel` on Fedora/openSUSE, `fcitx5` on Arch; pkg-config `fcitx5` / `Fcitx5Core`)
- `libpulse-simple` — PulseAudio capture: required build dependency and preferred capture backend
- `jsoncpp` — JSON parsing
- `libcurl` — HTTP/WebSocket client (>= 7.86.0, required for ASR)
- `zlib` — Gzip compression (required for Volcengine backend)
- `openssl` (Crypto) — SHA-256 verification for controlled local models
- `onnxruntime` — Silero VAD ONNX Runtime
- `gettext` — `msgfmt`, compiles `po/` translations (required at configure time)
- `cmake` >= 3.20, a C++20 compiler, `pkg-config`, `git`

**Optional:**

- `libpipewire-0.3` — Native PipeWire capture, used only as fallback when PulseAudio is unavailable. Without its development package the addon is simply built without the PipeWire backend
- `sherpa-onnx` + `libarchive` — Local ASR (`ENABLE_SHERPA_ONNX=ON` by default, built from `third_party/sherpa-onnx` submodule) and the controlled model installer (`voice-input-model-installer`). `-DENABLE_SHERPA_ONNX=OFF` compiles both local backends as stubs
- `Qt5` / `Qt6` (`Widgets`, `DBus`) + `Fcitx5Qt5/6WidgetsAddons` — Model management UI plugin in `fcitx5-configtool` (`ENABLE_MODEL_MANAGER_GUI=ON` by default; pass `-DENABLE_MODEL_MANAGER_GUI=OFF` to build without GUI)

> **Arch Linux:** `sudo pacman -S base-devel cmake git gettext fcitx5 fcitx5-qt qt6-base pulseaudio pipewire jsoncpp curl openssl libarchive onnxruntime-cpu zlib`
>
> **Debian/Ubuntu:** `sudo apt install build-essential cmake git pkg-config gettext fcitx5 libfcitx5core-dev libpulse-dev libpipewire-0.3-dev libjsoncpp-dev libcurl4-openssl-dev libssl-dev libarchive-dev libonnxruntime-dev zlib1g-dev qt6-base-dev libfcitx5-qt6-dev` (on Ubuntu 24.04 / Debian 12 use `qtbase5-dev libfcitx5-qt-dev`, and install ONNX Runtime separately)

Both capture libraries are `dlopen`-ed at runtime, so they never become link-time dependencies of the addon; PulseAudio headers are still required to compile.

### Build Steps

```bash
# Clone and init submodules (Silero VAD model + sherpa-onnx sources)
git clone https://github.com/devcxl/fcitx5-voice-input.git
cd fcitx5-voice-input
git submodule update --init --recursive

# Configure
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr

# Build
cmake --build build -j"$(nproc)"

# Install
sudo cmake --install build --prefix /usr
```

### CMake Options

| Option | Default | Description |
|--------|---------|-------------|
| `BUILD_TESTS` | `OFF` | Build unit and integration tests |
| `ONNXRUNTIME_ROOT` | — | Custom ONNX Runtime install path |
| `ENABLE_SHERPA_ONNX` | `ON` | Local ASR. Built from the `third_party/sherpa-onnx` submodule, else a system library; `OFF` compiles both local backends as stubs |
| `ENABLE_MODEL_MANAGER_GUI` | `ON` | Build the Qt5/Qt6 model management UI plugin for `fcitx5-configtool` (when Sherpa is enabled) |
| `SHERPA_ONNX_ROOT` | — | Custom system sherpa-onnx install path (used when the submodule is absent) |

Audio capture backends are selected automatically by dependency probing — there is no CMake switch to disable one. Skipping the `pipewire-0.3` development package is what builds the addon without native PipeWire capture.


## Notes

- **API Key Security**: API keys are stored in plain text in `~/.config/fcitx5/conf/voiceinput-openai.conf`, `voiceinput-deepseek.conf`, `voiceinput-volcengine.conf` and `voiceinput-mistral.conf`. Ensure proper file permissions
- **Network Required**: OpenAI / DeepSeek / Volcengine / Mistral backends require internet. The built-in local backends — `sherpa_onnx` (streaming) and `sherpa_offline` (X-ASR non-streaming) — run entirely on-device without network access, see [sherpa-onnx.md](docs/guide/providers/sherpa-onnx.md) and [sherpa-offline.md](docs/guide/providers/sherpa-offline.md)
- **Audio Device**: Recording routes are managed by the system audio service (PulseAudio / WirePlumber). The addon does not enumerate, filter or store device IDs: it opens a stream without an explicit source and respects the system default or the per-application preference saved by your audio manager. Manual device selection is not supported yet; make sure the default input is not a playback Monitor source
- **VAD Model**: The Silero VAD model is distributed via git submodule (`third_party/silero-vad/`) and copied to the install directory at build time. Run `git submodule update --init --recursive` before building
- **PipeWire Users**: The PulseAudio backend works fine under pipewire-pulse. Native PipeWire is only used as fallback when PulseAudio is completely unavailable
- **Local ASR**: Implemented (`sherpa_onnx` streaming and `sherpa_offline` X-ASR non-streaming). Models are not shipped with the package; install or import the pinned official release archives via **Manage Local Models** in `fcitx5-configtool` (or `voice-input-model-installer`), verified by SHA-256 and trial-load before activation
- **Window Switching**: Losing focus pauses recognition (new audio is discarded, in-flight sessions are cancelled) while the capture stream stays open; regaining focus reuses the same stream. Switching to another input method, changing the input method group, or quitting Fcitx5 releases it

## Architecture Overview

```
Audio Capture Thread → FrameQueue → VAD Worker → SpeechEventQueue → ASR Dispatcher → AsrSession workers
    → ResultCoordinator (ordering + optional LLM post-processing) → ResultQueue → EventDispatcher → commitString

SpeechEvent types: Begin (speech onset) → Audio (32ms frames, batched to 200ms by Pipeline) → End (silence) / Cancel (too short)
```

Main thread + capture thread + VAD worker + per-session ASR workers, connected by `ThreadSafeQueue`. Every utterance is an `AsrSession` (factory: `AsrEngine::StartSession`); finished sessions are reaped by `SessionReaper` with timeout, and concurrent results are delivered in creation order. See [ARCHITECTURE.md](docs/architecture/index.md) for details.

## License

GNU Lesser General Public License v3.0
