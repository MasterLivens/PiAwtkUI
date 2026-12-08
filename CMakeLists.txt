cmake_minimum_required(VERSION 3.20)
project(pigui LANGUAGES C)

# ---------------------------------------------------------------------------
# piGui - a cross platform GUI for the pi coding agent, built with AWTK.
# Phase 1: Windows (MinGW) against an already built AWTK (build_mingw).
# ---------------------------------------------------------------------------

set(AWTK_DIR "D:/Work/AWTK/awtk-master" CACHE PATH "AWTK source root")
set(AWTK_BUILD "${AWTK_DIR}/build_mingw" CACHE PATH "AWTK cmake build dir")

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

option(PIGUI_DEMO "Enable PIGUI_DEMO=1 / --demo synthetic transcript for UI debugging" ON)

add_executable(pigui
  src/main.c
  src/app.c
  src/pi.c
  src/model.c
  src/chat.c
  src/sessions.c
  src/util.c
  src/fonts.c
  "${JSON_SRC}")
target_include_directories(pigui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${AWTK_DIR}/3rd/cjson")
awtk_apply_common_compile_definitions(pigui)

if(PIGUI_DEMO)
  target_compile_definitions(pigui PRIVATE PIGUI_DEMO_BUILT)
endif()

if(WIN32)
  target_link_libraries(pigui PRIVATE awtk ws2_32 ole32 shell32)
else()
  target_link_libraries(pigui PRIVATE awtk pthread)
endif()

set(EXE_DIR $<TARGET_FILE_DIR:pigui>)
add_custom_command(TARGET pigui POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_BUILD}/awtk.dll" ${EXE_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${AWTK_BUILD}/third_party/SDL2/SDL2.dll" ${EXE_DIR}
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/res" ${EXE_DIR}/../res)
