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

**fcitx5-voice-input** is a Fcitx5 addon for voice input on Linux. It captures audio via PulseAudio (or PipeWire fallback), segments speech with Silero ONNX VAD, and transcribes through cloud or fully local ASR backends — no push-to-talk required.

## Documentation

📖 **Full documentation:** <https://devcxl.github.io/fcitx5-voice-input/>

- [Getting started](https://devcxl.github.io/fcitx5-voice-input/guide/getting-started.html) — install, add the input method, first dictation
- [Installation](https://devcxl.github.io/fcitx5-voice-input/guide/installation.html) — AUR, prebuilt DEB/RPM, build from source
- [Configuration](https://devcxl.github.io/fcitx5-voice-input/guide/configuration.html) and [ASR providers](https://devcxl.github.io/fcitx5-voice-input/guide/providers/openai.html) — options, API keys, per-backend setup
- [FAQ & troubleshooting](https://devcxl.github.io/fcitx5-voice-input/guide/troubleshooting.html)
- [Architecture](https://devcxl.github.io/fcitx5-voice-input/architecture/), [development guide](https://devcxl.github.io/fcitx5-voice-input/development/guide.html), [roadmap](https://devcxl.github.io/fcitx5-voice-input/roadmap.html)

## Features

- Voice input via OpenAI-compatible APIs, DeepSeek ASR, Volcengine Doubao streaming ASR, Mistral Realtime, or fully local sherpa-onnx backends (streaming / X-ASR non-streaming)
- Silero ONNX VAD for automatic speech segmentation
- Real-time partial transcripts with streaming backends (Volcengine / Mistral Realtime / OpenAI Realtime / local sherpa-onnx streaming)
- Fully local operation with sherpa-onnx — audio never leaves the machine, works offline, with controlled model management in `fcitx5-configtool`
- Focus-aware capture: switching windows pauses recognition but keeps the audio stream; returning resumes without a restart
- Graphical configuration via `fcitx5-configtool`

<p align="center">
  <img width="720" alt="Demo" src="https://github.com/user-attachments/assets/48164962-deba-4328-bf26-70cd258f86a6" />
</p>

## Quick Start

1. **Install** — use the [AUR package](https://aur.archlinux.org/packages/fcitx5-voice-input), a prebuilt DEB/RPM from [Releases](https://github.com/devcxl/fcitx5-voice-input/releases), or [build from source](https://devcxl.github.io/fcitx5-voice-input/guide/installation.html).
2. **Add the input method** — open `fcitx5-configtool`, find **Voice Input** and add it.
3. **Choose a backend** — open the **VoiceInput** addon settings and select an ASR backend; see the [configuration guide](https://devcxl.github.io/fcitx5-voice-input/guide/configuration.html).
4. **Dictate** — switch to Voice Input and start speaking. VAD segments automatically; the final text is committed after a short silence.

## Build from Source

```bash
# Clone and init submodules (Silero VAD model + sherpa-onnx sources)
git clone https://github.com/devcxl/fcitx5-voice-input.git
cd fcitx5-voice-input
git submodule update --init --recursive

# Configure, build, install
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build -j"$(nproc)"
sudo cmake --install build --prefix /usr
```

Dependencies, CMake options and per-distro notes are documented in the [installation guide](https://devcxl.github.io/fcitx5-voice-input/guide/installation.html). Development setup is in the [development guide](https://devcxl.github.io/fcitx5-voice-input/development/guide.html).

## License

GNU Lesser General Public License v3.0
