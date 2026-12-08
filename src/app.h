/**
 * \file app.h
 * \brief 主窗口入口与关闭清理。
 */
#ifndef PIGUI_APP_H
#define PIGUI_APP_H

#include "awtk.h"

/** 打开主窗口并完成接线。 */
ret_t app_open(int argc, char* argv[]);

/** 告知资源根目录（用于生成缩放主题）。 */
void app_set_res_root(const char* root);

/** 当前字号/度量缩放比例。 */
float app_scale(void);

/** 释放进程与模型。 */
void app_close(void);

#endif /*PIGUI_APP_H*/
