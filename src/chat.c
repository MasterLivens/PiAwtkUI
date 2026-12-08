/**
 * \file chat.c
 */
#include "chat.h"
#include "fonts.h"
#include "util.h"

float chat_scale(void);

#define PAD ((int32_t)(16 * chat_scale()))
#define GAP ((int32_t)(10 * chat_scale()))
#define INNER_PAD ((int32_t)(14 * chat_scale()))
#define MAX_DETAIL_CHARS 6000
#define MAX_COL_W ((int32_t)(1180 * chat_scale()))

static float s_chat_scale = 1.0f;

float chat_scale(void) {
  return s_chat_scale;
}

void chat_set_scale(float s) {
  if (s < 0.6f) s = 0.6f;
  if (s > 4.0f) s = 4.0f;
  s_chat_scale = s;
}

static const char* row_style(item_t* it) {
  switch (it->type) {
    case IT_USER: return "row_user";
    case IT_TOOL: return "row_tool";
    case IT_SYSTEM: return "row_system";
    default: return "row_plain";
  }
}

/* 只销毁由本模块创建的行，保留 scroll_bar 等常驻子控件。 */
static bool_t is_bar(widget_t* w) {
  const char* type = widget_get_type(w);
  return (type != NULL && strncmp(type, "scroll_bar", 10) == 0) ? TRUE : FALSE;
}

void chat_destroy_rows(widget_t* sv) {
  int32_t k;
  if (sv == NULL) return;
  for (k = sv->children->size - 1; k >= 0; k--) {
    widget_t* child = WIDGET(sv->children->elms[k]);
    if (!is_bar(child)) widget_destroy(child);
  }
}

static bool_t row_expandable(item_t* it) {
  return it->type == IT_TOOL || it->type == IT_THINKING;
}

static chat_dirty_hook_t s_dirty_hook = NULL;

void chat_set_dirty_hook(chat_dirty_hook_t hook) {
  s_dirty_hook = hook;
}

static void chat_notify_dirty(void) {
  if (s_dirty_hook != NULL) s_dirty_hook();
}

static ret_t on_row_click(void* ctx, event_t* e) {
  item_t* it = (item_t*)ctx;
  (void)e;
  if (it == NULL || !row_expandable(it)) return RET_OK;
  it->expanded = it->expanded ? FALSE : TRUE;
  it->dirty = TRUE;
  chat_notify_dirty();
  return RET_STOP;
}

static widget_t* add_label(widget_t* parent, const char* style, const char* text) {
  widget_t* lb = label_create(parent, 0, 0, 10, 10);
  if (lb == NULL) return NULL;
  /* 字体回退现在由 src/fonts.c 的“回退链”逐字做（default / mono 都是链），
   * 这里不再按内容切样式；只把“任何字体都画不出来”的码点剔掉，免得出现空白/方框。 */
  widget_use_style(lb, style);
  widget_set_prop_bool(lb, WIDGET_PROP_WORD_WRAP, TRUE);
  widget_set_prop_bool(lb, WIDGET_PROP_LINE_WRAP, TRUE);
  if (text == NULL) {
    widget_set_text_utf8(lb, "");
  } else {
    sb_t clean;
    sb_init(&clean);
    fonts_sanitize(text, &clean);
    widget_set_text_utf8(lb, sb_str(&clean));
    sb_free(&clean);
  }
  return lb;
}

/* 按 max_w 断行，测量并摆放标签，返回其高度。 */
static int32_t s_layout_debug = -1; /* -1 = 还没读环境变量 */

/* 开发用：PIGUI_LAYOUT_DEBUG=1 时挨个打 label 的位置/尺寸，查排版错位 */
static bool_t layout_debug_on(void) {
  if (s_layout_debug < 0) s_layout_debug = env_get("PIGUI_LAYOUT_DEBUG") != NULL ? 1 : 0;
  return s_layout_debug == 1;
}

static void layout_debug_dump(const widget_t* lb, int32_t x, int32_t y, int32_t max_w) {
  const char* t;
  char head[48];
  if (!layout_debug_on()) return;
  t = lb->text.str == NULL ? "" : (const char*)lb->text.str;
  tk_strncpy(head, t, sizeof(head) - 1);
  log_warn("piGui: 排版 x=%d y=%d max_w=%d -> w=%d h=%d | %.24s\n", x, y, max_w, lb->w, lb->h, head);
}

static int32_t label_layout(widget_t* lb, int32_t x, int32_t y, int32_t max_w) {
  int32_t h;
  if (lb == NULL || max_w <= 0) return 0;
  if (label_resize_to_content(lb, 0, max_w, 0, 0xffff) != RET_OK) {
    /* 窗口尚未创建时退化为估算 */
    int32_t bytes = (int32_t)lb->text.size;
    int32_t per_line = tk_max(1, max_w / 9);
    int32_t lines = (bytes + per_line - 1) / per_line;
    int32_t h = tk_max(1, lines) * 22;
    widget_move_resize(lb, x, y, max_w, h);
    return h;
  }
  h = lb->h;
  layout_debug_dump(lb, x, y, max_w);
  widget_move_resize(lb, x, y, tk_min(lb->w, max_w), h);
  return h;
}

