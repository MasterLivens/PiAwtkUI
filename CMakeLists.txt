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

if(WIN32)
  set(AWTK_BACKEND_PLUGINS ON CACHE BOOL "AWTK 那边是不是把渲染后端拆成 dll 了（必须一致）")
else()
  # Linux/macOS 只能 OFF：AWTK 那个挑后端 dll 的东西（third_party/awtk/src/base/
  # awtk_backend.c 的 awtk_backend_load）只有 WIN32 分支，非 Windows 直接返 NOT_FOUND。
  # 这边就算把 awtk_be_gl3.so / awtk_be_soft.so 编出来，核心也认不到，程序起不来。
  # 所以 Linux 上渲染器编在 libawtk.so 里（只有 GPU/OpenGL 那一份），
  # OpenGL/DPI 探测由 awtk 的 platform_get_gl_info / platform_get_*_dpi 提供。
  set(AWTK_BACKEND_PLUGINS OFF CACHE BOOL "AWTK 那边是不是把渲染后端拆成 dll 了（必须一致）")
endif()

add_library(awtk SHARED IMPORTED GLOBAL)
if(WIN32)
  if(NOT EXISTS "${AWTK_BUILD}/libawtk.dll.a")
    message(FATAL_ERROR "AWTK import library not found in ${AWTK_BUILD}. Build AWTK first:
      cmake -S ${AWTK_DIR} -B ${AWTK_BUILD} -G Ninja -DCMAKE_BUILD_TYPE=Release
      cmake --build ${AWTK_BUILD}")
  endif()
  set(AWTK_RUNTIME_LIB "${AWTK_BUILD}/awtk.dll")
  set_target_properties(awtk PROPERTIES
    IMPORTED_IMPLIB "${AWTK_BUILD}/libawtk.dll.a"
    IMPORTED_LOCATION "${AWTK_RUNTIME_LIB}")
elseif(APPLE)
  set(AWTK_RUNTIME_LIB "${AWTK_BUILD}/libawtk.dylib")
  if(NOT EXISTS "${AWTK_RUNTIME_LIB}")
    message(FATAL_ERROR "libawtk.dylib not found in ${AWTK_BUILD}. Build AWTK first.")
  endif()
  set_target_properties(awtk PROPERTIES IMPORTED_LOCATION "${AWTK_RUNTIME_LIB}")
else()
  set(AWTK_RUNTIME_LIB "${AWTK_BUILD}/libawtk.so")
  if(NOT EXISTS "${AWTK_RUNTIME_LIB}")
    message(FATAL_ERROR "libawtk.so not found in ${AWTK_BUILD}. Build AWTK first.")
  endif()
  set_target_properties(awtk PROPERTIES IMPORTED_LOCATION "${AWTK_RUNTIME_LIB}")
endif()
target_include_directories(awtk INTERFACE
  "${AWTK_DIR}"
  "${AWTK_DIR}/src"
  "${AWTK_DIR}/src/ext_widgets"
  "${AWTK_DIR}/3rd"
  "${AWTK_DIR}/3rd/SDL/include"
  "${AWTK_DIR}/3rd/nanovg"
  "${AWTK_DIR}/3rd/nanovg_plus")

# 渲染后端 dll（仅在 AWTK_BACKEND_PLUGINS=ON 时启用，目前 Windows 默认开启）
set(AWTK_BACKEND_DLLS "")
if(AWTK_BACKEND_PLUGINS)
  foreach(_be gl3 soft)
    if(EXISTS "${AWTK_BUILD}/awtk_be_${_be}${CMAKE_SHARED_LIBRARY_SUFFIX}")
      list(APPEND AWTK_BACKEND_DLLS "${AWTK_BUILD}/awtk_be_${_be}${CMAKE_SHARED_LIBRARY_SUFFIX}")
    endif()
  endforeach()
  if(NOT AWTK_BACKEND_DLLS)
    message(WARNING "在 ${AWTK_BUILD} 里没找到 awtk_be_gl3 / awtk_be_soft：
      AWTK 那边要用 -DAWTK_BACKEND_PLUGINS=ON 重新配置编译，否则这个程序起不来")
  endif()
endif()

# The same compile definitions AWTK itself was built with, so that the widget
# struct layouts seen by this program match the ones inside awtk.dll/libawtk.
set(AWTK_SDL_VERSION "2")
set(AWTK_BIDI_BACKEND "sheenbidi")

# ⚠ 这一组必须和编 AWTK 时一模一样，否则两边对同一份头文件里的内联函数、
# 结构体大小、字体尺寸约定理解不一样。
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
# 无 GUI 单元测试（CTest）：cmake --build <dir> && ctest --test-dir <dir> --output-on-failure
option(PIGUI_BUILD_TESTS "Build headless unit tests (CTest)" ON)
if(PIGUI_BUILD_TESTS)
  enable_testing()
endif()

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

# AWTK 官方 UI 自动化引擎（appium 协议）：只能在开发机上做“真点击”测试，正式包里一律 OFF。
#   git clone https://github.com/zlgopen/awtk-restful-httpd.git ../awtk-restful-httpd
#   git clone https://github.com/zlgopen/awtk-ui-automation.git  ../awtk-ui-automation
#   cmake … -DPIGUI_UIAUTOMATION=ON；跑的时候 PIGUI_UIAUTO_PORT=8000 ./pigui
#   然后 curl 打 http://127.0.0.1:<port>/wd/hub/…（现成脚本：python3 tools/uiauto_test.py）
option(PIGUI_UIAUTOMATION "Build in AWTK's UI automation agent (dev only; appium protocol over HTTP)" OFF)
set(UIAUTOMATION_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../awtk-ui-automation" CACHE PATH "awtk-ui-automation 源码根")
set(RESTFUL_HTTPD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../awtk-restful-httpd" CACHE PATH "awtk-restful-httpd 源码根")

# 版本号：关于页、exe 文件属性、打包目录名、git tag 都用这一个。
# 发版：改这里 -> cmake --build -> tools/pack.ps1 -> git tag -a v<版本> -> git push --tags
set(PIGUI_VERSION "0.0.19" CACHE STRING "piGui version (About page / exe resource / package name)")

set(PIGUI_SRC
  src/main.c
  src/app.c
  src/app_log.c
  src/pi.c
  src/pi_launch.c
  src/installer.c
  src/model.c
  src/chat.c
  src/sessions.c
  src/session_route.c
  src/mention.c
  src/remote.c
  src/qrcode.c
  src/updater.c
  src/util.c
  src/i18n.c
  src/clip.c
  src/imgview.c
  src/image_viewer.c
  src/fonts.c
  src/style_scale.c
  src/coloremoji.c
  src/highlight.c
  third_party/md4c/src/md4c.c
  "${JSON_SRC}")

if(WIN32)
  # exe 属性里的版本号与图标（version.rc → windres）
  enable_language(RC)
  string(REPLACE "." "," PIGUI_VERSION_CSV "${PIGUI_VERSION}")
  set(PIGUI_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/res/pigui.ico")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/version.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/version.rc" @ONLY)
  set(PIGUI_RC "${CMAKE_CURRENT_BINARY_DIR}/version.rc")
endif()

function(pigui_target name awtk_lib out_name)
  add_executable(${name} ${PIGUI_SRC})
  # 不要运行时那个黑底控制台：链接成 GUI 子系统（MinGW 就是 -mwindows），
  # 双击 / 从资源管理器打开不会先闪一个控制台窗口。日志写文件（见 src/app_log.c）。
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
  # Debug / RelWithDebInfo 保留调试符号便于排查崩溃；Release / MinSizeRel 去掉符号减小体积。
  if (MSVC)
    if (NOT CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
      target_compile_options(${name} PRIVATE /Zi)
    endif()
  else()
    if (CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
      if (NOT APPLE)
        target_link_options(${name} PRIVATE -s)
      endif()
    else()
      target_compile_options(${name} PRIVATE -g)
    endif()
  endif()
  if(WIN32)
    target_sources(${name} PRIVATE "${PIGUI_RC}")
    # 平台调用（对话框、剪贴板、进程、DPI、OpenGL 等）全部经 awtk 导出，目标本身不再直链系统库。
    target_link_libraries(${name} PRIVATE ${awtk_lib} "${FREETYPE_BUILD}/libfreetype.a" ws2_32)
  elseif(APPLE)
    set_target_properties(${name} PROPERTIES
      BUILD_RPATH "@executable_path"
      INSTALL_RPATH "@executable_path")
    target_link_libraries(${name} PRIVATE ${awtk_lib} m "${FREETYPE_BUILD}/libfreetype.a")
  else()
    set_target_properties(${name} PROPERTIES
      BUILD_RPATH "$ORIGIN"
      INSTALL_RPATH "$ORIGIN")
    target_link_libraries(${name} PRIVATE ${awtk_lib} m "${FREETYPE_BUILD}/libfreetype.a")
  endif()
  if(PIGUI_DEMO)
    target_compile_definitions(${name} PRIVATE PIGUI_DEMO_BUILT)
  endif()
  if(PIGUI_TEST_HOOKS)
    target_compile_definitions(${name} PRIVATE PIGUI_ENABLE_TEST_HOOKS)
  endif()
  if(PIGUI_UIAUTOMATION)
    if(NOT EXISTS "${UIAUTOMATION_DIR}/src/automation_agent/automation_agent.c")
      message(FATAL_ERROR "PIGUI_UIAUTOMATION=ON 但没看到 ${UIAUTOMATION_DIR}：\n\
        git clone https://github.com/zlgopen/awtk-restful-httpd.git ../awtk-restful-httpd\n\
        git clone https://github.com/zlgopen/awtk-ui-automation.git  ../awtk-ui-automation")
    endif()
    if(NOT EXISTS "${RESTFUL_HTTPD_DIR}/src/httpd/httpd.c")
      message(FATAL_ERROR "PIGUI_UIAUTOMATION=ON 但没看到 ${RESTFUL_HTTPD_DIR}：\n\
        git clone https://github.com/zlgopen/awtk-restful-httpd.git ../awtk-restful-httpd")
    endif()
    # 这两个库在 AWTK 官方那边是 scons 工程；本项目走 CMake，直接把源文件加进目标。
    set(PIGUI_UIAUTO_SRC
      "${RESTFUL_HTTPD_DIR}/src/httpd/http_connection.c"
      "${RESTFUL_HTTPD_DIR}/src/httpd/httpd.c"
      "${RESTFUL_HTTPD_DIR}/src/httpd/http_parser.c"
      "${RESTFUL_HTTPD_DIR}/src/httpd/http_route.c"
      "${UIAUTOMATION_DIR}/src/automation_agent/automation_agent.c"
      "${UIAUTOMATION_DIR}/src/automation_agent/base64.c")
    target_sources(${name} PRIVATE ${PIGUI_UIAUTO_SRC})
    target_include_directories(${name} PRIVATE
      "${RESTFUL_HTTPD_DIR}/src" "${UIAUTOMATION_DIR}/src")
    # 那两个库用的是旧名（socket_init/socket_close/tcp_listen/tcp_accept），
    # 本仓 AWTK 叫 tk_socket_* / tk_tcp_*：用 -include 塞一张对照表，不去改人家的源码。
    foreach(_uia_src IN LISTS PIGUI_UIAUTO_SRC)
      set_source_files_properties(${_uia_src} PROPERTIES
        COMPILE_FLAGS "-DWITH_SOCKET=1 -include ${CMAKE_CURRENT_SOURCE_DIR}/tools/uiauto/socket_compat.h")
    endforeach()
    # 他们的 base64_encode/decode 跟本项目 src/util.c 里的同名但签名/语义完全不同，
    # 不改名会在链接时撞在一起（“multiple definition of base64_encode”）。
    foreach(_agent_src "${UIAUTOMATION_DIR}/src/automation_agent/automation_agent.c"
                       "${UIAUTOMATION_DIR}/src/automation_agent/base64.c")
      get_source_file_property(_agent_flags ${_agent_src} COMPILE_FLAGS)
      set_source_files_properties(${_agent_src} PROPERTIES
        COMPILE_FLAGS "${_agent_flags} -Dbase64_encode=piagent_base64_encode -Dbase64_decode=piagent_base64_decode")
    endforeach()
    target_compile_definitions(${name} PRIVATE PIGUI_UIAUTOMATION=1)
  endif()
endfunction()

pigui_target(pigui awtk pigui)
awtk_apply_common_compile_definitions(pigui)

# 运行时要的文件（libawtk + 可选后端插件 + 可选 SDL2 动态库 + res/）：
# 用 ALL 的自定义目标拷，不用 POST_BUILD —— POST_BUILD 只在重新链接 exe 时跑，
# 只改了 AWTK（后端 dll）的话 exe 不重链，跑起来还是旧库（踩过）。
set(EXE_DIR $<TARGET_FILE_DIR:pigui>)
add_custom_target(pigui_runtime ALL
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_RUNTIME_LIB}" ${EXE_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/res" ${EXE_DIR}/../res
  DEPENDS pigui)
if(WIN32 AND EXISTS "${AWTK_BUILD}/third_party/SDL2/SDL2.dll")
  add_custom_command(TARGET pigui_runtime PRE_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_BUILD}/third_party/SDL2/SDL2.dll" ${EXE_DIR})
elseif(NOT WIN32)
  file(GLOB _sdl2_libs "${AWTK_BUILD}/third_party/SDL2/libSDL2*${CMAKE_SHARED_LIBRARY_SUFFIX}*")
  foreach(_sdl_lib IN LISTS _sdl2_libs)
    add_custom_command(TARGET pigui_runtime PRE_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_sdl_lib}" ${EXE_DIR})
  endforeach()
endif()
foreach(_be_dll IN LISTS AWTK_BACKEND_DLLS)
  add_custom_command(TARGET pigui_runtime PRE_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_be_dll}" ${EXE_DIR})
endforeach()


# ---------------------------------------------------------------------------
# 无 GUI 单元测试（CTest）
# 覆盖 awtk 平台接口、util、app_log、pi_launch、installer、image_viewer。
# ---------------------------------------------------------------------------
if(PIGUI_BUILD_TESTS)
  set(PIGUI_TEST_SRC
    tests/test_main.c
    tests/test_platform.c
    tests/test_util.c
    tests/test_app_log.c
    tests/test_pi_launch.c
    tests/test_installer.c
    tests/test_image_viewer.c
    tests/test_imgview.c
    tests/test_session_route.c
    tests/test_mention.c
    tests/test_updater.c
    tests/test_crypto.c
    tests/test_ws.c
    src/util.c
    src/i18n.c
    src/app_log.c
    src/pi_launch.c
    src/installer.c
    src/imgview.c
    src/image_viewer.c
    src/session_route.c
    src/mention.c
    src/updater.c
    src/sessions.c
    src/remote.c
    src/qrcode.c
    "${JSON_SRC}")
  add_executable(pigui_tests ${PIGUI_TEST_SRC})
  target_include_directories(pigui_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    "${AWTK_DIR}/3rd/cjson"
    "${FREETYPE_DIR}/include")
  target_compile_definitions(pigui_tests PRIVATE WITH_MD4C=1 PIGUI_VERSION="${PIGUI_VERSION}")
  awtk_apply_common_compile_definitions(pigui_tests)
  if(WIN32)
    target_link_libraries(pigui_tests PRIVATE awtk "${FREETYPE_BUILD}/libfreetype.a" ws2_32)
  elseif(APPLE)
    set_target_properties(pigui_tests PROPERTIES
      BUILD_RPATH "@executable_path"
      INSTALL_RPATH "@executable_path")
    target_link_libraries(pigui_tests PRIVATE awtk m "${FREETYPE_BUILD}/libfreetype.a")
  else()
    set_target_properties(pigui_tests PROPERTIES
      BUILD_RPATH "$ORIGIN"
      INSTALL_RPATH "$ORIGIN")
    target_link_libraries(pigui_tests PRIVATE awtk m "${FREETYPE_BUILD}/libfreetype.a")
  endif()
  add_dependencies(pigui_tests pigui_runtime)
  add_test(NAME pigui_tests COMMAND pigui_tests)
endif()
