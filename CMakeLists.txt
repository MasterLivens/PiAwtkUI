cmake_minimum_required(VERSION 3.20)
project(pigui LANGUAGES C)

# ---------------------------------------------------------------------------
# piGui - a cross platform GUI for the pi coding agent, built with AWTK.
# Phase 1: Windows (MinGW) against an already built AWTK (build_mingw).
# ---------------------------------------------------------------------------

set(AWTK_DIR "D:/Work/AWTK/awtk-master" CACHE PATH "AWTK source root")
set(AWTK_BUILD "${AWTK_DIR}/build_mingw" CACHE PATH "AWTK cmake build dir")

# 必须和编译 AWTK 时用的开关一致（否则结构体布局 / 可用字体接口不对）。
# freetype + harfbuzz 版本：
#   cmake -S third_party/awtk -B third_party/awtk/build_ft -G Ninja \
#     -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_CXX_COMPILER=D:/w64devkit/bin/g++.exe \
#     -DCMAKE_BUILD_TYPE=Release -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz \
#     -DAWTK_BUILD_DEMOS=OFF -DAWTK_BUILD_TESTS=OFF -DAWTK_BUILD_TOOLS=OFF -DDIRECTX=OFF
# 然后 pigui 这边：-DAWTK_DIR=.../third_party/awtk -DAWTK_BUILD=.../build_ft \
#   -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz
set(AWTK_FONT_LOADER "stb" CACHE STRING "AWTK font loader used in that build: stb|freetype|bitmap")
set(AWTK_TEXT_SHAPING "no_text_shaping" CACHE STRING "AWTK text shaping used in that build: no_text_shaping|harfbuzz|harfbuzz_data")

