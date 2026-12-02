#!/usr/bin/env bash
# Ubuntu 24.04 LTS bootstrap. 官方仓库无 onnxruntime → download 策略
# （action 下载 upstream release）。
# t64 迁移后的运行时包名（libcurl4t64；libjsoncpp25 为 jsoncpp soname）。
# 24.04 的 fcitx5-config-qt 为 Qt5 → 只装 Qt5 + Fcitx5Qt5WidgetsAddons；
# Qt6 WidgetsAddons 在 24.04 也存在，但装进来会产出无人加载的 qt6/ 插件
# 并拖入 Qt6 运行时依赖。
set -euo pipefail

export DEBIAN_COMMON_DISTRO_NAME="ubuntu-24.04"
export DEBIAN_COMMON_QT_MAJOR=5
export DEBIAN_COMMON_JSONCPP="libjsoncpp25"
export DEBIAN_COMMON_LIBCURL="libcurl4t64"
export DEBIAN_COMMON_T64=1

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/debian-common.sh"