static void append_capped(sb_t* out, const char* text, int32_t max_chars) {
  int32_t chars = 0;
  const char* p = text;
  if (text == NULL) return;
  while (*p != '\0' && chars < max_chars) {
    unsigned char b = (unsigned char)*p;
    int32_t len = 1;
    if (b >= 0xF0) len = 4;
    else if (b >= 0xE0) len = 3;
    else if (b >= 0xC0) len = 2;
    sb_append_n(out, p, (size_t)len);
    p += len;
    chars++;
  }
  if (*p != '\0') sb_append(out, "\n…（已截断）");
}

static const char* status_mark(item_t* it) {
  switch (it->status) {
    case ST_RUNNING: return "…";
    case ST_ERROR: return "!!";
    case ST_ABORTED: return "x";
    case ST_DONE: return "";
    default: return "·";
  }
}

/* 标签换行会吞掉行首空格，代码块里把行首空格换成不换行空格以保留缩进。 */
static void code_text_keep_indent(const char* text, sb_t* out) {
  const char* p = text;
  if (text == NULL) return;
  while (*p != '\0') {
    int32_t indent = 0;
    while (*p == ' ' || *p == '\t') {
      indent += (*p == '\t') ? 4 : 1;
      p++;
    }
    while (indent-- > 0) sb_append(out, "\xc2\xa0");
    while (*p != '\0' && *p != '\n') {
      if (*p == '\t') {
        sb_append(out, "\xc2\xa0\xc2\xa0\xc2\xa0\xc2\xa0");
        p++;
      } else {
        sb_append_char(out, *p);
        p++;
      }
    }
    if (*p == '\n') {
      sb_append_char(out, '\n');
      p++;
    }
  }
}

static widget_t* ensure_row(item_t* it, widget_t* parent) {
  if (it->row == NULL) {
    /* 普通 view 不会发 EVT_CLICK（只有 button/list_item 这类控件会），
     * 而行上需要点展开/收起，所以用 list_item（它只在按下未拖动时发 click）。 */
    it->row = list_item_create(parent, 0, 0, 10, 10);
    if (it->row == NULL) it->row = view_create(parent, 0, 0, 10, 10);
    if (it->row == NULL) return NULL;
    widget_use_style(it->row, row_style(it));
    widget_on(it->row, EVT_CLICK, on_row_click, it);
    it->dirty = TRUE;
  }
  return it->row;
}

