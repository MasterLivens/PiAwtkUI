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
  bool_t waiting;
  int64_t wait_start_ms;
  int32_t anim_frame;
  widget_t* wait_row;
  widget_t* wait_lb;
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

/** 间距缩放（字号不在这儿：字号走 AWTK 原生 system_info()->font_scale，见 style_scale.h）。 */
void chat_set_scale(float s);
float chat_scale(void);

/** 行被点击（展开/收起）后需要重排时回调应用主循环。 */
typedef void (*chat_dirty_hook_t)(void);
void chat_set_dirty_hook(chat_dirty_hook_t hook);

/** 提问卡片（IT_QUESTION）上点了选项 / 取消：index = 选项号（-1 = 取消），text = 选项文字。 */
typedef void (*chat_question_hook_t)(item_t* it, int32_t index, const char* text);
void chat_set_question_hook(chat_question_hook_t hook);
/** 点了聊天里图片缩略图：交给应用打开图片查看器。 */
typedef void (*chat_image_open_hook_t)(const char* path);
void chat_set_image_open_hook(chat_image_open_hook_t hook);

/** 点了某条 LLM 回复末尾的 Fork 按钮：应用以它所在那一轮的提问为分叉点新建会话。 */
typedef void (*chat_fork_hook_t)(item_t* assistant_it);
void chat_set_fork_hook(chat_fork_hook_t hook);

/**
 * 定时推进运行中条目的动态提示（等待首字、思考计时、工具耗时、过程栏脉冲）。
 * 仅在运行期间按 ~250ms 调用，空闲时不调用（零开销）。
 */
void chat_tick_live(chat_view_t* cv, bool_t streaming, int64_t turn_start_ms, int32_t frame);

/* ---------- 文字选择（拖选 + Ctrl+C，详见 chat.c “文字选择”那一节） ---------- */

/** 把鼠标拖选挂到窗口上（只需一次；事件在窗口级 BEFORE_CHILDREN）。 */
void chat_wire_selection(widget_t* sv);

/** 清掉选区（不重画）。行销毁时必须调下面那个。 */
void chat_clear_selection(void);
void chat_clear_selection_for(widget_t* w);

/** 有没有非空选区（Ctrl+C 可用性、右键菜单置灰用）。 */
bool_t chat_has_selection(chat_view_t* cv);

/** 把选区写成系统剪贴板文本（跨叶子时段之间补换行）。 */
bool_t chat_copy_selection(chat_view_t* cv);

/** 复制鼠标点所在那条消息的原文（wx/wy 是窗口坐标）。 */
bool_t chat_copy_message_at(chat_view_t* cv, int32_t wx, int32_t wy);

/** 返回鼠标点所在那条消息的原文副本（TKMEM_FREE 释放）；没命中返回 NULL。 */
char* chat_item_text_at(chat_view_t* cv, int32_t wx, int32_t wy);

#endif /*PIGUI_CHAT_H*/
