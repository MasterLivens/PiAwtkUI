/**
 * \file image_viewer.h
 * \brief 图片查看器弹窗（与 imgview.c 的图片缓存/收集器分离）。
 */
#ifndef PIGUI_IMAGE_VIEWER_H
#define PIGUI_IMAGE_VIEWER_H

#include "awtk.h"

/** 主窗口提供给看图器的宿主能力。 */
typedef struct _image_viewer_host_t {
  widget_t* (*open_dialog)(const char* name);
  void (*pin)(widget_t* win, int32_t x, int32_t y, int32_t cw, int32_t ch);
  void (*set_text_safe)(widget_t* w, const char* text);
  void (*report_error)(const char* path);
  float (*scale)(void);
} image_viewer_host_t;

/** 注入宿主能力（app_open 时调用一次）。 */
void image_viewer_init(const image_viewer_host_t* host);

/** 打开图片查看器（失败时通过 report_error 回调提示）。 */
void image_viewer_open(const char* path);

/** 关闭并释放当前看图器（应用退出时调用）。 */
void image_viewer_close(void);

#endif /*PIGUI_IMAGE_VIEWER_H*/