/* 重建行内所有子控件并计算行高，返回行宽（<= content_w）。 */
static int32_t row_render(item_t* it, widget_t* row, int32_t content_w) {
  int32_t inner_w = content_w - 2 * PAD;
  int32_t y = PAD;
  int32_t row_w = content_w;

  it->lb_body = NULL;
  it->lb_meta = NULL;
  it->lb_detail = NULL;
  widget_destroy_children(row);

  if (it->type == IT_USER) {
    widget_t* lb = add_label(row, "t_user", sb_str(&it->text));
    int32_t h = label_layout(lb, PAD, y, inner_w);
    it->lb_body = lb;
    row_w = tk_min(content_w, lb->w + 2 * PAD);
    y += h + PAD;
  } else if (it->type == IT_ASSISTANT) {
    if (it->settled && strchr(sb_str(&it->text), '`') != NULL) {
      /* Markdown 分块渲染 */
      md_doc_t doc;
      int32_t i;
      md_doc_init(&doc);
      md_parse(sb_str(&it->text), &doc);
      for (i = 0; i < doc.n; i++) {
        md_block_t* b = &(doc.v[i]);
        if (b->type == MD_CODE) {
          widget_t* well = view_create(row, 0, 0, 10, 10);
          widget_t* lb;
          int32_t h;
          widget_use_style(well, "code_well");
          if (env_get("PIGUI_CODE_FONT_DEFAULT") != NULL) {
            /* 排查用：代码块改用正文字体，看糊不糊（区分等宽链与绘制） */
            widget_set_style_str(well, "normal:font_name", "default");
          }
          {
            sb_t code;
            sb_init(&code);
            code_text_keep_indent(sb_str(&(b->text)), &code);
            lb = add_label(well, env_get("PIGUI_CODE_FONT_DEFAULT") != NULL ? "t_code_default" : "t_code",
                           sb_str(&code));
            sb_free(&code);
          }
          h = label_layout(lb, INNER_PAD, INNER_PAD, content_w - 2 * PAD - 2 * INNER_PAD);
          widget_move_resize(well, PAD, y, content_w - 2 * PAD, h + 2 * INNER_PAD);
          y += h + 2 * INNER_PAD + 6;
        } else {
          const char* style = (b->type == MD_HEADING) ? "t_head" : "t_md";
          widget_t* lb = add_label(row, style, sb_str(&(b->text)));
          y += label_layout(lb, PAD, y, inner_w) + 6;
        }
      }
      md_doc_free(&doc);
    } else {
      widget_t* lb = add_label(row, "t_md", sb_str(&it->text));
      it->lb_body = lb;
      y += label_layout(lb, PAD, y, inner_w);
    }
  } else if (it->type == IT_THINKING) {
    sb_t line;
    widget_t* lb;
    sb_init(&line);
    if (it->status != ST_RUNNING && it->end_ms <= it->start_ms && it->text.len == 0) {
      /* 没有耗时也没有内容，就不占一行 */
      sb_free(&line);
      it->row_h = 0;
      return 0;
    }
    if (it->status == ST_RUNNING) {
      sb_append(&line, "思考中…");
    } else {
      char dur[64];
      format_duration(it->end_ms > it->start_ms ? (it->end_ms - it->start_ms) : 0, dur,
                      sizeof(dur));
      if (it->end_ms > it->start_ms) {
        sb_appendf(&line, "已思考 %s", dur);
      } else {
        sb_append(&line, "思考过程");
      }
    }
    if (it->text.len > 0) sb_appendf(&line, "  [%s]", it->expanded ? "-" : "+");
    lb = add_label(row, "t_dim", sb_str(&line));
    it->lb_meta = lb;
    y += label_layout(lb, PAD, y, inner_w);
    sb_free(&line);
    if (it->expanded && it->text.len > 0) {
      widget_t* well = view_create(row, 0, 0, 10, 10);
      widget_t* lb2;
      int32_t h;
      widget_use_style(well, "code_well");
      lb2 = add_label(well, "t_dim", sb_str(&it->text));
      h = label_layout(lb2, INNER_PAD, INNER_PAD, content_w - 2 * PAD - 2 * INNER_PAD);
      widget_move_resize(well, PAD, y + 6, content_w - 2 * PAD, h + 2 * INNER_PAD);
      y += h + 2 * INNER_PAD + 6;
    }
  } else if (it->type == IT_TOOL) {
    sb_t line;
    widget_t* lb;
    sb_init(&line);
    sb_appendf(&line, "%s %s", status_mark(it), it->tool == NULL ? "工具" : it->tool);
    if (it->meta.len > 0) sb_appendf(&line, " · %s", sb_str(&(it->meta)));
    if (it->status == ST_DONE && it->end_ms > it->start_ms) {
      char dur[64];
      format_duration(it->end_ms - it->start_ms, dur, sizeof(dur));
      sb_appendf(&line, " · %s", dur);
    }
    if (row_expandable(it)) sb_appendf(&line, "  [%s]", it->expanded ? "-" : "+");
    lb = add_label(row, "t_tool", sb_str(&line));
    it->lb_meta = lb;
    y += label_layout(lb, PAD, y, inner_w);
    sb_free(&line);

    if (it->expanded) {
      sb_t detail;
      widget_t* well;
      widget_t* lb2;
      int32_t h;
      sb_init(&detail);
      if (it->args.len > 0) {
        sb_append(&detail, "输入:\n");
        append_capped(&detail, sb_str(&(it->args)), 2000);
      }
      if (it->result.len > 0) {
        if (detail.len > 0) sb_append(&detail, "\n\n");
        sb_append(&detail, "结果:\n");
        append_capped(&detail, sb_str(&(it->result)), MAX_DETAIL_CHARS);
      }
      if (detail.len == 0) sb_append(&detail, "（无记录）");
      well = view_create(row, 0, 0, 10, 10);
      widget_use_style(well, "code_well");
      lb2 = add_label(well, "t_code", sb_str(&detail));
      h = label_layout(lb2, INNER_PAD, INNER_PAD, content_w - 2 * PAD - 2 * INNER_PAD);
      widget_move_resize(well, PAD, y + 6, content_w - 2 * PAD, h + 2 * INNER_PAD);
      y += h + 2 * INNER_PAD + 6;
      sb_free(&detail);
    }
  } else { /* IT_SYSTEM */
    widget_t* lb = add_label(row, "t_meta", sb_str(&it->text));
    it->lb_body = lb;
    y += label_layout(lb, PAD, y, inner_w);
  }

  it->row_h = y;
  return row_w;
}

void chat_init(chat_view_t* cv, widget_t* scroll, transcript_t* tr) {
  cv->scroll = scroll;
  cv->tr = tr;
  cv->width = scroll == NULL ? 600 : scroll->w;
  cv->total_h = 0;
  cv->follow = TRUE;
}

