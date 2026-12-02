#!/usr/bin/env bash
# Debian 13 (trixie) bootstrap. 仓库自带 onnxruntime 1.21.0 → system 策略。
# trixie 已经历 t64 迁移；jsoncpp soname 升至 26（libjsoncpp26，不同于 bookworm）。
# 其 fcitx5-config-qt 为 Qt6。
set -euo pipefail

export DEBIAN_COMMON_DISTRO_NAME="debian-13"
export DEBIAN_COMMON_QT_MAJOR=6
export DEBIAN_COMMON_JSONCPP="libjsoncpp26"
export DEBIAN_COMMON_LIBCURL="libcurl4t64"
export DEBIAN_COMMON_T64=1

source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/debian-common.sh"
