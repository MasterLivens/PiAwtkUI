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
/* ---------- Markdown：用 md4c 解析（third_party/md4c，MIT） ----------
 * AWTK 没有 markdown 解析器，原来我自己写的 md_parse 会把段内换行拼掉，
 * 列表 / 表格 / 代码块看着全乱。md4c 是 CommonMark 完整实现（含 GFM 表格），
 * 事件流正好映射成“一块一 label”。会话里换行是语义的一部分，
 * 所以 SOFTBR 一律保留成 '\n'，不做 markdown 的“软换行合并”。 */
#ifdef WITH_MD4C
#include "md4c.h"

#define MD_MAX_LIST_LEVEL 6
#define MD_MAX_TABLE_COLS 12
#define MD_MAX_TABLE_CELLS 192
#define MD_MAX_TEXT 200000

enum { MD_KIND_PLAIN = 0, MD_KIND_PARA, MD_KIND_HEAD, MD_KIND_CODE, MD_KIND_LI, MD_KIND_QUOTE,
       MD_KIND_HR };

typedef struct _md_state {
  widget_t* row;
  widget_t** out_body;
  int32_t y;
  int32_t content_w;
  int32_t inner_w;
  sb_t text;
  int32_t kind;
  int32_t level;      /* 标题级别，或列表项缩进档 */
  int32_t quote;      /* 引用嵌套 */
  int32_t list_lvl;
  int32_t list_kind[MD_MAX_LIST_LEVEL]; /* 0=无序 1=有序 */
  int32_t ol_no[MD_MAX_LIST_LEVEL];
  bool_t in_table;
  bool_t in_cell;
  bool_t tbl_fail;
  int32_t cols;
  int32_t head_rows;
  int32_t ncell;
  int32_t col_align[MD_MAX_TABLE_COLS];
  sb_t cell[MD_MAX_TABLE_CELLS];
} md_state_t;

static const char* md_code_style(void) {
  return env_get("PIGUI_CODE_FONT_DEFAULT") != NULL ? "t_code_default" : "t_code";
}

static void md_emit(md_state_t* st, const char* style, int32_t indent_px) {
  widget_t* lb;
  int32_t x = PAD + indent_px;
  int32_t maxw = st->inner_w - indent_px;
  if (st->text.len == 0) return;
  lb = add_label(st->row, style, sb_str(&st->text));
  if (st->out_body != NULL && *st->out_body == NULL) *st->out_body = lb;
  st->y += label_layout(lb, x, st->y, maxw) + 6;
  sb_clear(&st->text);
}

static void md_emit_code(md_state_t* st) {
  widget_t* well;
  widget_t* lb;
  sb_t ind;
  int32_t h;
  if (st->text.len == 0) return;
  sb_init(&ind);
  code_text_keep_indent(sb_str(&st->text), &ind);
  well = view_create(st->row, 0, 0, 10, 10);
  widget_use_style(well, "code_well");
  lb = add_label(well, md_code_style(), sb_str(&ind));
  h = label_layout(lb, INNER_PAD, INNER_PAD, st->content_w - 2 * PAD - 2 * INNER_PAD);
  widget_move_resize(well, PAD, st->y, st->content_w - 2 * PAD, h + 2 * INNER_PAD);
  st->y += h + 2 * INNER_PAD + 6;
  sb_free(&ind);
  sb_clear(&st->text);
}

static void md_flush(md_state_t* st) {
  int32_t sc = (int32_t)(14 * chat_scale());
  switch (st->kind) {
    case MD_KIND_CODE:
      md_emit_code(st);
      break;
    case MD_KIND_HEAD:
      md_emit(st, st->level <= 3 ? "t_head" : "t_md", st->quote * sc);
      break;
    case MD_KIND_LI:
      md_emit(st, "t_md", st->level * sc);
      break;
    case MD_KIND_QUOTE:
      md_emit(st, "t_dim", st->quote * sc);
      break;
    case MD_KIND_HR:
      md_emit(st, "t_dim", 0);
      break;
    default:
      md_emit(st, "t_md", st->quote * sc);
      break;
  }
  st->kind = MD_KIND_PLAIN;
}

