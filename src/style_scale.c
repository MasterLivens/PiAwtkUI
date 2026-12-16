/**
 * \file style_scale.c
 * \brief 运行时行距缩放实现（见 style_scale.h 的说明）。
 *
 * 字号那条链已经不在这里了：样式里的字号是 100% 基准像素，放大全走 AWTK 原生的
 * system_info()->font_scale（见 app.c 的 scale_compute），canvas_set_font 里一次换算。
 * 这里只剩下样式里的行距（line_gap）—— 它不吃 font_scale，所以照旧按比例覆盖。
 *
 * 做法就一句话：遍历控件树，挨个把行距按比例写回控件自己身上。
 * 不碰主题、不碰资源缓存、不销毁控件 —— 换主题那条路会把活着控件手里的样式释放掉（必崩）。
 *
 * 关键点是"原始行距记在哪儿"：记在控件身上（widget prop），不记在样式名上。
 * 因为同一个样式名可能被不同控件用（各自主义字号），而且第一次扫树时样式还没解析，
 * 记在样式名上容易把原始值记成 0，之后这些控件就永远不缩放（侧栏/按钮当时就是这么坏的）。
 */
#include "style_scale.h"
#include <string.h>
#include "util.h"

/* 控件身上的原始行距（只记一次，之后每次缩放都从它换算，不会越缩越偏） */
#define SS_LG0 "pigui_lg0"
#define SS_HOOKED "pigui_sshook"
/* 样式里的行距属性名（AWTK 没给 STYLE_ID 宏，样式 XML 里就叫 line_gap） */
#define SS_LINE_GAP "line_gap"

static float s_sc = 1.0f;

int32_t style_scale_value(int32_t orig) {
  int32_t r = (int32_t)((float)orig * s_sc + 0.5f);
  return r < 1 ? 1 : r;
}

void style_scale_set(float scale) {
  s_sc = scale < 0.1f ? 0.1f : (scale > 8.0f ? 8.0f : scale);
}

/* 读控件当前生效的数值。
 * 控件刚建好（还没画过）时样式对象还没解析出状态，style_get_int 会返回 0；
 * 先 widget_update_style() 逼它解析一次，AWTK 自己画之前也是这么解析的。 */
static int32_t ss_cur_int(widget_t* w, const char* name) {
  if (w == NULL || w->astyle == NULL) return 0;
  if (w->need_update_style) widget_update_style(w);
  return style_get_int(w->astyle, name, 0);
}

/* 把覆盖值写进可变样式。注意可变样式是**按状态**存的：
 * widget_set_style(w, "font_size", v) 只写 normal 那一份，可控件一有焦点/鼠标移入，
 * 取的就是 focused/over 那一份 —— 输入框字号不跟着缩放就是这么来的。
 * 所以写两份：当前状态一份、normal 一份，状态变了再补（见 ss_on_style_update）。 */
static void ss_apply(widget_t* w, const char* prop, const char* style_name) {
  int32_t orig = widget_get_prop_int(w, prop, 0);
  int32_t want = 0;
  const char* st = NULL;
  value_t v;
  if (w->astyle == NULL) return;
  if (orig <= 0) {
    /* 还没记过：此刻身上的值就是主题里的原始值（可变样式里没覆盖过的项也是主题里的值） */
    orig = ss_cur_int(w, style_name);
    if (orig <= 0) return; /* 样式解析不出来（还没挂上窗口/还没画），以后再补 */
    widget_set_prop_int(w, prop, orig);
  }
  want = style_scale_value(orig);
  if (ss_cur_int(w, style_name) == want) return;
  /* widget_set_style_int 会先把控件的样式换成可变副本，再写 normal 那一份 */
  widget_set_style_int(w, style_name, want);
  st = style_get_style_state(w->astyle);
  if (st != NULL && *st != '\0' && !tk_str_eq(st, WIDGET_STATE_NORMAL)) {
    value_set_int(&v, want);
    style_set(w->astyle, st, style_name, &v);
  }
}

/* 状态一变（获得焦点、鼠标移入、按下…）就按新状态补一遍覆盖值 */
static ret_t ss_on_style_update(void* ctx, event_t* e) {
  widget_t* w = (widget_t*)ctx;
  (void)e;
  ss_apply(w, SS_LG0, SS_LINE_GAP);
  return RET_OK;
}

static void ss_hook(widget_t* w) {
  if (widget_get_prop_bool(w, SS_HOOKED, FALSE)) return;
  widget_set_prop_bool(w, SS_HOOKED, TRUE);
  widget_on(w, EVT_WIDGET_UPDATE_STYLE, ss_on_style_update, w);
}

void style_scale_visit(widget_t* w) {
  if (w == NULL) return;
  ss_apply(w, SS_LG0, SS_LINE_GAP);
  if (widget_get_prop_int(w, SS_LG0, 0) > 0) ss_hook(w);
}

static ret_t ss_visit(void* ctx, const void* data) {
  (void)ctx;
  style_scale_visit((widget_t*)data);
  return RET_OK;
}

void style_scale_apply_tree(widget_t* root) {
  if (root == NULL) return;
  style_scale_visit(root);
  widget_foreach(root, ss_visit, NULL);
}

/* PIGUI_SCALE_DEBUG=1：把整棵树的字号/行距打出来，排查"改了没生效"。
 * 字号那两列：样式里的基准像素 × font_scale → 真正生效的像素。 */
static ret_t ss_dump_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  if (w != NULL) {
    int32_t base = ss_cur_int(w, STYLE_ID_FONT_SIZE);
    float_t fs = system_info()->font_scale;
    int32_t px = (int32_t)(fs * (float_t)base + 0.5f);
    log_debug("piGui: 缩放dump %s style=%s 可变=%d 字号=%d像素×%.2f→%d像素 行距=%d 原始行距=%d\n",
              w->name == NULL ? "?" : w->name,
              (w->style != NULL && w->style[0] != '\0') ? w->style : "default",
              w->astyle != NULL && style_is_mutable(w->astyle), base, fs, px,
              ss_cur_int(w, SS_LINE_GAP), widget_get_prop_int(w, SS_LG0, 0));
  }
  return RET_OK;
}

void style_scale_dump(widget_t* root) {
  char* e = platform_get_env("PIGUI_SCALE_DEBUG");
  if (root == NULL || e == NULL) {
    if (e != NULL) TKMEM_FREE(e);
    return;
  }
  TKMEM_FREE(e);
  log_debug("piGui: ==== 缩放dump 比例=%.2f ====\n", s_sc);
  widget_foreach(root, ss_dump_visit, NULL);
}
