<div align="center">

<p align="center">
  <img width="1774" alt="Banner" src="https://github.com/user-attachments/assets/d3fe33eb-6c91-4000-925b-99eb83a498a7" />
</p>

# fcitx5-voice-input

<p>
  <a href="https://github.com/devcxl/fcitx5-voice-input/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/devcxl/fcitx5-voice-input/ci.yml?branch=main&logo=github&label=build" alt="Build"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-LGPL%20v3-blue.svg" alt="License"></a>
  <img src="https://img.shields.io/badge/platform-Linux-important" alt="Platform">
  <img src="https://img.shields.io/badge/fcitx5-%3E%3D5.0.21-blueviolet" alt="Fcitx5">
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus" alt="C++20">
</p>

[English](README.md) | **中文**

---

</div>

**fcitx5-voice-input** 是一个 Linux 上的 Fcitx5 语音输入插件：通过 PulseAudio（或 PipeWire fallback）捕获音频，使用 Silero ONNX VAD 自动分段，并支持云端或完全本地的 ASR 后端进行识别，无需手动按键。

## 文档

📖 **完整文档：** <https://devcxl.github.io/fcitx5-voice-input/>

- [入门指南](https://devcxl.github.io/fcitx5-voice-input/guide/getting-started.html)——安装、添加输入法、首次听写
- [安装指南](https://devcxl.github.io/fcitx5-voice-input/guide/installation.html)——AUR、预编译 DEB/RPM、源码编译
- [配置指南](https://devcxl.github.io/fcitx5-voice-input/guide/configuration.html)与 [ASR 后端配置](https://devcxl.github.io/fcitx5-voice-input/guide/providers/openai.html)——参数说明、API Key、各后端用法
- [常见问题与排查](https://devcxl.github.io/fcitx5-voice-input/guide/troubleshooting.html)
- [系统架构](https://devcxl.github.io/fcitx5-voice-input/architecture/)、[开发指南](https://devcxl.github.io/fcitx5-voice-input/development/guide.html)、[路线图](https://devcxl.github.io/fcitx5-voice-input/roadmap.html)

## 功能

- 语音输入：支持 OpenAI 兼容 API、DeepSeek ASR、火山引擎豆包流式 ASR、Mistral Realtime，以及完全本地的 sherpa-onnx 后端（流式 / X-ASR 非流式）
- Silero ONNX VAD 自动检测说话起止并分段
- 流式后端支持实时增量候选（火山引擎 / Mistral Realtime / OpenAI Realtime / 本地 sherpa-onnx 流式）
- 完全本地离线识别：音频不出本机、断网可用，内置受控模型管理与本地热词提权
- 切窗即暂停识别、保留录音流：失焦停止识别但保持音频流，回焦复用同一条流继续输入
- 通过 `fcitx5-configtool` 图形化配置

<p align="center">
  <img width="720" alt="演示" src="https://github.com/user-attachments/assets/48164962-deba-4328-bf26-70cd258f86a6" />
</p>

## 快速开始

1. **安装**——使用 [AUR 包](https://aur.archlinux.org/packages/fcitx5-voice-input)、从 [Releases](https://github.com/devcxl/fcitx5-voice-input/releases) 下载预编译 DEB/RPM，或[从源码编译](https://devcxl.github.io/fcitx5-voice-input/guide/installation.html)。
2. **添加输入法**——打开 `fcitx5-configtool`，找到 **Voice Input** 并添加到输入法列表。
3. **选择后端**——打开 **VoiceInput** 插件设置，选择 ASR 后端；详见[配置指南](https://devcxl.github.io/fcitx5-voice-input/guide/configuration.html)。
4. **开始听写**——切换到 Voice Input 并说话。VAD 自动分段，短暂静音后最终文本自动上屏。

## 源码构建

```bash
# 克隆并初始化子模块（Silero VAD 模型 + sherpa-onnx 源码）
git clone https://github.com/devcxl/fcitx5-voice-input.git
cd fcitx5-voice-input
git submodule update --init --recursive

# 配置、编译、安装
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build -j"$(nproc)"
sudo cmake --install build --prefix /usr
```

依赖、CMake 选项与各发行版说明见[安装指南](https://devcxl.github.io/fcitx5-voice-input/guide/installation.html)；开发环境见[开发指南](https://devcxl.github.io/fcitx5-voice-input/development/guide.html)。

## 许可证

GNU Lesser General Public License v3.0
