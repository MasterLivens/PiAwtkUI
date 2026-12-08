/**
 * \file style_scale.c
 * \brief 运行时字号缩放实现（见 style_scale.h 的说明）。
 */
#include "style_scale.h"
#include <string.h>

typedef struct _ss_ent_t {
  char name[48];
  int32_t fs; /* 主题里的原始字号 */
  int32_t lg; /* 主题里的原始行距 */
} ss_ent_t;

#define SS_MAX 128
/* 样式里的行距属性名（AWTK 没给 STYLE_ID 宏，样式 XML 里就叫 line_gap） */
#define SS_LINE_GAP "line_gap"
static ss_ent_t s_ent[SS_MAX];
static int32_t s_n = 0;
static float s_sc = 1.0f;

static int32_t ss_v(int32_t orig) {
  int32_t r = (int32_t)((float)orig * s_sc + 0.5f);
  return r < 1 ? 1 : r;
}

static int32_t ss_style_int(widget_t* w, const char* name, int32_t def) {
  return w != NULL && w->astyle != NULL ? style_get_int(w->astyle, name, def) : def;
}

/* 第一次见到某个样式名时，把这个控件身上的原始值记下来（此刻还没覆盖过，值就是主题里的）。
 * 已经被覆盖过的控件不能当参照：它身上的值已经是缩放后的。 */
static ss_ent_t* ss_lookup(const char* name, widget_t* w) {
  int32_t i = 0;
  for (i = 0; i < s_n; i++) {
    if (tk_str_eq(s_ent[i].name, name)) return s_ent + i;
  }
  if (s_n >= SS_MAX || w == NULL || style_is_mutable(w->astyle)) return NULL;
  s_ent[s_n].fs = ss_style_int(w, STYLE_ID_FONT_SIZE, 0);
  s_ent[s_n].lg = ss_style_int(w, SS_LINE_GAP, 0);
  tk_strncpy(s_ent[s_n].name, name, sizeof(s_ent[s_n].name) - 1);
  return s_ent + (s_n++);
}

void style_scale_set(float scale) {
  s_sc = scale < 0.1f ? 0.1f : (scale > 8.0f ? 8.0f : scale);
}

int32_t style_scale_value(int32_t orig) {
  return ss_v(orig);
}

void style_scale_visit(widget_t* w) {
  ss_ent_t* e = NULL;
  const char* nm = NULL;
  int32_t want = 0;
  if (w == NULL) return;
  nm = (w->style != NULL && w->style[0] != '\0') ? w->style : "default";
  if (w->astyle == NULL) widget_update_style(w); /* 刚创建的控件样式还没解析，先解析再读原始值 */
  e = ss_lookup(nm, w);
  if (e == NULL) return;
  if (e->fs > 0) {
    want = ss_v(e->fs);
    if (ss_style_int(w, STYLE_ID_FONT_SIZE, 0) != want)
      widget_set_style_int(w, STYLE_ID_FONT_SIZE, want);
  }
  if (e->lg > 1) {
    want = ss_v(e->lg);
    if (ss_style_int(w, SS_LINE_GAP, 0) != want)
      widget_set_style_int(w, SS_LINE_GAP, want);
  }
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
