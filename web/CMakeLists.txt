cmake_minimum_required(VERSION 3.16)
project(pigui_web LANGUAGES C CXX)

# 纯 Web/WASM 客户端构建（基于 Emscripten + awtk-web）：
#   不包含任何本地 pi 启动、Node 查找、mDNS、updater、installer、FreeType 或桌面脚本。
set(PIGUI_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(AWTK_DIR "${PIGUI_ROOT}/third_party/awtk" CACHE PATH "AWTK source root")
set(AWTK_WEB_DIR "${PIGUI_ROOT}/../awtk-web/web-project" CACHE PATH "awtk-web/web-project root")

if(NOT EXISTS "${AWTK_WEB_DIR}/awtk-port/c/main.c")
  message(FATAL_ERROR "AWTK_WEB_DIR not found: ${AWTK_WEB_DIR}")
endif()

set(AWTK_3RD "${AWTK_DIR}/3rd")
set(AWTK_SRC "${AWTK_DIR}/src")

include_directories(
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}"
  "${PIGUI_ROOT}/src"
  "${PIGUI_ROOT}/third_party/md4c/src"
  "${AWTK_DIR}"
  "${AWTK_SRC}"
  "${AWTK_SRC}/ext_widgets"
  "${AWTK_SRC}/custom_widgets"
  "${AWTK_3RD}"
  "${AWTK_3RD}/cjson"
  "${AWTK_3RD}/libunibreak"
  "${AWTK_3RD}/nanovg"
  "${AWTK_3RD}/nanovg/base"
  "${AWTK_3RD}/mbedtls/include"
  "${AWTK_3RD}/mbedtls/3rdparty/everest/include"
  "${AWTK_WEB_DIR}/awtk-port/c"
)

add_compile_definitions(
  PIGUI_WEB_CLIENT=1
  WITH_MD4C=1
  AWTK_WEB=1
  MOBILE_APP=1
  WITH_MBEDTLS=1
  WITH_ASSET_LOADER=1
  WITH_DATA_READER_WRITER=1
  WITH_VGCANVAS=1
  WITH_VGCANVAS_LCD=1
  WITH_NANOVG_GPU=1
  WITH_UNICODE_BREAK=1
  WITH_DESKTOP_STYLE=1
  STB_IMAGE_STATIC=1
  WITH_STB_IMAGE=1
  WITH_WINDOW_ANIMATORS=1
  WITHOUT_AWTK_MAIN=1
  WITHOUT_GLAD=1
  HAS_STD_MALLOC=1
  HAS_STDIO=1
  MBEDTLS_CONFIG_FILE="mbedtls_web_config.h"
  TK_GLYPH_CACHE_NR=2048
  APP_DEFAULT_FONT="sans"
)

file(GLOB AWTK_WEB_CORE_SRC
  "${AWTK_3RD}/libunibreak/*.c"
  "${AWTK_3RD}/miniz/*.c"
  "${AWTK_3RD}/nanovg/base/*.c"
  "${AWTK_SRC}/tkc/*.c"
  "${AWTK_SRC}/base/*.c"
  "${AWTK_SRC}/layouters/*.c"
  "${AWTK_SRC}/widgets/*.c"
  "${AWTK_SRC}/ui_loader/*.c"
  "${AWTK_SRC}/xml/*.c"
  "${AWTK_SRC}/svg/*.c"
  "${AWTK_SRC}/clip_board/*.c"
  "${AWTK_SRC}/font_loader/*.c"
  "${AWTK_SRC}/blend/*.c"
  "${AWTK_SRC}/graphic_buffer/*.c"
  "${AWTK_SRC}/ext_widgets/*.c"
  "${AWTK_SRC}/ext_widgets/*/*.c"
  "${AWTK_SRC}/widget_animators/*.c"
  "${AWTK_SRC}/window_animators/*.c"
  "${AWTK_SRC}/dialog_highlighters/*.c"
  "${AWTK_SRC}/window_manager/window_manager_default.c"
  "${AWTK_SRC}/native_window/native_window_raw.c"
  "${AWTK_SRC}/input_methods/input_method_creator.c"
  "${AWTK_SRC}/image_loader/image_loader_stb.c"
  "${AWTK_SRC}/romfs/romfs.c"
  "${AWTK_SRC}/awtk_global.c"
  "${AWTK_SRC}/ubjson/*.c"
  "${AWTK_SRC}/streams/buffered/*.c"
  "${AWTK_SRC}/streams/mem/*.c"
  "${AWTK_SRC}/streams/file/*.c"
  "${AWTK_SRC}/streams/*.c"
  "${AWTK_SRC}/csv/*.c"
  "${AWTK_SRC}/conf_io/*.c"
  "${AWTK_SRC}/fscript_ext/*.c"
  "${AWTK_SRC}/charset/*.c"
  "${AWTK_WEB_DIR}/awtk-port/c/*.c"
)

