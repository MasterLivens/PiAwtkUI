/**
 * \file chat.h
 * \brief 会话记录视图（滚动列表 + 手动排版）。
 */
#ifndef PIGUI_CHAT_H
#define PIGUI_CHAT_H

#include "awtk.h"
#include "model.h"

typedef struct _chat_view {
  widget_t* scroll;
  transcript_t* tr;
  int32_t width;
  int32_t total_h;
  bool_t follow;
} chat_view_t;

void chat_init(chat_view_t* cv, widget_t* scroll, transcript_t* tr);

/** 全部重建行（切换会话时调用）。 */
void chat_rebuild(chat_view_t* cv);

/** 更新脏行、重新排版、按需跟随底部。 */
void chat_layout(chat_view_t* cv);

void chat_scroll_to_bottom(chat_view_t* cv);
void chat_destroy_rows(widget_t* sv);
bool_t chat_at_bottom(chat_view_t* cv);
void chat_set_width(chat_view_t* cv, int32_t width);

/** 字号/间距整体缩放（AWTK 的 font_size 是像素，靠比例放大适配大屏）。 */
void chat_set_scale(float s);
float chat_scale(void);

/** 行被点击（展开/收起）后需要重排时回调应用主循环。 */
typedef void (*chat_dirty_hook_t)(void);
void chat_set_dirty_hook(chat_dirty_hook_t hook);

#endif /*PIGUI_CHAT_H*/
