/**
 * \file app_log.h
 * \brief 应用启动日志：把步骤和崩溃现场写进文件（底层由 awtk log_file 提供）。
 */
#ifndef PIGUI_APP_LOG_H
#define PIGUI_APP_LOG_H

#include "awtk.h"

/* 启动日志：每次都写一个文件（AWTK 的日志也钩进去），崩了记异常代码和模块偏移 */
void app_log_open(const char* argv0);
void app_log_install(void);
void app_logf(const char* fmt, ...);
const char* app_log_path(void);
void app_log_flush(void);

#endif /*PIGUI_APP_LOG_H*/