static int md_enter_block(MD_BLOCKTYPE type, void* detail, void* ud) {
  md_state_t* st = (md_state_t*)ud;
  switch (type) {
    case MD_BLOCK_QUOTE:
      md_flush(st);
      st->quote++;
      break;
    case MD_BLOCK_UL:
      md_flush(st);
      if (st->list_lvl < MD_MAX_LIST_LEVEL) {
        st->list_kind[st->list_lvl] = 0;
        st->list_lvl++;
      }
      break;
    case MD_BLOCK_OL: {
      MD_BLOCK_OL_DETAIL* d = (MD_BLOCK_OL_DETAIL*)detail;
      md_flush(st);
      if (st->list_lvl < MD_MAX_LIST_LEVEL) {
        st->list_kind[st->list_lvl] = 1;
        st->ol_no[st->list_lvl] = d != NULL ? (int32_t)d->start : 1;
        st->list_lvl++;
      }
      break;
    }
    case MD_BLOCK_LI: {
      MD_BLOCK_LI_DETAIL* d = (MD_BLOCK_LI_DETAIL*)detail;
      int32_t lvl = st->list_lvl > 0 ? st->list_lvl - 1 : 0;
      md_flush(st);
      st->kind = MD_KIND_LI;
      st->level = lvl + st->quote;
      if (d != NULL && d->is_task) {
        sb_append(&st->text, d->task_mark == ' ' ? "☐ " : "☑ ");
      } else if (lvl < MD_MAX_LIST_LEVEL && st->list_kind[lvl] == 1) {
        sb_appendf(&st->text, "%d. ", st->ol_no[lvl]++);
      } else {
        sb_append(&st->text, "\xe2\x80\xa2 ");
      }
      break;
    }
    case MD_BLOCK_H: {
      MD_BLOCK_H_DETAIL* d = (MD_BLOCK_H_DETAIL*)detail;
      md_flush(st);
      st->kind = MD_KIND_HEAD;
      st->level = d != NULL ? (int32_t)d->level : 1;
      break;
    }
    case MD_BLOCK_P:
      md_flush(st);
      st->kind = MD_KIND_PARA;
      break;
    case MD_BLOCK_CODE:
    case MD_BLOCK_HTML:
      md_flush(st);
      st->kind = MD_KIND_CODE;
      break;
    case MD_BLOCK_HR:
      md_flush(st);
      st->kind = MD_KIND_HR;
      sb_set(&st->text, "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80");
      md_flush(st);
      break;
    case MD_BLOCK_TABLE: {
      MD_BLOCK_TABLE_DETAIL* d = (MD_BLOCK_TABLE_DETAIL*)detail;
      md_flush(st);
      st->in_table = TRUE;
      st->tbl_fail = FALSE;
      st->ncell = 0;
      st->cols = d != NULL ? (int32_t)d->col_count : 0;
      st->head_rows = d != NULL ? (int32_t)d->head_row_count : 1;
      if (st->cols <= 0 || st->cols > MD_MAX_TABLE_COLS) st->tbl_fail = TRUE;
      break;
    }
    case MD_BLOCK_TH:
    case MD_BLOCK_TD: {
      MD_BLOCK_TD_DETAIL* d = (MD_BLOCK_TD_DETAIL*)detail;
      if (!st->in_table) break;
      if (st->ncell >= MD_MAX_TABLE_CELLS) {
        st->tbl_fail = TRUE;
        break;
      }
      st->in_cell = TRUE;
      sb_init(&st->cell[st->ncell]);
      if (st->cols > 0 && (st->ncell % st->cols) < MD_MAX_TABLE_COLS && d != NULL) {
        st->col_align[st->ncell % st->cols] = (int32_t)d->align;
      }
      break;
    }
    default:
      break;
  }
  return 0;
}

static void md_pad(sb_t* out, const char* s, int32_t w, int32_t align) {
  int32_t sw = utf8_disp_width(s);
  int32_t left = 0;
  int32_t right = 0;
  if (sw > w) sw = w;
  if (align == (int32_t)MD_ALIGN_RIGHT) {
    left = w - sw;
  } else if (align == (int32_t)MD_ALIGN_CENTER) {
    left = (w - sw) / 2;
    right = w - sw - left;
  } else {
    right = w - sw;
  }
  for (; left > 0; left--) sb_append_char(out, ' ');
  sb_append(out, s);
  for (; right > 0; right--) sb_append_char(out, ' ');
}

/* 表格列对齐按“实测像素宽”补空格，不按字符格数：
 * 单元格里 CJK 常常来自另一张 face，它的 advance 不是等宽拉丁的严格 2 倍，
 * 按字符格估算会整列错位。测量就用同一套样式 + 同一个回退链，量出来的就是画出来的。 */
static int32_t md_px(widget_t* row, const char* style, const char* s) {
  widget_t* lb;
  int32_t w = 0;
  if (s == NULL || *s == '\0') return 0;
  lb = add_label(row, style, s);
  if (lb == NULL) return 0;
  if (label_resize_to_content(lb, 0, 0xffff, 0, 0xffff) == RET_OK) w = lb->w;
  widget_destroy(lb);
  return w;
}

