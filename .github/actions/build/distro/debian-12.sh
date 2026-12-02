#!/usr/bin/env bash
# Debian 12 (bookworm) bootstrap. 仓库无 onnxruntime → download 策略。
# 注意：bookworm 未经历 t64 迁移，curl 运行时包名为 libcurl4。
# 其 fcitx5-config-qt 为 Qt5；bookworm 的 libfcitx5-qt6-dev 不含
# Fcitx5Qt6WidgetsAddons（无 CMake config 与 .so），因此本发行版只能构建 Qt5 变体。
set -euo pipefail

export DEBIAN_COMMON_DISTRO_NAME="debian-12"
export DEBIAN_COMMON_QT_MAJOR=5
export DEBIAN_COMMON_JSONCPP="libjsoncpp25"
export DEBIAN_COMMON_LIBCURL="libcurl4"
export DEBIAN_COMMON_T64=0

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/debian-common.sh"
