#!/usr/bin/env bash
# Linux 一把梭：FreeType -> AWTK -> piGui（和 .github/workflows/build.yml 里 Linux job 一致）。
#   bash tools/build_linux.sh              # 依赖已用 tools/deps_linux.sh 装进系统
#   source ~/.local/pigui-sysroot/env.sh   # 用 sysroot（没 sudo 那条路）时先 source
#   bash tools/build_linux.sh
set -euo pipefail
cd "$(dirname "$0")/.."
J=${J:-$(nproc)}
AWTK_BUILD_DIR=${AWTK_BUILD_DIR:-third_party/awtk/build_linux}
PIGUI_BUILD_DIR=${PIGUI_BUILD_DIR:-build_linux}

git submodule update --init --depth 1

# --- 1. FreeType 2.13.3（彩色 emoji 要 COLRv0/CPAL；外部依赖全关，静态库）---
if [ ! -d third_party/freetype/include ]; then
  mkdir -p third_party/freetype
  curl -fSL https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.gz -o /tmp/ft.tar.gz \
    || curl -fSL https://downloads.sourceforge.net/freetype/freetype-2.13.3.tar.gz -o /tmp/ft.tar.gz
  tar -xzf /tmp/ft.tar.gz --strip-components=1 -C third_party/freetype
fi
# CMAKE_POSITION_INDEPENDENT_CODE=ON 是必须的：这份静态库要被链进 libawtk.so。
cmake -S third_party/freetype -B third_party/freetype/build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF \
  -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON \
  -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON -DSKIP_TESTS=ON -DSKIP_INSTALL=ON
cmake --build third_party/freetype/build -j"$J"

# --- 2. AWTK（渲染器编在 libawtk.so 里：Linux 上 AWTK_BACKEND_PLUGINS 只能 OFF）---
cmake -S third_party/awtk -B "$AWTK_BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DAWTK_VGCANVAS=NANOVG_PLUS -DAWTK_BACKEND_PLUGINS=OFF -DAWTK_OPENGL_ANTIALIAS=SW \
  -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz \
  -DAWTK_FREETYPE_SHIM="$PWD/third_party/ft-shim" \
  -DAWTK_FREETYPE_INC="$PWD/third_party/freetype/include" \
  -DAWTK_FREETYPE_LIB="$PWD/third_party/freetype/build/libfreetype.a" \
  -DAWTK_BUILD_DEMOS=OFF -DAWTK_BUILD_TESTS=OFF -DAWTK_BUILD_TOOLS=OFF
cmake --build "$AWTK_BUILD_DIR" --target awtk -j"$J"

# --- 3. piGui（AWTK_* 这几个开关必须和上面 AWTK 那次一模一样）---
cmake -S . -B "$PIGUI_BUILD_DIR" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DAWTK_DIR="$PWD/third_party/awtk" -DAWTK_BUILD="$PWD/$AWTK_BUILD_DIR" \
  -DAWTK_BACKEND_PLUGINS=OFF -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz \
  -DPIGUI_TEST_HOOKS=OFF
cmake --build "$PIGUI_BUILD_DIR" -j"$J"

echo
echo "产物：$PIGUI_BUILD_DIR/pigui（同目录有 libawtk.so / libSDL2.so，res/ 在上一级）"
echo "无显示器试跑：xvfb-run -a ./$PIGUI_BUILD_DIR/pigui --demo"

# --- 4.（可选）带 UI 自动化代理的开发版：WITH_UIAUTO=1 ---
# 把 AWTK 官方的 appium 协议代理编进程序，能用真点击测界面（tools/uiauto_test.py）。
# 正式包一律不要开；只有开发机上有意义。
if [ "${WITH_UIAUTO:-0}" = "1" ]; then
  if [ ! -f ../awtk-ui-automation/src/automation_agent/automation_agent.c ] ||
     [ ! -f ../awtk-restful-httpd/src/httpd/httpd.c ]; then
    echo "要先克隆那两个库：" >&2
    echo "  git clone https://github.com/zlgopen/awtk-restful-httpd.git ../awtk-restful-httpd" >&2
    echo "  git clone https://github.com/zlgopen/awtk-ui-automation.git  ../awtk-ui-automation" >&2
    exit 1
  fi
  cmake -S . -B build_uiauto -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DAWTK_DIR="$PWD/third_party/awtk" -DAWTK_BUILD="$PWD/$AWTK_BUILD_DIR" \
    -DAWTK_BACKEND_PLUGINS=OFF -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz \
    -DPIGUI_TEST_HOOKS=ON -DPIGUI_UIAUTOMATION=ON
  cmake --build build_uiauto -j"$J"
  echo "跑它：PIGUI_UIAUTO_PORT=8000 ./build_uiauto/pigui <项目目录>，测试：python3 tools/uiauto_test.py"
fi