/* 单元格太宽就按格数截断（只在超长单元格上触发，估算够用）。 */
static char* md_cut_cell(const char* s, int32_t maxw, int32_t space_px) {
  const char* p = s;
  int32_t cells = 0;
  int32_t limit = space_px > 0 ? (int32_t)(maxw / space_px) : 0;
  char* out;
  while (*p != '\0' && cells < limit) {
    int32_t cw = utf8_disp_width(p);
    int32_t step = ((*p & 0xF0) == 0xE0) ? 3 : (((*p & 0xF0) == 0xF0) ? 4 : (((*p & 0xC0) == 0xC0) ? 2 : 1));
    p += step;
    cells += cw > 1 ? 2 : 1;
  }
  out = (char*)TKMEM_ALLOC((uint32_t)(p - s) + 1);
  if (out == NULL) return NULL;
  memcpy(out, s, (size_t)(p - s));
  out[p - s] = '\0';
  return out;
}

/* 表格横线：表头下面用 ┼ 十字（和 pi 的终端渲染一样，整张表是网格） */
static void md_hr(sb_t* buf, const int32_t* col_w, int32_t cols, int32_t dash_px, bool_t cross) {
  int32_t c = 0;
  for (c = 0; c < cols; c++) {
    int32_t k = (col_w[c] + dash_px / 2) / dash_px;
    for (; k > 0; k--) sb_append(buf, "\xe2\x94\x80");
    if (c + 1 < cols) {
      (void)cross; /* 表头那行也用 ┼：区分靠颜色/位置，不靠特殊十字（有的字体没有 ╂） */
      sb_append(buf, "\xe2\x94\x80\xe2\x94\xbc\xe2\x94\x80");
    }
  }
  sb_append_char(buf, '\n');
}

static void md_render_table(md_state_t* st) {
  int32_t i = 0;
  int32_t rows = st->cols > 0 ? st->ncell / st->cols : 0;
  int32_t col_w[MD_MAX_TABLE_COLS];
  int32_t avail = st->content_w - 2 * PAD - 2 * INNER_PAD;
  int32_t space_px;
  int32_t sep_px;
  int32_t dash_px;
  const char* style = md_code_style();
  bool_t fitted = TRUE;
  sb_t buf;
  widget_t* well;
  widget_t* lb;
  int32_t h;
  int32_t total = 0;
  sb_init(&buf);
  if (rows <= 0 || st->tbl_fail) {
    sb_free(&buf);
    return;
  }
  space_px = md_px(st->row, style, "0000");
  if (space_px > 0) space_px /= 4;
  sep_px = md_px(st->row, style, " \xe2\x94\x82 ");
  dash_px = md_px(st->row, style, "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80");
  if (dash_px > 0) dash_px /= 4;
  if (space_px <= 0) space_px = 1;
  if (dash_px <= 0) dash_px = space_px;
  for (i = 0; i < st->cols; i++) {
    int32_t r = 0;
    int32_t w = 0;
    for (r = 0; r < rows; r++) {
      int32_t cw = md_px(st->row, style, sb_str(&st->cell[r * st->cols + i]));
      if (cw > w) w = cw;
    }
    col_w[i] = tk_min(w, (int32_t)(avail * 0.45));
    total += col_w[i];
  }
  total += (st->cols - 1) * sep_px;
  if (total > avail) fitted = FALSE; /* 塞不下：不补齐，让它自然换行 */
  if (fitted) md_hr(&buf, col_w, st->cols, dash_px, FALSE); /* 顶部边框 */
  for (i = 0; i < rows; i++) {
    int32_t c = 0;
    for (c = 0; c < st->cols; c++) {
      const char* cell = sb_str(&st->cell[i * st->cols + c]);
      char* cut = NULL;
      int32_t cw = md_px(st->row, style, cell);
      int32_t pad = 0;
      if (cw > col_w[c]) {
        cut = md_cut_cell(cell, col_w[c], space_px);
        if (cut != NULL) {
          cell = cut;
          cw = md_px(st->row, style, cell);
        }
      }
      sb_append(&buf, cell);
      if (fitted && c + 1 < st->cols) {
        pad = (col_w[c] - cw + space_px / 2) / space_px;
        for (; pad > 0; pad--) sb_append_char(&buf, ' ');
      }
      if (c + 1 < st->cols) sb_append(&buf, " \xe2\x94\x82 ");
      TKMEM_FREE(cut);
    }
    sb_append_char(&buf, '\n');
    if (fitted) md_hr(&buf, col_w, st->cols, dash_px, i + 1 == st->head_rows);
  }
  well = view_create(st->row, 0, 0, 10, 10);
  widget_use_style(well, "code_well");
  lb = add_label(well, style, sb_str(&buf));
  h = label_layout(lb, INNER_PAD, INNER_PAD, avail);
  widget_move_resize(well, PAD, st->y, st->content_w - 2 * PAD, h + 2 * INNER_PAD);
  st->y += h + 2 * INNER_PAD + 6;
  sb_free(&buf);
}

