/**
 * \file app_log.c
 * \brief 应用启动日志薄封装（平台相关实现已迁入 awtk：tkc/log_file.h）。
 */
#include "app_log.h"

#include <stdarg.h>
#include <stdio.h>

#ifndef PIGUI_VERSION
#define PIGUI_VERSION "0.0.0-dev"
#endif

void app_log_open(const char* argv0) {
  log_file_open("piGui", PIGUI_VERSION, argv0);
}

void app_log_install(void) {
  log_file_install();
}

void app_logf(const char* fmt, ...) {
  char msg[4096];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  log_file_printf("STEP", "%s", msg);
}

const char* app_log_path(void) {
  return log_file_path();
}

void app_log_flush(void) {
  log_file_flush();
}
