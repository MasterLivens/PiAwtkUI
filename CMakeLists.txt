cmake_minimum_required(VERSION 3.20)
project(pigui LANGUAGES C)

# ---------------------------------------------------------------------------
# piGui - a cross platform GUI for the pi coding agent, built with AWTK.
# Phase 1: Windows (MinGW) against an already built AWTK (build_mingw).
# ---------------------------------------------------------------------------

# 默认用仓内自带的 AWTK（third_party/awtk，带本项目需要的补丁 API）；
# 外面那份 D:/Work/AWTK/awtk-master 没这些接口，编不过。
set(AWTK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/awtk" CACHE PATH "AWTK source root")
set(AWTK_BUILD "${AWTK_DIR}/build_be" CACHE PATH "AWTK cmake build dir")

# 必须和编译 AWTK 时用的开关一致（否则结构体布局 / 可用字体接口不对）。
#
# 渲染后端做成 dll（AWTK_BACKEND_PLUGINS=ON）：产品里只有一个 pigui.exe + 一份 awtk.dll，
# GL 在 awtk_be_gl3.dll、软件渲染在 awtk_be_soft.dll，运行时由核心挑。
#   cmake -S third_party/awtk -B third_party/awtk/build_be -G Ninja \
#     -DCMAKE_C_COMPILER=D:/w64devkit/bin/gcc.exe -DCMAKE_CXX_COMPILER=D:/w64devkit/bin/g++.exe \
#     -DCMAKE_BUILD_TYPE=Release -DAWTK_VGCANVAS=NANOVG_PLUS -DAWTK_BACKEND_PLUGINS=ON \
#     -DAWTK_OPENGL_ANTIALIAS=SW -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz \
#     -DAWTK_FREETYPE_SHIM=$PWD/third_party/ft-shim -DAWTK_FREETYPE_INC=$PWD/third_party/freetype/include \
#     -DAWTK_FREETYPE_LIB=$PWD/third_party/freetype/build/libfreetype.a \
#     -DAWTK_BUILD_DEMOS=OFF -DAWTK_BUILD_TESTS=OFF -DAWTK_BUILD_TOOLS=OFF -DDIRECTX=OFF
# 然后 pigui 这边：-DAWTK_DIR=.../third_party/awtk -DAWTK_BUILD=.../build_be \
#   -DAWTK_FONT_LOADER=freetype -DAWTK_TEXT_SHAPING=harfbuzz
set(AWTK_FONT_LOADER "freetype" CACHE STRING "AWTK font loader used in that build: stb|freetype|bitmap")
set(AWTK_TEXT_SHAPING "harfbuzz" CACHE STRING "AWTK text shaping used in that build: no_text_shaping|harfbuzz|harfbuzz_data")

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

# 渲染后端 dll（核心 awtk.dll 旁边）：没 OpenGL 的机器上核心会自动挑 awtk_be_soft.dll，
# 所以这里不再出第二个 exe。AWTK 那边 -DAWTK_BACKEND_PLUGINS=ON 才会生成它们。
set(AWTK_BACKEND_DLLS "")
foreach(_be gl3 soft)
  if(EXISTS "${AWTK_BUILD}/awtk_be_${_be}.dll")
    list(APPEND AWTK_BACKEND_DLLS "${AWTK_BUILD}/awtk_be_${_be}.dll")
  endif()
endforeach()
if(NOT AWTK_BACKEND_DLLS)
  message(WARNING "在 ${AWTK_BUILD} 里没找到 awtk_be_gl3.dll / awtk_be_soft.dll：
    AWTK 那边要用 -DAWTK_BACKEND_PLUGINS=ON 重新配置编译，否则这个 exe 起不来")
endif()

# The same compile definitions AWTK itself was built with, so that the widget
# struct layouts seen by this program match the ones inside awtk.dll.
set(AWTK_SDL_VERSION "2")
set(AWTK_BIDI_BACKEND "sheenbidi")

# ⚠ 这一组必须和编 AWTK 时一模一样，否则两边对同一份头文件里的内联函数、
# 结构体大小、字体尺寸约定理解不一样。
# AWTK_BACKEND_PLUGINS=ON：渲染后端在 awtk_be_*.dll 里，exe 这边和 awtk.dll 一样不带渲染宏。
set(AWTK_BACKEND_PLUGINS ON CACHE BOOL "AWTK 那边是不是把渲染后端拆成 dll 了（必须一致）")
set(AWTK_VGCANVAS "NANOVG_PLUS")
set(AWTK_NANOVG_BACKEND "GL3")
set(AWTK_OPENGL_ANTIALIAS "SW")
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
# 自动点击/自动删除类测试钩子（PIGUI_DELTEST / PIGUI_SELTEST / PIGUI_CLICK* …）：
# DELTEST 会跳过确认框直接删会话，绝不能随发布二进制分发。
# Release 配置默认关；其他配置默认开（开发者自己 -DPIGUI_TEST_HOOKS=OFF 可关）。
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  option(PIGUI_TEST_HOOKS "Compile PIGUI_* auto-click/auto-delete test hooks (dev only; release builds must be OFF)" OFF)
else()
  option(PIGUI_TEST_HOOKS "Compile PIGUI_* auto-click/auto-delete test hooks (dev only; release builds must be OFF)" ON)
endif()
# ON 就保留控制台子系统（在终端里启动能看到日志）；默认 OFF = GUI 子系统，不开黑框。
option(PIGUI_CONSOLE "Link as a console-subsystem app so stdout logs show in a terminal" OFF)

# 版本号：关于页、exe 文件属性、打包目录名、git tag 都用这一个。
# 发版：改这里 -> cmake --build -> tools/pack.ps1 -> git tag -a v<版本> -> git push --tags
set(PIGUI_VERSION "0.0.6" CACHE STRING "piGui version (About page / exe resource / package name)")

set(PIGUI_SRC
  src/main.c
  src/app.c
  src/pi.c
  src/model.c
  src/chat.c
  src/sessions.c
  src/util.c
  src/i18n.c
  src/clip.c
  src/fonts.c
  src/style_scale.c
  src/coloremoji.c
  src/highlight.c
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

function(pigui_target name awtk_lib out_name)
  add_executable(${name} ${PIGUI_SRC})
  # 不要运行时那个黑底控制台：链接成 GUI 子系统（MinGW 就是 -mwindows），
  # 双击 / 从资源管理器打开不会先闪一个控制台窗口。日志写文件（见 src/util.c）。
  # 想在终端里一边跑一边看日志：cmake -DPIGUI_CONSOLE=ON ...（保留控制台子系统）。
  if (WIN32)
    if (PIGUI_CONSOLE)
      set_target_properties(${name} PROPERTIES WIN32_EXECUTABLE FALSE)
    else()
      set_target_properties(${name} PROPERTIES WIN32_EXECUTABLE TRUE)
    endif()
  endif()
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
    # uuid：CLSID/IID（选文件夹对话框的 IFileOpenDialog）
    target_link_libraries(${name} PRIVATE ${awtk_lib} ws2_32 ole32 shell32 comdlg32 uuid user32 gdi32
      advapi32 "${FREETYPE_BUILD}/libfreetype.a")
  else()
    target_link_libraries(${name} PRIVATE ${awtk_lib} pthread "${FREETYPE_BUILD}/libfreetype.a")
  endif()
  if(PIGUI_DEMO)
    target_compile_definitions(${name} PRIVATE PIGUI_DEMO_BUILT)
  endif()
  if(PIGUI_TEST_HOOKS)
    target_compile_definitions(${name} PRIVATE PIGUI_ENABLE_TEST_HOOKS)
  endif()
endfunction()

pigui_target(pigui awtk pigui)
awtk_apply_common_compile_definitions(pigui)

# 运行时要的文件（awtk.dll + 两个后端 dll + SDL2.dll + res/）：
# 用 ALL 的自定义目标拷，不用 POST_BUILD —— POST_BUILD 只在重新链接 exe 时跑，
# 只改了 AWTK（后端 dll）的话 exe 不重链，跑起来还是旧 dll（踩过）。
set(EXE_DIR $<TARGET_FILE_DIR:pigui>)
add_custom_target(pigui_runtime ALL
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_BUILD}/awtk.dll" ${EXE_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_BUILD}/third_party/SDL2/SDL2.dll" ${EXE_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/res" ${EXE_DIR}/../res
  DEPENDS pigui)
foreach(_be_dll IN LISTS AWTK_BACKEND_DLLS)
  add_custom_command(TARGET pigui_runtime PRE_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_be_dll}" ${EXE_DIR})
endforeach()