# 去掉桌面专用模块（WASM 不使用 OS socket/serial/backend 插件加载器/pthread）
list(FILTER AWTK_WEB_CORE_SRC EXCLUDE REGEX "awtk_backend\\.c$")
list(FILTER AWTK_WEB_CORE_SRC EXCLUDE REGEX "socket_helper\\.c$")
list(FILTER AWTK_WEB_CORE_SRC EXCLUDE REGEX "socket_pair\\.c$")
list(FILTER AWTK_WEB_CORE_SRC EXCLUDE REGEX "serial_helper\\.c$")
list(FILTER AWTK_WEB_CORE_SRC EXCLUDE REGEX "dl\\.c$")
list(FILTER AWTK_WEB_CORE_SRC EXCLUDE REGEX "font_loader_ft\\.c$")
list(FILTER AWTK_WEB_CORE_SRC EXCLUDE REGEX "font_loader_stb\\.c$")
list(FILTER AWTK_WEB_CORE_SRC EXCLUDE REGEX "clip_board_sdl\\.c$")

# 最小 mbedtls 子集（仅 HMAC-SHA256 + AES-256-GCM，纯 C）
set(MBEDTLS_MIN_SRC
  "${AWTK_3RD}/mbedtls/library/aes.c"
  "${AWTK_3RD}/mbedtls/library/cipher.c"
  "${AWTK_3RD}/mbedtls/library/cipher_wrap.c"
  "${AWTK_3RD}/mbedtls/library/gcm.c"
  "${AWTK_3RD}/mbedtls/library/md.c"
  "${AWTK_3RD}/mbedtls/library/platform.c"
  "${AWTK_3RD}/mbedtls/library/platform_util.c"
  "${AWTK_3RD}/mbedtls/library/sha256.c"
)

add_library(awtk_web_core STATIC ${AWTK_WEB_CORE_SRC} ${MBEDTLS_MIN_SRC})

set(WEB_STYLE_SRC "${PIGUI_ROOT}/res/assets/default/raw/styles/default.xml")
set(WEB_STYLE_INC "${CMAKE_CURRENT_BINARY_DIR}/default_style_xml.inc")
add_custom_command(
  OUTPUT "${WEB_STYLE_INC}"
  COMMAND "${CMAKE_COMMAND}" "-DSRC_XML=${WEB_STYLE_SRC}" "-DDST_INC=${WEB_STYLE_INC}" -P "${CMAKE_CURRENT_SOURCE_DIR}/gen_style_inc.cmake"
  DEPENDS "${WEB_STYLE_SRC}" "${CMAKE_CURRENT_SOURCE_DIR}/gen_style_inc.cmake"
  COMMENT "Generating default_style_xml.inc from default.xml"
  VERBATIM
)

set(PIGUI_WEB_APP_SRC
  "${PIGUI_ROOT}/src/web_app.c"
  "${PIGUI_ROOT}/src/chat.c"
  "${PIGUI_ROOT}/src/highlight.c"
  "${PIGUI_ROOT}/src/imgview.c"
  "${PIGUI_ROOT}/src/image_viewer.c"
  "${PIGUI_ROOT}/src/style_scale.c"
  "${PIGUI_ROOT}/src/model.c"
  "${PIGUI_ROOT}/src/mention.c"
  "${PIGUI_ROOT}/src/remote.c"
  "${PIGUI_ROOT}/src/util.c"
  "${PIGUI_ROOT}/src/i18n.c"
  "${PIGUI_ROOT}/third_party/md4c/src/md4c.c"
  "${AWTK_3RD}/cjson/cJSON.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/web_stubs.c"
  "${CMAKE_CURRENT_SOURCE_DIR}/assets_web_stub.c"
  "${WEB_STYLE_INC}"
)

add_executable(pigui ${PIGUI_WEB_APP_SRC})
target_link_libraries(pigui PRIVATE awtk_web_core)

set(WEB_EXPORTS
  "['_malloc','_free','_awtk_web_init','_awtk_web_deinit','_awtk_web_main_loop_step','_awtk_web_request_repaint','_awtk_web_resize','_awtk_web_on_key_down','_awtk_web_on_key_up','_awtk_web_on_wheel','_awtk_web_on_pointer_down','_awtk_web_on_pointer_move','_awtk_web_on_pointer_up','_awtk_web_on_im_commit','_awtk_web_on_touch','_pigui_web_get_state_json','_pigui_web_send_prompt','_pigui_web_reconnect','_pigui_web_disconnect','_pigui_web_toggle_item','_pigui_web_stop','_pigui_web_apply_qr','_pigui_web_on_image_loaded','_pigui_web_add_attachment','_pigui_web_undo_delete']"
)
set(WEB_RUNTIME_EXPORTS
  "['ccall','cwrap','getValue','addFunction','removeFunction','addOnPostRun','addOnInit','addOnExit','UTF8ToString','UTF32ToString','stringToUTF8','HEAPU8']"
)

set_target_properties(pigui PROPERTIES
  SUFFIX ".js"
  LINK_FLAGS "-s ALLOW_MEMORY_GROWTH=1 -s INITIAL_MEMORY=33554432 -s ALLOW_TABLE_GROWTH=1 -s EXPORTED_FUNCTIONS=\"${WEB_EXPORTS}\" -s EXPORTED_RUNTIME_METHODS=\"${WEB_RUNTIME_EXPORTS}\" -lwebsocket.js -s MIN_CHROME_VERSION=85"
)