if(NOT EXISTS "${AWTK_BUILD}/libawtk.dll.a")
  message(FATAL_ERROR "AWTK import library not found in ${AWTK_BUILD}. Build AWTK first:
    cmake -S ${AWTK_DIR} -B ${AWTK_DIR}/build_mingw -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build ${AWTK_DIR}/build_mingw")
endif()

add_library(awtk SHARED IMPORTED GLOBAL)
set_target_properties(awtk PROPERTIES
  IMPORTED_IMPLIB "${AWTK_BUILD}/libawtk.dll.a"
  IMPORTED_LOCATION "${AWTK_BUILD}/awtk.dll")
target_include_directories(awtk INTERFACE
  "${AWTK_DIR}"
  "${AWTK_DIR}/src"
  "${AWTK_DIR}/src/ext_widgets"
  "${AWTK_DIR}/3rd"
  "${AWTK_DIR}/3rd/SDL/include"
  "${AWTK_DIR}/3rd/nanovg"
  "${AWTK_DIR}/3rd/nanovg_plus")

# 软件渲染那份 AWTK（third_party/awtk/build_soft：-DAWTK_VGCANVAS=NANOVG
# -DAWTK_NANOVG_BACKEND=AGGE -DAWTK_OUTPUT_NAME=awtk_soft）。
# 有它就多编一个 pigui-soft.exe：没 OpenGL 的机器（没显卡驱动 / 远程桌面 / 虚拟机）上，
# pigui.exe 探到 OpenGL 不够就自动换成它；也可以直接双击 pigui-soft.exe。
set(AWTK_SOFT_BUILD "${AWTK_DIR}/build_soft" CACHE PATH "AWTK software-render (AGGE) build dir")
if(EXISTS "${AWTK_SOFT_BUILD}/libawtk_soft.dll.a")
  add_library(awtk_soft SHARED IMPORTED GLOBAL)
  set_target_properties(awtk_soft PROPERTIES
    IMPORTED_IMPLIB "${AWTK_SOFT_BUILD}/libawtk_soft.dll.a"
    IMPORTED_LOCATION "${AWTK_SOFT_BUILD}/awtk_soft.dll")
  target_include_directories(awtk_soft INTERFACE
    "${AWTK_DIR}"
    "${AWTK_DIR}/src"
    "${AWTK_DIR}/src/ext_widgets"
    "${AWTK_DIR}/3rd"
    "${AWTK_DIR}/3rd/SDL/include"
    "${AWTK_DIR}/3rd/nanovg"
    "${AWTK_DIR}/3rd/nanovg/agge"
    "${AWTK_DIR}/3rd/agge")
endif()

# The same compile definitions AWTK itself was built with, so that the widget
# struct layouts seen by this program match the ones inside awtk.dll.
set(AWTK_SDL_VERSION "2")
set(AWTK_BIDI_BACKEND "sheenbidi")
set(AWTK_VGCANVAS "NANOVG_PLUS")
set(AWTK_NANOVG_BACKEND "GL3")
set(AWTK_OPENGL_ANTIALIAS "HW")
set(AWTK_INPUT_ENGINE "pinyin")
set(AWTK_NATIVE_WINDOW_BORDERLESS OFF)
set(AWTK_NATIVE_WINDOW_NOT_RESIZABLE OFF)
include("${AWTK_DIR}/cmake/awtk_compile_defs.cmake")

set(JSON_SRC "${AWTK_DIR}/3rd/cjson/cJSON.c")

# 彩色 emoji（src/coloremoji.c）要用新版 FreeType 的 COLRv0/CPAL 接口，
# 所以项目现在硬依赖 third_party/freetype（2.13.3）。
# 先单独编一份静态库：
#   cmake -S third_party/freetype -B third_party/freetype/build -G Ninja \
#     -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_BUILD_TYPE=Release \
#     -DBUILD_SHARED_LIBS=OFF -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON \
#     -DFT_DISABLE_PNG=ON -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON
#   cmake --build third_party/freetype/build
set(FREETYPE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/freetype" CACHE PATH "FreeType source root")
set(FREETYPE_BUILD "${FREETYPE_DIR}/build" CACHE PATH "FreeType cmake build dir")
if(NOT EXISTS "${FREETYPE_BUILD}/libfreetype.a")
  message(FATAL_ERROR "libfreetype.a not found in ${FREETYPE_BUILD}. Build FreeType first:
    cmake -S ${FREETYPE_DIR} -B ${FREETYPE_BUILD} -G Ninja -DBUILD_SHARED_LIBS=OFF")
endif()

option(PIGUI_DEMO "Enable PIGUI_DEMO=1 / --demo synthetic transcript for UI debugging" ON)

# 版本号：关于页、exe 文件属性、打包目录名、git tag 都用这一个。
# 发版：改这里 -> cmake --build -> tools/pack.ps1 -> git tag -a v<版本> -> git push --tags
set(PIGUI_VERSION "0.0.3" CACHE STRING "piGui version (About page / exe resource / package name)")

set(PIGUI_SRC
  src/main.c
  src/app.c
  src/pi.c
  src/model.c
  src/chat.c
  src/sessions.c
  src/util.c
  src/clip.c
  src/fonts.c
  src/style_scale.c
  src/coloremoji.c
  third_party/md4c/src/md4c.c
  "${JSON_SRC}")

if(WIN32)
  # exe 属性里的版本号（version.rc → windres）
  enable_language(RC)
  string(REPLACE "." "," PIGUI_VERSION_CSV "${PIGUI_VERSION}")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/version.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/version.rc" @ONLY)
  set(PIGUI_RC "${CMAKE_CURRENT_BINARY_DIR}/version.rc")
endif()

# GPU 版和软件渲染版共用同一套源码、同一套编译选项，只有链的 AWTK 不同。
function(pigui_target name awtk_lib out_name)
  add_executable(${name} ${PIGUI_SRC})
  if(NOT "${out_name}" STREQUAL "${name}")
    set_target_properties(${name} PROPERTIES OUTPUT_NAME "${out_name}")
  endif()
  target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${AWTK_DIR}/3rd/cjson"
    "${FREETYPE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/md4c/src")
  # Markdown 解析：md4c（MIT，子模块 third_party/md4c 钉 v0.6.0）
  target_compile_definitions(${name} PRIVATE WITH_MD4C=1 PIGUI_VERSION="${PIGUI_VERSION}")
  # 崩溃日志里只有"模块 + 偏移"（见 src/util.c 的崩溃现场）：发布版也带上符号和行号，
  # 出问题时拿日志里的偏移 addr2line 就能落到源码行。代价只是 exe 大一点。
  if (MSVC)
    target_compile_options(${name} PRIVATE /Zi)
  else()
    target_compile_options(${name} PRIVATE -g)
  endif()
  if(WIN32)
    target_sources(${name} PRIVATE "${PIGUI_RC}")
    # comdlg32：附件按钮的文件框（GetOpenFileNameW 多选）；user32/gdi32：剪贴板图片（Ctrl+V 截图存 PNG）
    target_link_libraries(${name} PRIVATE ${awtk_lib} ws2_32 ole32 shell32 comdlg32 user32 gdi32
      "${FREETYPE_BUILD}/libfreetype.a")
  else()
    target_link_libraries(${name} PRIVATE ${awtk_lib} pthread "${FREETYPE_BUILD}/libfreetype.a")
  endif()
  if(PIGUI_DEMO)
    target_compile_definitions(${name} PRIVATE PIGUI_DEMO_BUILT)
  endif()
endfunction()

pigui_target(pigui awtk pigui)
awtk_apply_common_compile_definitions(pigui)

set(EXE_DIR $<TARGET_FILE_DIR:pigui>)
add_custom_command(TARGET pigui POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_BUILD}/awtk.dll" ${EXE_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_BUILD}/third_party/SDL2/SDL2.dll" ${EXE_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/res" ${EXE_DIR}/../res)

# ---- 软件渲染版 pigui-soft.exe ----
if(TARGET awtk_soft)
  # 这一份要用软渲染那套宏（WITH_NANOVG_SOFT / WITH_NANOVG_AGGE / WITH_BITMAP_BGRA），
  # 否则头文件里看到的结构体布局和 awtk_soft.dll 里的对不上。
  set(AWTK_VGCANVAS "NANOVG")
  set(AWTK_NANOVG_BACKEND "AGGE")
  set(AWTK_OPENGL_ANTIALIAS "SW")
  set(AWTK_SOFT_RENDER ON)
  pigui_target(pigui_soft awtk_soft pigui-soft)
  awtk_apply_common_compile_definitions(pigui_soft)
  target_compile_definitions(pigui_soft PRIVATE PIGUI_SOFT_RENDER=1)
  add_custom_command(TARGET pigui_soft POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_SOFT_BUILD}/awtk_soft.dll" $<TARGET_FILE_DIR:pigui_soft>
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_SOFT_BUILD}/third_party/SDL2/SDL2.dll" $<TARGET_FILE_DIR:pigui_soft>)
endif()
