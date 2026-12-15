#!/usr/bin/env bash
# Linux 上编译 piGui 需要的系统依赖（Debian / Ubuntu）。
#   sudo bash tools/deps_linux.sh
#
# 为什么是这一串：
#   cmake ninja-build pkg-config git   构建工具链（Ninja 是 CI 用的生成器）
#   libgl1-mesa-dev libgles2-mesa-dev  AWTK 的 GL3 / OpenGL ES 后端（pkg-config: gl / glesv2）
#   libx11-dev ...                     AWTK 自带 SDL2 的 X11 驱动编译期必需；
#                                      另外 piGui 自己用 Xlib 探 DPI / OpenGL（src/util.c）
#   libgtk-3-dev                       不是可选：本仓 AWTK 分支给 SDL 的 X11 驱动加了
#                                      X11_GetWindowDpiRatio（#include <gtk/gtk.h>），
#                                      AWTK 的 cmake/third_party_libs.cmake 在 Linux 上
#                                      pkg_check_modules(... REQUIRED gtk+-3.0)，少了直接配不过。
#   libasound2-dev libpulse-dev        AWTK 音频（可选，但缺了配置会绕路）
#   libdbus-1-dev libudev-dev          SDL2 在 Linux 上的依赖
#   libwayland-dev libxkbcommon-dev    SDL2 的 Wayland 驱动
set -euo pipefail

PKGS=(
  cmake ninja-build pkg-config git
  libgl1-mesa-dev libgles2-mesa-dev
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev
  libxss-dev libxinerama-dev libwayland-dev libxkbcommon-dev
  libasound2-dev libpulse-dev libdbus-1-dev libudev-dev
  libgtk-3-dev
)
# 只想无显示器跑一下界面（CI 的 smoke test）时再加：
PKGS_SMOKE=(xvfb libgl1-mesa-dri)

SUDO=
if [ "$(id -u)" -ne 0 ]; then SUDO=sudo; fi

$SUDO apt-get update
$SUDO apt-get install -y "${PKGS[@]}"

if [ "${WITH_SMOKE:-0}" = "1" ]; then
  $SUDO apt-get install -y "${PKGS_SMOKE[@]}"
fi

echo
echo "装完再检查一遍（都不该是 MISSING）："
for p in "${PKGS[@]}"; do
  printf "  %-22s %s\n" "$p" "$(dpkg-query -W -f='\${Version}' "$p" 2>/dev/null || echo MISSING)"
done
echo
pkg-config --modversion gtk+-3.0 gl x11 || echo "pkg-config 还找不到 gtk+-3.0 / gl / x11 -> 依赖没装齐"
