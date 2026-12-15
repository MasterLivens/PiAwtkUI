#!/usr/bin/env bash
# 没有 sudo 时的备选方案：把 -dev 包下载到用户目录里解压，构建时指过去。
#   bash tools/deps_linux_nosudo.sh            # 建 / 补全 ~/.local/pigui-sysroot
#   source ~/.local/pigui-sysroot/env.sh       # 构建前 source 一次
#
# 原理：apt-get download 只要包索引（不需要 root），dpkg-deb -x 解压到 sysroot。
# 头文件 / .pc 都在 sysroot 里；sysroot 里那些断掉的 libX.so 符号链接会被改指到
# 系统里已装的运行时库（/usr/lib/x86_64-linux-gnu/libX.so.N），所以链接能过、
# 运行时也用系统的库。能 sudo 就别用这个，直接 tools/deps_linux.sh。
set -euo pipefail

SYS="${SYS:-$HOME/.local/pigui-sysroot}"
ARCH=$(dpkg --print-architecture)
LIBDIR="$SYS/usr/lib/$ARCH"

PKGS=(
  libgl1-mesa-dev libgles2-mesa-dev libgl-dev libglvnd-dev
  libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev
  libxss-dev libxinerama-dev libwayland-dev libxkbcommon-dev
  libasound2-dev libpulse-dev libdbus-1-dev libudev-dev
  libgtk-3-dev libgdk-pixbuf-2.0-dev libpango1.0-dev libcairo2-dev
  libdrm-dev libegl-dev libglx-dev libopengl-dev
)

mkdir -p "$SYS" "$LIBDIR" "$SYS/usr/share"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

echo "== 下载并解压到 $SYS（已装的跳过解压结果，重复跑无害）=="
for p in "${PKGS[@]}"; do
  if ! apt-cache madison "$p" >/dev/null 2>&1; then
    echo "  跳过（源里没有这个包）：$p"; continue
  fi
  if ! (cd "$TMP" && apt-get download "$p" >/dev/null 2>&1); then
    echo "  下载失败：$p"; continue
  fi
  for deb in "$TMP"/*.deb; do
    dpkg-deb -x "$deb" "$SYS"
  done
  rm -f "$TMP"/*.deb
  echo "  ok: $p"
done

# -dev 包里的 libX.so -> libX.so.N 是相对链接，sysroot 里没有运行时库就是断链；
# 改指到系统里已装的同名运行时库。
echo "== 修复断掉的 .so 符号链接 =="
fixed=0; broken=""
find "$SYS/usr/lib" -type l ! -exec test -e {} \; -print | while read -r l; do
  t=$(basename "$(readlink "$l")")
  if [ -e "/usr/lib/$ARCH/$t" ]; then
    ln -sfn "/usr/lib/$ARCH/$t" "$l"
  else
    echo "  仍然断链（系统里没这个运行时库）：$l -> $t"
  fi
done

cat > "$SYS/env.sh" <<EOF
# Linux 构建环境：系统里只有运行时库、没有 -dev 包（也不能 sudo），
# 所以把 apt-get download 下来的 dev 包解压到这个 sysroot，构建时指向它。
SYS=$SYS
export PKG_CONFIG_PATH="\$SYS/usr/lib/$ARCH/pkgconfig:\$SYS/usr/share/pkgconfig:\$SYS/usr/lib/pkgconfig"
export PKG_CONFIG_SYSROOT_DIR="\$SYS"
export SYSROOT_CPP="\$SYS/usr/include -I\$SYS/usr/include/$ARCH"
export CFLAGS="-I\$SYS/usr/include -I\$SYS/usr/include/$ARCH"
export CPPFLAGS="\$CFLAGS"
export CXXFLAGS="\$CFLAGS"
export LDFLAGS="-L\$SYS/usr/lib/$ARCH"
export CMAKE_INCLUDE_PATH="\$SYS/usr/include:\$SYS/usr/include/$ARCH"
export CMAKE_LIBRARY_PATH="\$SYS/usr/lib/$ARCH"
export CMAKE_PREFIX_PATH="\$SYS/usr"
EOF

echo
echo "完成。构建前：source $SYS/env.sh"
echo "自检：PKG_CONFIG_PATH 里应能看到 gtk+-3.0.pc / gl.pc / x11.pc"
ls "$LIBDIR"/pkgconfig/gtk+-3.0.pc "$LIBDIR"/pkgconfig/gl.pc "$LIBDIR"/pkgconfig/x11.pc 2>&1 || true