static int md_leave_block(MD_BLOCKTYPE type, void* detail, void* ud) {
  md_state_t* st = (md_state_t*)ud;
  (void)detail;
  switch (type) {
    case MD_BLOCK_QUOTE:
      md_flush(st);
      if (st->quote > 0) st->quote--;
      break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
      md_flush(st);
      if (st->list_lvl > 0) st->list_lvl--;
      break;
    case MD_BLOCK_LI:
    case MD_BLOCK_P:
    case MD_BLOCK_H:
    case MD_BLOCK_CODE:
    case MD_BLOCK_HTML:
      md_flush(st);
      break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
      /* 注意别在这里 free：单元格里攒着正文，等整张表渲染完再释放。 */
      st->in_cell = FALSE;
      st->ncell++;
      break;
    case MD_BLOCK_TABLE: {
      int32_t k = 0;
      if (!st->tbl_fail) md_render_table(st);
      for (k = 0; k < st->ncell && k < MD_MAX_TABLE_CELLS; k++) sb_free(&st->cell[k]);
      st->in_table = FALSE;
      st->ncell = 0;
      break;
    }
    default:
      break;
  }
  return 0;
}

static int md_enter_span(MD_SPANTYPE type, void* detail, void* ud) {
  (void)type;
  (void)detail;
  (void)ud;
  return 0;
}

static int md_leave_span(MD_SPANTYPE type, void* detail, void* ud) {
  (void)type;
  (void)detail;
  (void)ud;
  return 0;
}

static int md_text(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* ud) {
  md_state_t* st = (md_state_t*)ud;
  if (st->text.len > MD_MAX_TEXT) return 0;
  if (type == MD_TEXT_SOFTBR || type == MD_TEXT_BR) {
    /* 会话里换行有意义：保留（表格单元格里换成空格，别让一行断掉） */
    if (st->in_cell && st->ncell < MD_MAX_TABLE_CELLS) {
      sb_append_char(&st->cell[st->ncell], ' ');
    } else {
      sb_append_char(&st->text, '\n');
    }
    return 0;
  }
  if (type == MD_TEXT_NULLCHAR) {
    if (st->in_cell && st->ncell < MD_MAX_TABLE_CELLS) sb_append_char(&st->cell[st->ncell], ' ');
    else sb_append_char(&st->text, ' ');
    return 0;
  }
  if (text == NULL || size == 0) return 0;
  if (st->in_cell && st->ncell < MD_MAX_TABLE_CELLS) {
    sb_append_n(&st->cell[st->ncell], text, (size_t)size);
  } else {
    sb_append_n(&st->text, text, (size_t)size);
  }
  return 0;
}

static int32_t chat_render_markdown(widget_t* row, const char* text, int32_t y, int32_t content_w,
                                    int32_t inner_w, widget_t** out_body) {
  static MD_PARSER s_parser;
  md_state_t st;
  uint32_t i = 0;
  if (text == NULL) return y;
  memset(&s_parser, 0, sizeof(s_parser));
  s_parser.abi_version = 0;
  s_parser.flags = MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH | MD_FLAG_TASKLISTS |
                   MD_FLAG_PERMISSIVEAUTOLINKS;
  s_parser.enter_block = md_enter_block;
  s_parser.leave_block = md_leave_block;
  s_parser.enter_span = md_enter_span;
  s_parser.leave_span = md_leave_span;
  s_parser.text = md_text;
  memset(&st, 0, sizeof(st));
  st.row = row;
  st.out_body = out_body;
  st.y = y;
  st.content_w = content_w;
  st.inner_w = inner_w;
  sb_init(&st.text);
  md_parse(text, (MD_SIZE)strlen(text), &s_parser, &st);
  md_flush(&st);
  sb_free(&st.text);
  for (i = 0; i < (uint32_t)st.ncell && i < MD_MAX_TABLE_CELLS; i++) sb_free(&st.cell[i]);
  return st.y;
}
#endif /* WITH_MD4C */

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
#ifdef WITH_MD4C
    if (it->settled) {
      widget_t* body = NULL;
      y = chat_render_markdown(row, sb_str(&it->text), y, content_w, inner_w, &body);
      it->lb_body = body;
    } else {
      widget_t* lb = add_label(row, "t_md", sb_str(&it->text));
      it->lb_body = lb;
      y += label_layout(lb, PAD, y, inner_w);
    }
#else
    widget_t* lb = add_label(row, "t_md", sb_str(&it->text));
    it->lb_body = lb;
    y += label_layout(lb, PAD, y, inner_w);
#endif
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
