#!/usr/bin/env bash
# Ubuntu 26.04 LTS bootstrap. onnxruntime 首次进入 Ubuntu 官方仓库（1.23.2），
# 走 system 策略并开启 dpkg-shlibdeps 自动计算运行时依赖。
# jsoncpp soname 升至 26（libjsoncpp26，不同于 24.04 的 libjsoncpp25）。
# 其 fcitx5-config-qt 为 Qt6 → 只装 Qt6 + Fcitx5Qt6WidgetsAddons。
set -euo pipefail

export DEBIAN_COMMON_DISTRO_NAME="ubuntu-26.04"
export DEBIAN_COMMON_QT_MAJOR=6
export DEBIAN_COMMON_JSONCPP="libjsoncpp26"
export DEBIAN_COMMON_LIBCURL="libcurl4t64"
export DEBIAN_COMMON_T64=1

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/debian-common.sh"