void chat_rebuild(chat_view_t* cv) {
  int32_t i;
  if (cv == NULL || cv->scroll == NULL || cv->tr == NULL) return;
  for (i = 0; i < cv->tr->n; i++) {
    cv->tr->v[i]->row = NULL;
    cv->tr->v[i]->dirty = TRUE;
  }
  chat_destroy_rows(cv->scroll);
  chat_layout(cv);
  /* 重新载入（切会话）后滚到最新一条；否则旧的 yoffset 会把列表顶到空白区域 */
  chat_scroll_to_bottom(cv);
}

void chat_set_width(chat_view_t* cv, int32_t width) {
  int32_t i;
  if (cv == NULL || width <= 0) return;
  if (cv->width == width) return;
  cv->width = width;
  for (i = 0; i < cv->tr->n; i++) cv->tr->v[i]->dirty = TRUE;
}

void chat_layout(chat_view_t* cv) {
  int32_t i;
  int32_t y = GAP;
  int32_t w = cv->width;
  int32_t col_w;
  int32_t col_x;
  bool_t changed = FALSE;

  if (cv == NULL || cv->scroll == NULL || cv->tr == NULL) return;
  /* 宽度可能刚变过（例如窗口最大化/还原）：先同步，保证所有行都按新宽度重排 */
  if (cv->scroll->w > 0 && cv->width != cv->scroll->w) chat_set_width(cv, cv->scroll->w);
  if (w <= 0) w = cv->scroll->w;
  w = cv->width;

  /* 行太长不好读：内容列居中，最宽 MAX_COL_W。 */
  col_w = tk_min(w - 2 * GAP, MAX_COL_W);
  col_x = GAP + (w - 2 * GAP - col_w) / 2;

  for (i = 0; i < cv->tr->n; i++) {
    item_t* it = cv->tr->v[i];
    widget_t* row = ensure_row(it, cv->scroll);
    if (row == NULL) continue;

    {
      int32_t row_w;
      if (it->dirty) {
        row_w = row_render(it, row, col_w);
        it->dirty = FALSE;
        changed = TRUE;
      } else {
        row_w = (it->type == IT_USER) ? it->row->w : col_w;
      }
      if (it->row_h <= 0) {
        /* 空行（例如没有内容的思考项）不显示 */
        widget_move_resize(row, col_x, y, 0, 0);
        continue;
      }
      {
        int32_t x = (it->type == IT_USER) ? (col_x + col_w - row_w) : col_x;
        widget_move_resize(row, x, y, row_w, it->row_h);
      }
    }
    y += it->row_h + GAP;
  }

  /* 移除不属于当前模型的行 */
  {
    widget_t* sv = cv->scroll;
    int32_t k;
    for (k = sv->children->size - 1; k >= 0; k--) {
      widget_t* child = WIDGET(sv->children->elms[k]);
      bool_t found = FALSE;
      for (i = 0; i < cv->tr->n; i++) {
        if (cv->tr->v[i]->row == child) {
          found = TRUE;
          break;
        }
      }
      if (!found && !is_bar(child)) {
        widget_destroy(child);
        changed = TRUE;
      }
    }
  }

  cv->total_h = y;
  if (cv->total_h < cv->scroll->h) cv->total_h = cv->scroll->h;
  scroll_view_set_virtual_h(cv->scroll, cv->total_h);

  if (cv->follow) chat_scroll_to_bottom(cv);
  log_debug("piGui: chat_layout n=%d total=%d h=%d yoff=%d\n", cv->tr->n, cv->total_h,
            cv->scroll->h, (int32_t)SCROLL_VIEW(cv->scroll)->yoffset);
  if (changed) widget_invalidate_force(cv->scroll, NULL);
  /* 行很多时仅靠上面的 invalidate 偶尔不重画，这里再强制刷一次 */
  widget_invalidate_force(cv->scroll, NULL);
  widget_invalidate(cv->scroll, NULL);
}

bool_t chat_at_bottom(chat_view_t* cv) {
  widget_t* sv;
  if (cv == NULL || cv->scroll == NULL) return TRUE;
  sv = cv->scroll;
  /* AWTK 约定：scroll_view 的 yoffset 是“往下滚了多少”，范围 0..virtual_h-h（正数）。 */
  return (SCROLL_VIEW(sv)->yoffset + sv->h) >= (cv->total_h - 24) ? TRUE : FALSE;
}

void chat_scroll_to_bottom(chat_view_t* cv) {
  widget_t* sv;
  if (cv == NULL || cv->scroll == NULL) return;
  sv = cv->scroll;
  if (cv->total_h > sv->h) {
    scroll_view_set_offset(sv, 0, cv->total_h - sv->h);
  } else {
    scroll_view_set_offset(sv, 0, 0);
  }
}
