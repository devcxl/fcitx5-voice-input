# 快速安装指南

fcitx5-voice-input 支持主流 Linux 发行版，提供 AUR 包（外部维护）、官方 GitHub Release 预编译包以及从源码手动编译安装等多种方式。

---

## 方式一：Arch Linux (AUR)

Arch Linux 及其衍生发行版（如 Manjaro、EndeavourOS）请使用 [AUR 包](https://aur.archlinux.org/packages/fcitx5-voice-input)（在 AUR 单独维护，不随本仓库发布）：

```bash
# 使用 yay 安装
yay -S fcitx5-voice-input

# 或使用 paru 安装
paru -S fcitx5-voice-input
```

也可以通过 `makepkg` 手动构建：

```bash
git clone https://aur.archlinux.org/fcitx5-voice-input.git
cd fcitx5-voice-input
makepkg -si
```

---

## 方式二：预编译安装包 (GitHub Releases)

项目的 CI 会针对下列 6 个发行版构建原生安装包，构建矩阵与实际 Release 资产一致。请前往 [Releases 页面](https://github.com/devcxl/fcitx5-voice-input/releases) 下载对应系统的最新版本安装包。

| 发行版 | 包格式 | 产物标识 |
|---|---|---|
| Ubuntu 24.04 | `.deb` | `ubuntu-24.04` |
| Ubuntu 26.04 | `.deb` | `ubuntu-26.04` |
| Debian 12 | `.deb` | `debian-12` |
| Debian 13 | `.deb` | `debian-13` |
| Fedora 44 | `.rpm` | `fedora-44` |
| openSUSE Tumbleweed | `.rpm` | `opensuse-tumbleweed` |

### 1. Ubuntu / Debian (`.deb`)

当前提供 Ubuntu 24.04、Ubuntu 26.04、Debian 12、Debian 13 的构建产物：

```bash
# 下载对应的 .deb 包后执行安装（文件名含发行版标识，如 fcitx5-voice-input_0.8.0_amd64_ubuntu-24.04.deb）
sudo apt install ./fcitx5-voice-input_*_amd64_*.deb
```

> **Ubuntu 24.04 / Debian 12 运行时提示**：这两个发行版的官方仓库不含 `onnxruntime` 包，因此对应的 Release `.deb` 无法声明 `libonnxruntime` 依赖，也未随包携带该共享库。安装完 `.deb` 后需自行安装 **ONNX Runtime 1.28.0**（linux-x64，如从官方 NuGet 包 `Microsoft.ML.OnnxRuntime` 1.28.0 提取 `libonnxruntime.so`，放入 `/usr/local/lib/` 并建立 `libonnxruntime.so.1` 软链后执行 `sudo ldconfig`），否则 Fcitx5 无法加载 `voice-input-addon.so`。Ubuntu 26.04 与 Debian 13 的 `.deb` 已通过 `dpkg-shlibdeps` 自动声明系统 `libonnxruntime` 依赖，无需手动操作。

### 2. Fedora 44 (`.rpm`)

当前只构建 Fedora 44 的产物：

```bash
# 下载对应的 .rpm 包后执行安装（文件名为 fcitx5-voice-input-<version>-1.x86_64_fedora-44.rpm）
sudo dnf install ./fcitx5-voice-input-*.x86_64_*.rpm
```

### 3. openSUSE Tumbleweed (`.rpm`)

当前只构建 openSUSE Tumbleweed 的产物：

```bash
sudo zypper install ./fcitx5-voice-input-*.x86_64_*.rpm
```

> **其他版本**：Ubuntu 22.04、Debian 11、Fedora 40–43、openSUSE Leap 等未经 CI 构建与验证，Releases 中没有对应产物。请参考下方「方式三：源码手动编译安装」，或使用 [AUR 包](https://aur.archlinux.org/packages/fcitx5-voice-input)。

---

## 方式三：源码手动编译安装

当您的发行版未提供预编译包，或者您需要对插件进行开发和调试时，可选择从源码编译。

### 1. 安装编译依赖

fcitx5-voice-input 依赖 Fcitx5 核心开发包、JSON 解析库、curl、zlib、OpenSSL（Crypto）、ONNX Runtime、gettext（`msgfmt`），以及 PulseAudio 采集基线 `libpulse`；PipeWire（`libpipewire-0.3`）为可选，仅提供 PulseAudio 不可用时的直连回退。启用本地 Sherpa 后端与模型管理界面时，另需 `libarchive` 与对应版本的 Qt / Fcitx5 Qt WidgetsAddons。

::: code-group

```bash [Arch Linux]
sudo pacman -S --needed \
    base-devel cmake git extra-cmake-modules gettext \
    fcitx5 fcitx5-configtool fcitx5-qt qt6-base \
    jsoncpp curl zlib openssl libarchive \
    pulseaudio pipewire onnxruntime-cpu
```

```bash [Ubuntu / Debian]
sudo apt update
sudo apt install -y \
    build-essential cmake git extra-cmake-modules gettext \
    fcitx5 fcitx5-modules-dev libfcitx5core-dev fcitx5-config-qt \
    libjsoncpp-dev libcurl4-openssl-dev zlib1g-dev libssl-dev libarchive-dev \
    libpulse-dev libpipewire-0.3-dev libonnxruntime-dev \
    qt6-base-dev libfcitx5-qt6-dev
# 注：Ubuntu 24.04 / Debian 12 请换用 qtbase5-dev libfcitx5-qt-dev，并另行准备 ONNX Runtime
```

```bash [Fedora]
sudo dnf install -y \
    gcc-c++ cmake git extra-cmake-modules gettext \
    fcitx5-devel fcitx5-configtool fcitx5-qt-devel qt6-qtbase-devel \
    jsoncpp-devel libcurl-devel zlib-devel openssl-devel libarchive-devel \
    pulseaudio-libs-devel pipewire-devel onnxruntime-devel
```

```bash [openSUSE]
sudo zypper install -y \
    gcc-c++ cmake git extra-cmake-modules gettext-runtime \
    fcitx5-devel fcitx5-configtool fcitx5-qt-devel qt6-base-devel \
    jsoncpp-devel libcurl-devel zlib-devel libopenssl-devel libarchive-devel \
    libpulse-devel pipewire-devel onnxruntime-devel
```

:::

> **说明**：`libpulse` 是**必需编译依赖**（PulseAudio 是基线采集后端，同时兼容现代 PipeWire 桌面的 pipewire-pulse 服务）；`libpipewire-0.3` 为可选，仅提供 PulseAudio 不可用时的直连回退。两个库在运行时均采用 `dlopen` 延迟加载设计，不形成链接期硬依赖；未安装 PipeWire 开发包时只是不编入 PipeWire 直连后端，构建仍可完成（CI 的 `build-no-pipewire` job 即验证该路径）。
>
> **本地模型**：addon 还需要 OpenSSL Crypto（模型文件 SHA-256 校验）。构建模型安装器与管理界面另需 libarchive、Qt 5/6 Widgets/DBus 与对应版本的 Fcitx5 Qt WidgetsAddons；不装 Qt 开发文件时可用 `-DENABLE_MODEL_MANAGER_GUI=OFF` 关闭管理界面。当 Sherpa 可用（`ENABLE_SHERPA_ONNX=ON` 且找到 sherpa-onnx）时，安装器仍会构建并需要 libarchive。

---

### 2. 获取源码与初始化子模块

插件的 VAD 模块依赖 Silero ONNX 模型，本地 ASR 依赖 sherpa-onnx 源码，二者均通过 Git Submodule 进行管理：

```bash
# 克隆仓库
git clone https://github.com/devcxl/fcitx5-voice-input.git
cd fcitx5-voice-input

# 初始化子模块（Silero VAD 模型 + sherpa-onnx 源码，必需步骤）
git submodule update --init --recursive
```

---

### 3. CMake 配置与编译

```bash
# 生成构建配置
cmake -B build \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_TESTS=OFF

# 开始编译
cmake --build build -j"$(nproc)"
```

#### CMake 常用编译选项

| 选项名 | 默认值 | 描述说明 |
|---|---|---|
| `CMAKE_BUILD_TYPE` | `Release` | 构建类型（`Release` / `Debug` / `RelWithDebInfo`） |
| `CMAKE_INSTALL_PREFIX` | `/usr` | 安装前缀（Fcitx5 插件通常要求安装至 `/usr`） |
| `BUILD_TESTS` | `OFF` | 是否编译测试用例 |
| `ENABLE_SHERPA_ONNX` | `ON` | 编译本地 Sherpa 后端（优先内嵌 `third_party/sherpa-onnx` 子模块，其次系统库；`OFF` 时两个本地后端编译为 stub）；找到 sherpa-onnx 时同时构建模型安装器 |
| `ENABLE_MODEL_MANAGER_GUI` | `ON` | 编译 Qt5/Qt6 模型管理插件；关闭后不显示「管理本地模型」入口 |
| `ONNXRUNTIME_ROOT` | (系统路径) | 手动指定自定义 ONNX Runtime 安装目录 |
| `SHERPA_ONNX_ROOT` | (自动探测) | 手动指定系统 sherpa-onnx 安装目录（子模块缺失时使用） |

> **说明**：音频捕获后端由依赖探测自动决定，不提供 CMake 开关（`HAVE_PULSEAUDIO` / `HAVE_PIPEWIRE` 只是编译宏）。不安装 `pipewire-0.3` 开发包即不会编入 PipeWire 直连后端。

---

### 4. 安装到系统

```bash
sudo cmake --install build --prefix /usr
```

---

## 安装后生效

完成安装后，需要重启 Fcitx5 进程使新注册的插件模块生效：

```bash
# 重新加载并重启 fcitx5
fcitx5 -r -d
```

接下来可参考 [入门指南](/guide/getting-started) 在 `fcitx5-configtool` 中启用并配置 **Voice Input** 输入法。
