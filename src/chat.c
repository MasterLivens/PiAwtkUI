/**
 * \file chat.c
 */
#include "chat.h"
#include "i18n.h"
#include "style_scale.h"
#include "fonts.h"
#include "highlight.h"
#include "clip.h"
#include "imgview.h"
#include "util.h"
#include <cJSON.h>
// 提问卡片的选项列表就是 JSON 数组（见 IT_QUESTION）
/* label 的折行就是拿这个算的（header-only），选区要算到字一级就得用同一套，
   自己另写一套折行必然跟画出来的对不上。 */
#include "base/line_parser.h"

/* 聊天区拖选复制（实现在“============ 文字选择 ============”那一节）：
   label 一建出来就得挂上选区绘制/销毁钩子，所以先往前声明。 */
static ret_t on_leaf_before_paint(void* ctx, event_t* e);
static ret_t on_leaf_destroy(void* ctx, event_t* e);
static void leaf_tag(widget_t* w);
static bool_t sel_debug_on(void);
static void sel_invalidate(void);
static widget_t* leaf_by_key(int64_t key);
typedef struct _code_paint_ctx_t code_paint_ctx_t; /* 真定义在下面，这里先挂上 */
static void code_paint_selection(widget_t* cvw, canvas_t* c, code_paint_ctx_t* pc);
static int32_t leaf_font_px(widget_t* w, char* out_name, size_t cap, font_t** out_font);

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
    case IT_QUESTION: return "row_question";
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
  /* AWTK 的 children 是懒建的（awtk/src/base/widget.c:1182）：XML 里那个 scroll_view 没写子控件
     时 children 就是 NULL，不是空表。以前界面上永远有个 scroll_bar 挂在里面所以没踩到，
     现在滚动条挪到外面了（见 main.xml 那条注释），这里不判就直接崩。 */
  if (sv == NULL || sv->children == NULL) return;
  for (k = (int32_t)sv->children->size - 1; k >= 0; k--) {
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

static chat_question_hook_t s_question_hook = NULL;

void chat_set_question_hook(chat_question_hook_t hook) {
  s_question_hook = hook;
}

static chat_image_open_hook_t s_image_open_hook = NULL;

void chat_set_image_open_hook(chat_image_open_hook_t hook) {
  s_image_open_hook = hook;
}

static chat_fork_hook_t s_fork_hook = NULL;
static transcript_t* s_tr = NULL;
static bool_t is_blank_sb(const sb_t* s);

void chat_set_fork_hook(chat_fork_hook_t hook) {
  s_fork_hook = hook;
}

static ret_t on_fork_btn_click(void* ctx, event_t* e) {
  item_t* it = (item_t*)ctx;
  (void)e;
  if (it != NULL && s_fork_hook != NULL) s_fork_hook(it);
  return RET_STOP;
}

/* 这条助手回复是不是它那一轮的最后一条 LLM 文字回复？
   判据：从它往后直到下一条用户消息/转录末尾，没有**另一条非空助手文字回复**。
   中间阶段汇报后面还会再出一条最终回复 → 不是最后一条，不挂 Fork；
   最终回复后面可能还跟着同一条消息里的思考项（Thinking process）或工具项，
   但这些不代表还有后续回答，仍然算最后一条，要挂 Fork。 */
static bool_t row_is_turn_final_assistant(const item_t* it) {
  int32_t i, idx = -1;
  if (it == NULL || s_tr == NULL) return FALSE;
  for (i = 0; i < s_tr->n; i++) {
    if (s_tr->v[i] == it) {
      idx = i;
      break;
    }
  }
  if (idx < 0) return FALSE;
  for (i = idx + 1; i < s_tr->n; i++) {
    const item_t* nx = s_tr->v[i];
    if (nx == NULL) continue;
    if (nx->type == IT_USER) return TRUE;
    if (nx->type == IT_ASSISTANT && !is_blank_sb(&(nx->text))) return FALSE;
  }
  return TRUE;
}

/* 缩略图：自绘控件（list_item 只负责可点和底色），按需从 imgview 的缓存拿 bitmap 画。 */
static ret_t on_thumb_paint(void* ctx, event_t* e) {
  widget_t* w = WIDGET(e->target);
  paint_event_t* pe = paint_event_cast(e);
  const char* path = w == NULL ? NULL : widget_get_prop_str(w, "imgpath", NULL);
  (void)ctx;
  if (w == NULL || pe == NULL || pe->c == NULL || path == NULL) return RET_OK;
  {
    bitmap_t* bmp = img_file_bitmap(path, NULL, NULL);
    if (bmp != NULL) {
      img_draw_fit(pe->c, bmp, (int32_t)(2 * s_chat_scale), (int32_t)(2 * s_chat_scale),
                   w->w - (int32_t)(4 * s_chat_scale), w->h - (int32_t)(4 * s_chat_scale), FALSE);
    }
  }
  return RET_OK;
}

static int32_t s_thumb_down_x = 0;
static int32_t s_thumb_down_y = 0;
static widget_t* s_thumb_down_w = NULL;

static ret_t on_thumb_down(void* ctx, event_t* e) {
  pointer_event_t* pe = pointer_event_cast(e);
  (void)ctx;
  s_thumb_down_w = WIDGET(e->target);
  if (pe != NULL) {
    s_thumb_down_x = pe->x;
    s_thumb_down_y = pe->y;
  }
  return RET_OK;
}

static ret_t on_thumb_click(void* ctx, event_t* e) {
  widget_t* w = WIDGET(e->target);
  pointer_event_t* pe = pointer_event_cast(e);
  const char* path = w == NULL ? NULL : widget_get_prop_str(w, "imgpath", NULL);
  (void)ctx;
  if (w == NULL || w != s_thumb_down_w) return RET_OK;
  s_thumb_down_w = NULL;
  if (pe != NULL) {
    int32_t dx = pe->x - s_thumb_down_x;
    int32_t dy = pe->y - s_thumb_down_y;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    if (dx > 12 || dy > 12) return RET_OK;
  }
  if (path != NULL && s_image_open_hook != NULL) s_image_open_hook(path);
  return RET_STOP;
}

static ret_t on_question_opt_click(void* ctx, event_t* e) {
  item_t* it = (item_t*)ctx;
  widget_t* w = WIDGET(e->target);
  const char* idx_s;
  const char* qtext;
  int32_t idx = -1;
  if (it == NULL || w == NULL) return RET_OK;
  idx_s = widget_get_prop_str(w, "qidx", NULL);
  if (idx_s != NULL) idx = atoi(idx_s);
  qtext = widget_get_prop_str(w, "qtext", NULL);
  if (s_question_hook != NULL) {
    if (qtext != NULL) {
      s_question_hook(it, idx, qtext);
    } else {
      char text[512] = {0};
      widget_get_text_utf8(w, text, sizeof(text));
      s_question_hook(it, idx, text);
    }
  }
  return RET_STOP;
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

static ret_t on_group_click(void* ctx, event_t* e) {
  item_t* it = (item_t*)ctx;
  (void)e;
  if (it == NULL) return RET_OK;
  it->group_open = it->group_open ? FALSE : TRUE;
  it->group_toggled = TRUE;
  it->group_sig = 0;
  chat_notify_dirty();
  return RET_STOP;
}

static widget_t* add_label(widget_t* parent, const char* style, const char* text) {
  widget_t* lb = label_create(parent, 0, 0, 10, 10);
  if (lb == NULL) return NULL;
  /* 选区用：标成“可选文本叶子”，并挂上“文字背面画选区底”和“销毁时清选区”。 */
  leaf_tag(lb);
  widget_on(lb, EVT_BEFORE_PAINT, on_leaf_before_paint, NULL);
  widget_on(lb, EVT_DESTROY, on_leaf_destroy, NULL);
  /* 字体回退现在由 src/fonts.c 的“回退链”逐字做（default / mono 都是链），
   * 这里不再按内容切样式；只把“任何字体都画不出来”的码点剔掉，免得出现空白/方框。 */
  widget_use_style(lb, style);
  style_scale_visit(lb); /* 行距按当前比例覆盖（字号由 AWTK 按 DPI 换算，见 style_scale.h） */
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
  if (s_layout_debug < 0) {
    char* e = platform_get_env("PIGUI_LAYOUT_DEBUG");
    s_layout_debug = e != NULL ? 1 : 0;
    if (e != NULL) TKMEM_FREE(e);
  }
  return s_layout_debug == 1;
}

static void layout_debug_dump(widget_t* lb, int32_t x, int32_t y, int32_t max_w) {
  char head[64];
  if (!layout_debug_on()) return;
  /* lb->text.str 是 wchar_t*：以前当 char* 直接 %.24s 打，中文打出来是乱码/截半字符 */
  head[0] = '\0';
  widget_get_text_utf8(lb, head, sizeof(head));
  log_warn("piGui: 排版 x=%d y=%d max_w=%d -> w=%d h=%d | %.24s\n", x, y, max_w, lb->w, lb->h,
           head);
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
    /* 不能只凭首字节判长：末尾截断的多字节序列会让 p 跳过 \0 读到堆外。
     * 逐字节确认续字节 (b & 0xC0) == 0x80，否则按实际能用的字节走。 */
    const unsigned char* b = (const unsigned char*)p;
    int32_t want = (b[0] >= 0xF0) ? 4 : ((b[0] >= 0xE0) ? 3 : ((b[0] >= 0xC0) ? 2 : 1));
    int32_t k = 1;
    while (k < want && (b[k] & 0xC0) == 0x80) k++; /* \0 不是续字节，自然停 */
    sb_append_n(out, p, (size_t)k);
    p += k;
    chars++;
  }
  if (*p != '\0') {
    sb_append(out, "\n");
    sb_append(out, TR("… (truncated)"));
  }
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

/* 行内样式（**粗体** / `代码` / 链接 / ~~删除~~）：一段文字用哪个样式画。
 * AWTK 的 label 一个控件只能一个样式，所以带样式的段落按样式切成若干段，
 * 每段一个 label，自己按实测像素宽排到同一行（换行也自己判）。 */
enum { RUN_PLAIN = 0, RUN_BOLD, RUN_EM, RUN_CODE, RUN_LINK, RUN_STRIKE, RUN_MARKER, RUN_N };
#define MD_MAX_RUNS 96
#define MD_MAX_SPAN 8
#define MD_MAX_PIECE 256 /* 宽屏下中文一行可达百余 piece：64 会丢字（满了也已有折行兑底） */
#define MD_MAX_CELL_SPANS 512

typedef struct _md_cell_span {
  uint16_t cell;
  uint16_t off;
  uint16_t len;
  uint8_t kind; /* hl_tok_kind_t */
} md_cell_span_t;

typedef struct _md_run {
  sb_t s;
  int32_t style; /* RUN_* */
} md_run_t;

enum { MD_KIND_PLAIN = 0, MD_KIND_PARA, MD_KIND_HEAD, MD_KIND_CODE, MD_KIND_LI, MD_KIND_QUOTE,
       MD_KIND_HR };

typedef struct _md_state {
  widget_t* row;
  widget_t** out_body;
  int32_t y;
  int32_t content_w;
  int32_t inner_w;
  int32_t pad;
  bool_t dim_base;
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
  md_cell_span_t cell_sp[MD_MAX_CELL_SPANS];
  int32_t n_cell_sp;
  md_run_t run[MD_MAX_RUNS];
  int32_t nrun;
  int32_t span[MD_MAX_SPAN];
  int32_t span_n;
  widget_t* meas[RUN_N]; /* 量宽度用的隐藏 label，一种样式一个（只用来解析 astyle） */
  const char* meas_style[RUN_N]; /* 当初建它时用的样式；base 换了要重套样式 */
  font_t* meas_font[RUN_N];      /* 缓存解析好的 font_t*，避免每字重走 widget/style */
  int32_t meas_px[RUN_N];        /* 缓存实际渲染像素字号 */
  int32_t meas_asc[RUN_N];       /* 缓存基线高度 ascent，md_line_flush 直接 O(1) 读取 */
  int32_t meas_h[RUN_N];         /* 缓存单行基准高度 */
  int32_t meas_ml[RUN_N];        /* 缓存左 margin，免去行内每个 label 重复 label_resize_to_content */
  int32_t meas_mr[RUN_N];        /* 缓存右 margin */
  int16_t meas_ascii[RUN_N][128]; /* ASCII 单字 advance 缓存（-1=未缓存） */
  char code_lang[32]; /* 当前代码块语言（md4c MD_BLOCK_CODE_DETAIL::lang） */
} md_state_t;

static int32_t s_piece_debug = -1;
static bool_t piece_debug_on(void) {
  if (s_piece_debug < 0) {
    char* e = platform_get_env("PIGUI_PIECE_DEBUG");
    s_piece_debug = e != NULL ? 1 : 0;
    if (e != NULL) TKMEM_FREE(e);
  }
  return s_piece_debug == 1;
}

static const char* md_code_style(void) {
  /* 只读一次，结果缓存：以前每选一次代码样式就泄一个 env_get 的新串 */
  static int s_code_style = -1;
  if (s_code_style < 0) {
    char* e = platform_get_env("PIGUI_CODE_FONT_DEFAULT");
    s_code_style = e != NULL ? 1 : 0;
    if (e != NULL) TKMEM_FREE(e);
  }
  return s_code_style == 1 ? "t_code_default" : "t_code";
}

static void md_emit(md_state_t* st, const char* style, int32_t indent_px) {
  widget_t* lb;
  int32_t x = st->pad + indent_px;
  int32_t maxw = st->inner_w - indent_px;
  if (st->text.len == 0) return;
  lb = add_label(st->row, style, sb_str(&st->text));
  if (st->out_body != NULL && *st->out_body == NULL) *st->out_body = lb;
  st->y += label_layout(lb, x, st->y, maxw) + 6;
  sb_clear(&st->text);
}

/* ---------- 自绘语法高亮代码块（整块仅 1 个 view，不建几百个 label） ---------- */
/* 软折行后“画出来的一行”。一条软折行在 doc->text 里总是一段连续字节
   （真换行符自己就在里面），所以记下字节区间就能回到原文。 */
typedef struct _code_vis_t {
  uint32_t off;    /* 在 doc->text 里的起始字节 */
  uint32_t len;    /* 字节长度（不含行尾换行符） */
  int32_t y;       /* 相对 code_view 顶部的 y */
  uint32_t doc_line; /* 属于 doc 里的第几个硬行（拼选中文本时要不要补 \n） */
} code_vis_t;

struct _code_paint_ctx_t {
  hl_doc_t* doc;
  char font_name[32];
  int32_t base_font_size;
  int32_t line_h;
  int32_t max_w;
  /* 选区/命中测试用：code_measure_doc 折行时顺手记下的视觉行表（和行高同源） */
  code_vis_t* vis;
  int32_t n_vis;
  int32_t vis_cap;
  int32_t font_px; /* 折算后的真像素字号（量字宽要用这个） */
};

static ret_t on_code_destroy(void* ctx, event_t* e) {
  code_paint_ctx_t* c = (code_paint_ctx_t*)ctx;
  if (e != NULL) chat_clear_selection_for(WIDGET(e->target));
  if (c != NULL) {
    hl_doc_free(c->doc);
    TKMEM_FREE(c->vis);
    TKMEM_FREE(c);
  }
  return RET_OK;
}

static font_t* code_font_of(code_paint_ctx_t* pc);
static int32_t code_measure_wstr(font_t* font, int32_t px, const wchar_t* wbuf, uint32_t wlen);

/* 绘制已折好行的单段着色文本（不做二次折行二分测宽，彻底消除滚屏卡顿） */
static void code_draw_slice(canvas_t* c, font_t* font, int32_t font_px, const char* s, uint32_t len,
                            uint8_t kind, int32_t* px, int32_t y) {
  wchar_t wbuf[256];
  uint32_t off = 0;
  if (len == 0) return;
  canvas_set_text_color(c, hl_color(kind));
  while (off < len) {
    uint32_t chunk = len - off;
    char tmp[255];
    uint32_t wlen = 0;
    if (chunk > sizeof(tmp) - 1) {
      chunk = (uint32_t)(sizeof(tmp) - 1);
      while (chunk > 1 && (((unsigned char)s[off + chunk]) & 0xC0) == 0x80) chunk--;
    }
    memcpy(tmp, s + off, chunk);
    tmp[chunk] = '\0';
    tk_utf8_to_utf16(tmp, wbuf, (uint32_t)(sizeof(wbuf) / sizeof(wbuf[0])));
    wlen = (uint32_t)wcslen(wbuf);
    if (wlen > 0) {
      canvas_draw_text(c, wbuf, wlen, (xy_t)(*px), (xy_t)y);
      *px += (font != NULL) ? code_measure_wstr(font, font_px, wbuf, wlen)
                            : (int32_t)(canvas_measure_text(c, wbuf, wlen) + 0.5f);
    }
    off += chunk;
  }
}

static ret_t on_code_paint(void* ctx, event_t* e) {
  code_paint_ctx_t* pc = (code_paint_ctx_t*)ctx;
  paint_event_t* pe = paint_event_cast(e);
  canvas_t* c = pe != NULL ? pe->c : NULL;
  font_t* font = NULL;
  rect_t clip;
  int32_t vis_top = -0x3FFFFFFF;
  int32_t vis_bot = 0x3FFFFFFF;
  int32_t lo = 0, hi = 0, vi = 0;
  if (pc == NULL || pc->doc == NULL || c == NULL || pc->n_vis <= 0) return RET_OK;
  /* 视觉行级视口裁剪：即使单行超长 JSON 折成几百条视觉行，滚屏每帧也只画屏幕内可见的那几十条，
   * 且完全复用 code_measure_doc 算好的折行结果，绘制期零二分测宽。 */
  canvas_get_clip_rect(c, &clip);
  if (clip.h > 0) {
    vis_top = (int32_t)clip.y - (int32_t)c->oy;
    vis_bot = vis_top + (int32_t)clip.h;
  }
  /* 选区底先画，字盖在上面（自绘控件，层次自己定） */
  code_paint_selection(WIDGET(e->target), c, pc);
  canvas_set_font(c, pc->font_name, (font_size_t)pc->base_font_size);
  font = code_font_of(pc);

  /* 二分定位第一条底部进入视口的视觉行 */
  lo = 0;
  hi = pc->n_vis;
  while (lo < hi) {
    int32_t mid = lo + (hi - lo) / 2;
    if (pc->vis[mid].y + pc->line_h <= vis_top) lo = mid + 1;
    else hi = mid;
  }
  for (vi = lo; vi < pc->n_vis; vi++) {
    const code_vis_t* v = pc->vis + vi;
    const hl_line_t* ln;
    uint32_t v0, v1, si;
    int32_t x = 0;
    if (v->y >= vis_bot) break;
    if (v->doc_line >= pc->doc->n_lines) continue;
    ln = pc->doc->lines + v->doc_line;
    v0 = v->off;
    v1 = v->off + v->len;
    for (si = 0; si < ln->count; si++) {
      const hl_span_t* sp = pc->doc->spans + (ln->first + si);
      uint32_t s0, s1;
      if (sp->off + sp->len <= v0) continue;
      if (sp->off >= v1) break;
      s0 = sp->off > v0 ? sp->off : v0;
      s1 = (sp->off + sp->len) < v1 ? (sp->off + sp->len) : v1;
      code_draw_slice(c, font, pc->font_px, pc->doc->text + s0, s1 - s0, sp->kind, &x, v->y);
    }
  }
  return RET_OK;
}

static float_t chat_dpr(void) {
  if (system_info() != NULL && system_info()->device_pixel_ratio > 0.0f) {
    return system_info()->device_pixel_ratio;
  }
  return 1.0f;
}

static int32_t code_measure_wstr(font_t* font, int32_t px, const wchar_t* wbuf, uint32_t wlen) {
  uint32_t i;
  int32_t tw = 0;
  bool_t fast = TRUE;
  if (font == NULL || wbuf == NULL || wlen == 0) return 0;
  /* 快速路径：纯 BMP 且无代理对/组合符时直接查字模 advance，免去 glyphs_t 堆分配 */
  for (i = 0; i < wlen; i++) {
    uint32_t c = (uint32_t)wbuf[i];
    if ((c >= 0xD800 && c <= 0xDFFF) || (c >= 0x0300 && c <= 0x036F) || c == 0x200D ||
        c == 0xFE0F) {
      fast = FALSE;
      break;
    }
  }
  if (fast) {
    glyph_t g;
    float_t dpr = chat_dpr();
    for (i = 0; i < wlen; i++) {
      g.advance = 0;
      /* 空格等无墨迹字符：font_ft_get_glyph 会填好真实的 g.advance，但因 data==NULL 返回 RET_NOT_FOUND */
      if (font_get_glyph(font, wbuf[i], (font_size_t)px, &g) == RET_OK || g.advance > 0) {
        tw += (int32_t)g.advance;
      } else {
        tw += tk_roundi((float_t)((wbuf[i] > 0xFF) ? px : (px / 2)) * dpr);
      }
    }
    return tk_roundi((float_t)tw / dpr);
  }
  {
    glyphs_t gs;
    if (font_init_glyphs(font, &gs, wbuf, wlen, (font_size_t)px, NULL) == RET_OK) {
      tw = (int32_t)(glyphs_measure(&gs, 0, glyphs_get_length(&gs)) + 0.5f);
      glyphs_deinit(&gs);
    }
  }
  return tw;
}

/* wbuf 下标 → chunk 里的字节偏移（一个码点不管 UTF-16 占几个 wchar 都指向它起始字节）。
   末尾填 nbytes 当哨兵，所以 w2b[wlen] 能直接拿来算“这一段到 chunk 尾”的字节数。 */
static void build_w2b(const char* tmp, uint32_t nbytes, uint16_t* w2b, uint32_t cap) {
  uint32_t i = 0;
  uint32_t w = 0;
  while (i < nbytes && w + 2 < cap) {
    unsigned char b = (unsigned char)tmp[i];
    uint32_t n = (b >= 0xF0) ? 4 : ((b >= 0xE0) ? 3 : ((b >= 0xC0) ? 2 : 1));
    if (i + n > nbytes) n = 1; /* 截断的多字节序列：按一字节走，别跑出去了 */
    w2b[w++] = (uint16_t)i;
    if (n >= 4) w2b[w++] = (uint16_t)i; /* 代理对占两个 wchar */
    i += n;
  }
  while (w < cap) w2b[w++] = (uint16_t)nbytes; /* 填平：编码对不上时也不会读到未初始化 */
}

static void code_vis_add(code_paint_ctx_t* pc, uint32_t off, uint32_t len, int32_t y,
                         uint32_t doc_line) {
  code_vis_t* v;
  int32_t cap;
  if (pc == NULL || len == 0) return;
  if (pc->n_vis >= pc->vis_cap) {
    cap = pc->vis_cap == 0 ? 64 : pc->vis_cap * 2;
    v = (code_vis_t*)TKMEM_REALLOCT(code_vis_t, pc->vis, (size_t)cap);
    if (v == NULL) return;
    pc->vis = v;
    pc->vis_cap = cap;
  }
  pc->vis[pc->n_vis].off = off;
  pc->vis[pc->n_vis].len = len;
  pc->vis[pc->n_vis].y = y;
  pc->vis[pc->n_vis].doc_line = doc_line;
  pc->n_vis++;
}

/* 正在积累的那一条视觉行：字节往后接 */
static void code_vis_note(code_paint_ctx_t* pc, uint32_t off, uint32_t len, int32_t y, uint32_t* s,
                          uint32_t* e, bool_t* open) {
  if (pc == NULL || len == 0) return;
  if (!*open) {
    *open = TRUE;
    *s = off;
  }
  *e = off + len;
  (void)y;
}

static void code_vis_flush(code_paint_ctx_t* pc, uint32_t* s, uint32_t* e, bool_t* open, int32_t y,
                           uint32_t doc_line) {
  if (pc == NULL || !*open) return;
  code_vis_add(pc, *s, *e - *s, y, doc_line);
  *open = FALSE;
}

/* 读取 t_code 的字体/字号/行距，并估算软折行后的总高度（与 on_code_paint 口径一致） */
static int32_t code_measure_doc(widget_t* parent, const char* style_name, const hl_doc_t* doc,
                                int32_t max_w, char* out_font, size_t font_cap, int32_t* out_fs,
                                int32_t* out_lh, code_paint_ctx_t* pc) {
  widget_t* probe = add_label(parent, style_name, "Ag");
  const char* fname = "default";
  int32_t fsize = 15;
  int32_t lgap = 4;
  int32_t lh = 22;
  font_manager_t* fm = font_manager();
  font_t* font = NULL;
  int32_t px = 15;
  uint32_t total_vis_lines = 0;
  uint32_t li = 0;

  if (probe != NULL) {
    style_t* st = NULL;
    label_resize_to_content(probe, 0, 0xffff, 0, 0xffff);
    st = probe->astyle;
    if (st != NULL) {
      const char* fn = style_get_str(st, STYLE_ID_FONT_NAME, NULL);
      if (fn != NULL && fn[0] != '\0') fname = fn;
      fsize = style_get_int(st, STYLE_ID_FONT_SIZE, 15);
      lgap = style_get_int(st, "line_gap", 4);
    }
    widget_destroy(probe);
  }
  tk_strncpy_s(out_font, font_cap, fname, strlen(fname));
  *out_fs = fsize;

  if (fm != NULL) {
    const char* fixed = system_info_fix_font_name(fname);
    font = font_manager_get_font(fm, fixed, (font_size_t)fsize);
    if (font != NULL) {
      float_t base = (float_t)fsize;
      if (font_manager_get_standard_font_size(fm)) {
        font_vmetrics_t vm0 = font_get_vmetrics(font, (font_size_t)fsize);
        if (vm0.units_per_em > 0 && vm0.font_ascender > vm0.font_descender) {
          base = (float_t)fsize * (float_t)(vm0.font_ascender - vm0.font_descender) /
                 (float_t)vm0.units_per_em;
        }
      }
      px = tk_roundi(system_info()->font_scale * base);
      if (px < 1) px = 1;
      if (px > 0xFFFF) px = 0xFFFF;
      {
        font_vmetrics_t vm = font_get_vmetrics(font, (font_size_t)px);
        int32_t fh = (int32_t)(vm.ascent - vm.descent);
        if (fh > 0) lh = fh + lgap;
      }
    }
  }
  if (lh < 14) lh = 14;
  *out_lh = lh;
  if (pc != NULL) pc->font_px = px;

  /* 按每行实际文本宽度计算软折行后的可见行数；顺手把每个视觉行记进 pc->vis
     （选区、命中测试与绘制共用同一次折行，y 必须是整块绝对纵坐标）。 */
  for (li = 0; li < doc->n_lines; li++) {
    const hl_line_t* ln = doc->lines + li;
    int32_t x = 0;
    uint32_t rows = 1;
    uint32_t si = 0;
    uint32_t vl_s = 0;
    uint32_t vl_e = 0;
    bool_t vl_open = FALSE;
    for (si = 0; si < ln->count; si++) {
      const hl_span_t* sp = doc->spans + (ln->first + si);
      uint32_t off = 0;
      while (off < sp->len) {
        uint32_t chunk = sp->len - off;
        char tmp[255];
        wchar_t wbuf[256];
        uint16_t w2b[258];
        uint32_t wlen = 0;
        uint32_t pos = 0;
        if (chunk > sizeof(tmp) - 1) {
          chunk = (uint32_t)(sizeof(tmp) - 1);
          while (chunk > 1 && (((unsigned char)doc->text[sp->off + off + chunk]) & 0xC0) == 0x80)
            chunk--;
        }
        memcpy(tmp, doc->text + sp->off + off, chunk);
        tmp[chunk] = '\0';
        tk_utf8_to_utf16(tmp, wbuf, (uint32_t)(sizeof(wbuf) / sizeof(wbuf[0])));
        wlen = (uint32_t)wcslen(wbuf);
        build_w2b(tmp, chunk, w2b, (uint32_t)(sizeof(w2b) / sizeof(w2b[0])));
        while (pos < wlen) {
          uint32_t rem = wlen - pos;
          int32_t tw = code_measure_wstr(font, px, wbuf + pos, rem);
          if (max_w <= 0 || x + tw <= max_w) {
            x += tw;
            code_vis_note(pc, sp->off + off + w2b[pos], (uint32_t)w2b[wlen] - w2b[pos],
                          (int32_t)(rows - 1) * lh, &vl_s, &vl_e, &vl_open);
            break;
          }
          {
            int32_t avail = max_w - x;
            uint32_t lo = 0;
            uint32_t hi = rem;
            uint32_t take = 0;
            while (lo < hi) {
              uint32_t mid = lo + (hi - lo + 1u) / 2u;
              if (code_measure_wstr(font, px, wbuf + pos, mid) <= avail) lo = mid;
              else hi = mid - 1u;
            }
            take = lo;
            if (take > 0 && take < rem && wbuf[pos + take - 1] >= 0xD800 &&
                wbuf[pos + take - 1] <= 0xDBFF) {
              take--;
            }
            if (take == 0) {
              if (x > 0) {
                code_vis_flush(pc, &vl_s, &vl_e, &vl_open,
                               (int32_t)(total_vis_lines + rows - 1) * lh, li);
                x = 0;
                rows++;
                continue;
              }
              take = 1;
              if (rem >= 2 && wbuf[pos] >= 0xD800 && wbuf[pos] <= 0xDBFF) take = 2;
            }
            {
              uint32_t p0 = pos;
              pos += take;
              code_vis_note(pc, sp->off + off + w2b[p0], (uint32_t)w2b[pos] - w2b[p0],
                            (int32_t)(total_vis_lines + rows - 1) * lh, &vl_s, &vl_e, &vl_open);
            }
            if (pos < wlen) {
              code_vis_flush(pc, &vl_s, &vl_e, &vl_open,
                             (int32_t)(total_vis_lines + rows - 1) * lh, li);
              x = 0;
              rows++;
            } else {
              x += code_measure_wstr(font, px, wbuf + pos - take, take);
            }
          }
        }
        off += chunk;
      }
    }
    code_vis_flush(pc, &vl_s, &vl_e, &vl_open, (int32_t)(total_vis_lines + rows - 1) * lh, li);
    total_vis_lines += rows;
  }
  if (total_vis_lines == 0) total_vis_lines = 1;
  return (int32_t)(total_vis_lines * (uint32_t)lh);
}

/* 通用自绘高亮视图工厂：整块/整行只建 1 个 view，EVT_PAINT 逐 token 上色，EVT_DESTROY 释放 doc。
 * sensitive=FALSE 使点击穿透给父行（例如 IT_TOOL 点击展开/收起）。 */
static widget_t* code_create_view(widget_t* parent, const char* style_name, hl_doc_t* doc,
                                  int32_t x, int32_t y, int32_t max_w, int32_t* out_h) {
  code_paint_ctx_t* pc = NULL;
  widget_t* cv = NULL;
  int32_t h = 0;
  if (out_h != NULL) *out_h = 0;
  if (parent == NULL || doc == NULL || max_w <= 0) {
    hl_doc_free(doc);
    return NULL;
  }
  pc = (code_paint_ctx_t*)TKMEM_ZALLOC(code_paint_ctx_t);
  if (pc == NULL) {
    hl_doc_free(doc);
    return NULL;
  }
  pc->doc = doc;
  pc->max_w = max_w;
  h = code_measure_doc(parent, style_name, doc, max_w, pc->font_name, sizeof(pc->font_name),
                       &pc->base_font_size, &pc->line_h, pc);
  cv = view_create(parent, x, y, max_w, h);
  if (cv == NULL) {
    hl_doc_free(doc);
    TKMEM_FREE(pc);
    return NULL;
  }
  widget_set_sensitive(cv, FALSE);
  widget_set_name(cv, "code_view"); /* 测试脚本按名字在控件树里找它 */
  /* 选区用：这个 view 是个叶子，命中测试/取文本要靠 pc（doc + 视觉行表）。 */
  widget_set_prop_pointer(cv, "pi_pc", pc);
  leaf_tag(cv);
  widget_on(cv, EVT_PAINT, on_code_paint, pc);
  widget_on(cv, EVT_DESTROY, on_code_destroy, pc);
  if (out_h != NULL) *out_h = h;
  return cv;
}

/* ---------- 代码块右上角的「复制」按钮 ---------- */

/* 按钮挂在 well 右上角，doc 跟 code_view 共用同一个（只读）：两个控件同生共死，
   点得着就还活着，所以不存在“doc 已销毁才点”这种时序。 */
typedef struct _copy_btn_t {
  hl_doc_t* doc;
  char label[64]; /* 原本文案（TR("Copy")），1.2 秒后还原 */
  int32_t right;  /* 右边在 well 里的 x（换文案时要贴着右边站） */
  int32_t y;
  int32_t h;
} copy_btn_t;

/* 换文案（Copy ↔ Copied）：各语言长短不一，所以量一下宽度再摆位置 */
static void copy_btn_set_label(widget_t* btn, copy_btn_t* cb, const char* txt) {
  char tmp[192];
  wchar_t wb[64];
  char fname[64];
  font_t* fnt = NULL;
  int32_t fpx;
  int32_t bw;
  int32_t n;
  if (btn == NULL || cb == NULL || txt == NULL) return;
  widget_set_text_utf8(btn, txt);
  n = (int32_t)strlen(txt);
  if (n > (int)sizeof(tmp) - 1) n = (int)sizeof(tmp) - 1;
  /* 别切在 UTF-8 续字节中间 */
  while (n > 0 && (((unsigned char)txt[n]) & 0xC0) == 0x80) n--;
  memcpy(tmp, txt, (size_t)n);
  tmp[n] = '\0';
  tk_utf8_to_utf16(tmp, wb, (uint32_t)(sizeof(wb) / sizeof(wb[0]) - 1));
  fpx = leaf_font_px(btn, fname, sizeof(fname), &fnt);
  bw = (int32_t)(44 * s_chat_scale);
  if (fpx > 0 && fnt != NULL) bw = tk_max(bw, code_measure_wstr(fnt, fpx, wb, (uint32_t)wcslen(wb)) +
                                               (int32_t)(18 * s_chat_scale));
  cb->h = tk_max(cb->h, (int32_t)(20 * s_chat_scale));
  widget_resize(btn, (wh_t)bw, (wh_t)cb->h);
  widget_move(btn, (xy_t)(cb->right - bw), (xy_t)cb->y);
}

static ret_t on_copy_btn_tick(const timer_info_t* info) {
  widget_t* btn = info != NULL ? WIDGET(info->ctx) : NULL;
  copy_btn_t* cb = NULL;
  if (btn == NULL) return RET_REMOVE;
  cb = (copy_btn_t*)widget_get_prop_pointer(btn, "pi_copybtn");
  if (cb != NULL) {
    copy_btn_set_label(btn, cb, cb->label);
    TKMEM_FREE(cb);
    widget_set_prop_pointer(btn, "pi_copybtn", NULL);
  }
  return RET_REMOVE; /* 只跑一次（控件销毁时 AWTK 会自己拔掉定时器） */
}

static ret_t on_copy_btn_destroy(void* ctx, event_t* e) {
  widget_t* btn = NULL;
  copy_btn_t* cb = NULL;
  (void)ctx;
  if (e == NULL) return RET_OK;
  btn = WIDGET(e->target);
  cb = (copy_btn_t*)widget_get_prop_pointer(btn, "pi_copybtn");
  if (cb != NULL) {
    TKMEM_FREE(cb);
    widget_set_prop_pointer(btn, "pi_copybtn", NULL);
  }
  return RET_OK;
}

static ret_t on_copy_btn_click(void* ctx, event_t* e) {
  copy_btn_t* cb = (copy_btn_t*)ctx;
  widget_t* btn = NULL;
  (void)e;
  if (cb == NULL || cb->doc == NULL || cb->doc->text == NULL) return RET_OK;
  btn = e != NULL ? WIDGET(e->target) : NULL;
  if (clip_set_text_utf8(cb->doc->text)) {
    log_debug("piGui: 代码块一键复制 %d 字节\n", (int)strlen(cb->doc->text));
    if (btn != NULL) {
      copy_btn_set_label(btn, cb, TR("Copied"));
      widget_add_timer(btn, on_copy_btn_tick, 1200);
    }
  }
  return RET_STOP;
}

static void md_emit_code(md_state_t* st) {
  widget_t* well;
  widget_t* cv;
  sb_t clean;
  hl_doc_t* doc = NULL;
  int32_t avail = st->content_w - 2 * st->pad - 2 * INNER_PAD;
  int32_t h = 0;
  int32_t top_extra = 0;
  int32_t lang_w = 0; /* 右上角那个语言标签占多宽（「复制」按钮要往左避让） */
  if (st->text.len == 0) return;

  sb_init(&clean);
  fonts_sanitize(sb_str(&st->text), &clean);
  doc = hl_parse(sb_str(&clean), st->code_lang);
  sb_free(&clean);

  well = view_create(st->row, 0, 0, 10, 10);
  if (well == NULL || doc == NULL) {
    hl_doc_free(doc);
    if (well != NULL) widget_destroy(well);
    sb_clear(&st->text);
    st->code_lang[0] = '\0';
    return;
  }
  widget_use_style(well, "code_well");
  widget_set_name(well, "code_well"); /* 测试脚本按名字在控件树里找它 */

  /* 有语言标记时在右上角挂一个小标签（c / bash / json ...） */
  if (doc->lang[0] != '\0') {
    widget_t* lb_lang = add_label(well, "code_lang", doc->lang);
    if (lb_lang != NULL) {
      int32_t lw = tk_max(48, (int32_t)(80 * s_chat_scale));
      int32_t lh_tag = tk_max(16, (int32_t)(18 * s_chat_scale));
      widget_move_resize(lb_lang, st->content_w - 2 * st->pad - INNER_PAD - lw,
                         tk_max(4, (int32_t)(6 * s_chat_scale)), lw, lh_tag);
      top_extra = tk_max(10, (int32_t)(12 * s_chat_scale));
      lang_w = lw;
    }
  }

  /* 右上角「复制」：整块代码原文进剪贴板，不用拖选就能拿干净代码 */
  {
    int32_t bw0 = tk_max(56, (int32_t)(76 * s_chat_scale));
    int32_t bh0 = tk_max(20, (int32_t)(22 * s_chat_scale));
    int32_t bx = st->content_w - 2 * st->pad - INNER_PAD - bw0 - lang_w -
                 (lang_w > 0 ? (int32_t)(6 * s_chat_scale) : 0);
    int32_t by = tk_max(3, (int32_t)(5 * s_chat_scale));
    widget_t* btn = button_create(well, bx, by, bw0, bh0);
    if (btn != NULL) {
      copy_btn_t* cb = (copy_btn_t*)TKMEM_ZALLOC(copy_btn_t);
      const char* txt = TR("Copy");
      if (txt == NULL) txt = "Copy";
      widget_set_name(btn, "code_copy");
      widget_use_style(btn, "code_copy");
      style_scale_visit(btn);
      if (cb != NULL) {
        cb->doc = doc;
        cb->right = st->content_w - 2 * st->pad - INNER_PAD - lang_w -
                    (lang_w > 0 ? (int32_t)(6 * s_chat_scale) : 0);
        cb->y = by;
        cb->h = bh0;
        tk_strncpy_s(cb->label, sizeof(cb->label), txt, strlen(txt));
        widget_set_prop_pointer(btn, "pi_copybtn", cb);
        widget_on(btn, EVT_CLICK, on_copy_btn_click, cb);
        widget_on(btn, EVT_DESTROY, on_copy_btn_destroy, NULL);
        copy_btn_set_label(btn, cb, txt);
      } else {
        widget_set_text_utf8(btn, txt);
      }
      top_extra = tk_max(top_extra, tk_max(10, (int32_t)(12 * s_chat_scale)));
    }
  }

  cv = code_create_view(well, md_code_style(), doc, INNER_PAD, INNER_PAD + top_extra, avail, &h);
  if (cv == NULL) {
    widget_destroy(well);
    sb_clear(&st->text);
    st->code_lang[0] = '\0';
    return;
  }

  widget_move_resize(well, st->pad, st->y, st->content_w - 2 * st->pad,
                     h + top_extra + 2 * INNER_PAD);
  st->y += h + top_extra + 2 * INNER_PAD + 6;
  sb_clear(&st->text);
  st->code_lang[0] = '\0';
}


/* ============================ 文字选择（拖选 + Ctrl+C） ============================
 *
 * 聊天区里的正文（label）和自绘代码块/工具行（code_view）都能鼠标拖选，
 * Ctrl+C 或右键「复制选区」写进系统剪贴板。要点：
 * - 全聊天区只有一份活动选区（两处高亮会让人分不清在选哪儿）；
 * - 选区两端 = 叶子控件 + 该控件文本里的一个序号：
 *     code_view 用 doc->text 里的字节偏移，label 用 text.str 里的 UTF-16 下标。
 *     （两套单位各自最顺手，取文本时各自转，免得每帧来回换算）
 * - 谁在前谁在后比 pi_seq（行号×100000 + 行内序号），不用每帧走树；
 * - 高亮在叶子自己的 EVT_BEFORE_PAINT 里画，画在文字底下，不用换算滚动偏移。
 *
 * 坑（都验证过）：
 * - 事件必须挂窗口的 POINTER_*_BEFORE_CHILDREN：工具行的 on_row_click 会 RET_STOP，
 *   挂普通 POINTER_DOWN 一个事件也收不到（实测 0 条日志）。
 * - 字号不能拿样式里的数：AWTK 在 canvas_set_font 里把样式字号按字体度量折算再乘
 *   font_scale，命中测试和高亮必须用同一个口径，否则字宽对不上。
 * - 选区不存控件指针，只存「叶子键」= 条目 uid × 100000 + 行内第几个叶子。
 *   pi 流式刷新时行一直在重建（控件是新的、键还是那个键），存指针的话选区会
 *   跟着销毁钩子被清掉（表现为“刚选了几个字就没了”），慢一步还是野指针。
 */

#define SEL_UNIT_MAX 0x7FFFFFFF
#define SEQ_ROW_STRIDE 100000
#define LEAF_MAX_LINES 96

typedef struct _chat_sel_t {
  bool_t has;             /* 有非空选区 */
  bool_t dragging;        /* 左键按下去了 */
  bool_t moved;           /* 过了拖动阈值：这一下是选字，不是点行 */
  bool_t down_exact;      /* 按下时是否精确点在叶子上（空白起拖不触发双击选词） */
  int32_t down_x, down_y; /* 窗口坐标（判阈值用） */
  int64_t key_a;          /* 按下那头落在哪个叶子（键，不是控件） */
  int32_t a_off;
  int64_t key_f;          /* 现在拖到哪儿 */
  int32_t f_off;
} chat_sel_t;

/* 连击计数（2=选词，3=选整行）单独存：清选区太常见（点空白、Esc、行销毁），
   一起清掉就数不出第二下了（实测双击选词不生效就是这个）。 */
typedef struct _chat_click_t {
  int32_t n;
  uint32_t t;
  int32_t x, y;
  int64_t key; /* 同一个叶子（按键比，重建后也算同一个） */
} chat_click_t;

static chat_click_t s_click;

static chat_sel_t s_sel;
static widget_t* s_sv = NULL; /* sv_chat */
static int32_t s_seq_row = 0; /* 当前渲染的行号（= transcript 下标） */
static int32_t s_seq_n = 0;   /* 行内叶子计数 */
static int64_t s_seq_key = 0; /* 当前行的键起点 = 条目 uid × SEQ_ROW_STRIDE */

static void leaf_tag(widget_t* w) {
  int64_t key = s_seq_key;
  value_t v;
  if (s_seq_n < SEQ_ROW_STRIDE) key += s_seq_n++;
  else key += SEQ_ROW_STRIDE - 1;
  widget_set_prop_bool(w, "pi_leaf", TRUE);
  value_set_int64(&v, key);
  widget_set_prop(w, "pi_seq", &v);
}

static bool_t is_leaf(widget_t* w) {
  return w != NULL && widget_get_prop_bool(w, "pi_leaf", FALSE);
}

static int64_t leaf_seq(widget_t* w) {
  value_t v;
  if (w == NULL) return -1;
  if (widget_get_prop(w, "pi_seq", &v) != RET_OK) return -1;
  return value_int64(&v);
}

static code_paint_ctx_t* leaf_pc(widget_t* w) {
  return (code_paint_ctx_t*)widget_get_prop_pointer(w, "pi_pc");
}

static bool_t leaf_is_code(widget_t* w) {
  return leaf_pc(w) != NULL;
}

void chat_clear_selection(void) {
  memset(&s_sel, 0, sizeof(s_sel));
  s_sel.key_a = -1;
  s_sel.key_f = -1;
}

/* 叶子销毁时叫这里：只清连击计数，不清选区。
   选区存的是键，行重建完对新叶子照样能接上（流式刷新时每几帧就换一批控件）。 */
void chat_clear_selection_for(widget_t* w) {
  if (w == NULL) return;
  if (s_click.key == leaf_seq(w)) {
    s_click.n = 0;
    s_click.t = 0;
    s_click.key = -1;
  }
  if (s_sel.has) sel_invalidate();
}

bool_t chat_has_selection(chat_view_t* cv) {
  (void)cv;
  return s_sel.has;
}

/* ---------------- UTF-8 码点小工具（code_view 那套用字节，得自己走码点） ---------------- */

/* s[i] 起的这个码点：写进 wbuf（最多 2 个 UTF-16 单元），返回字节数；*out_wlen 是单元数 */
static uint32_t cp_to_w(const char* s, uint32_t n, uint32_t i, wchar_t* wbuf, uint32_t* out_wlen) {
  char tmp[6];
  wchar_t one[3];
  unsigned char c = (unsigned char)s[i];
  uint32_t k = 1;
  if (out_wlen != NULL) *out_wlen = 1;
  wbuf[0] = 0;
  wbuf[1] = 0;
  if ((c & 0xE0) == 0xC0) k = 2;
  else if ((c & 0xF0) == 0xE0) k = 3;
  else if ((c & 0xF8) == 0xF0) k = 4;
  if (i + k > n) k = n - i; /* 截断：别越界 */
  if (k == 0 || k > 4) return 0;
  memcpy(tmp, s + i, k);
  tmp[k] = '\0';
  one[0] = 0;
  one[1] = 0;
  one[2] = 0;
  tk_utf8_to_utf16(tmp, one, 3);
  wbuf[0] = one[0];
  wbuf[1] = one[1];
  if (out_wlen != NULL) *out_wlen = (one[1] != 0) ? 2 : 1;
  return k;
}

/* 码点 -> 是不是“词”的一部分。中日韩整段当一个词（拖一个汉字一词太碎）。 */
static bool_t cp_is_word(uint32_t cp) {
  if (cp == '_' || cp == '$') return TRUE;
  if (cp >= '0' && cp <= '9') return TRUE;
  if (cp >= 'a' && cp <= 'z') return TRUE;
  if (cp >= 'A' && cp <= 'Z') return TRUE;
  if (cp >= 0x80) return TRUE;
  return FALSE;
}

/* ---------------- 叶子几何：label ---------------- */

/* label 实际用的像素字号：AWTK 的 canvas_set_font 把样式字号按字体度量折算再乘 font_scale。
   选区要量到字一级，必须用同一个口径。 */
static int32_t leaf_font_px(widget_t* w, char* out_name, size_t cap, font_t** out_font) {
  style_t* st = w->astyle;
  const char* fname = NULL;
  int32_t fsize = 15;
  int32_t px;
  float_t base;
  font_manager_t* fm = font_manager();
  font_t* font = NULL;
  const char* fixed;
  font_vmetrics_t vm0;

  if (out_font != NULL) *out_font = NULL;
  if (out_name != NULL && cap > 0) out_name[0] = '\0';
  if (st == NULL || fm == NULL) return 0;
  fname = style_get_str(st, STYLE_ID_FONT_NAME, NULL);
  fsize = style_get_int(st, STYLE_ID_FONT_SIZE, 15);
  if (out_name != NULL && cap > 0) {
    if (fname != NULL && fname[0] != '\0') tk_strncpy_s(out_name, cap, fname, strlen(fname));
    else tk_strncpy_s(out_name, cap, "default", 7);
  }
  fixed = system_info_fix_font_name(out_name);
  font = font_manager_get_font(fm, fixed, (font_size_t)fsize);
  if (font == NULL) return 0;
  base = (float_t)fsize;
  if (font_manager_get_standard_font_size(fm)) {
    vm0 = font_get_vmetrics(font, (font_size_t)fsize);
    if (vm0.units_per_em > 0 && vm0.font_ascender > vm0.font_descender) {
      base = (float_t)fsize * (float_t)(vm0.font_ascender - vm0.font_descender) /
             (float_t)vm0.units_per_em;
    }
  }
  px = tk_roundi(system_info()->font_scale * base);
  if (px < 1) px = 1;
  if (px > 0xFFFF) px = 0xFFFF;
  if (out_font != NULL) {
    font_t* scaled = font_manager_get_font(fm, fixed, (font_size_t)px);
    *out_font = scaled != NULL ? scaled : font;
  }
  return px;
}

/* 和 AWTK 的 widget_get_content_area_ex(w, 0) 一致（那个函数没导出，公式就这几行） */
static rect_t leaf_content_area(widget_t* w) {
  style_t* st = w->astyle;
  if (st != NULL) {
    int32_t margin = style_get_int(st, STYLE_ID_MARGIN, 0);
    int32_t mt = style_get_int(st, STYLE_ID_MARGIN_TOP, margin);
    int32_t ml = style_get_int(st, STYLE_ID_MARGIN_LEFT, margin);
    int32_t mr = style_get_int(st, STYLE_ID_MARGIN_RIGHT, margin);
    int32_t mb = style_get_int(st, STYLE_ID_MARGIN_BOTTOM, margin);
    return rect_init(ml, mt, w->w - ml - mr, w->h - mt - mb);
  }
  return rect_init(0, 0, w->w, w->h);
}

/* 一个视觉行（软折行后画出来的一行）：UTF-16 下标区间 + y + 行高 */
typedef struct _leaf_line_t {
  uint32_t from, to; /* label->text.str 里的 [from,to) */
  int32_t y, h;
} leaf_line_t;

/* 用 label 自己那套折行（line_parser）算出视觉行，位置和 label_on_paint_self 完全同源：
   line_height = 字号 + spacer，align_v 决定起点，超内容的行不画。
   g 优先用 label 缓存的 glyphs；口径不对就临时建一份（*out_own=TRUE，调用方 deinit）。 */
static int32_t leaf_lines(widget_t* lb, glyphs_t** out_g, glyphs_t* tmp_g, bool_t* out_own,
                          leaf_line_t* lines, int32_t max_lines) {
  label_t* lab = LABEL(lb);
  glyphs_t* g = NULL;
  line_parser_t p;
  rect_t r;
  int32_t px;
  int32_t spacer;
  int32_t line_h;
  int32_t h_text;
  int32_t y, top, bottom;
  int32_t n = 0;
  align_v_t av;
  font_t* font = NULL;
  char fname[64];

  *out_own = FALSE;
  *out_g = NULL;
  if (lb->text.size == 0) return 0;
  px = leaf_font_px(lb, fname, sizeof(fname), &font);
  if (px <= 0 || font == NULL) return 0;

  g = lab->glyphs;
  if (g == NULL || !glyphs_get_valid(g) || (int32_t)g->font_size != px || g->font != font) {
    if (font_init_glyphs(font, tmp_g, lb->text.str, lb->text.size, (font_size_t)px, NULL) != RET_OK) {
      return 0;
    }
    g = tmp_g;
    *out_own = TRUE;
  }
  *out_g = g;

  r = leaf_content_area(lb);
  if (r.w <= 0) r.w = lb->w > 0 ? lb->w : 1;
  if (line_parser_init(&p, g, (uint32_t)px, (uint32_t)r.w, lab->line_wrap, lab->word_wrap) != RET_OK) {
    if (*out_own) glyphs_deinit(g);
    return 0;
  }

  spacer = style_get_int(lb->astyle, STYLE_ID_SPACER, 2);
  line_h = px + spacer;
  h_text = (int32_t)p.total_lines * line_h - spacer;
  top = r.y;
  bottom = r.y + r.h;
  y = r.y;
  av = (align_v_t)style_get_int(lb->astyle, STYLE_ID_TEXT_ALIGN_V, ALIGN_V_MIDDLE);
  if (p.total_lines > 1) {
    /* 多行：AWTK 在 label_paint_text_mlines 里自己排版，默认垂直居中 */
    if (av == ALIGN_V_MIDDLE) y = (lb->h - h_text) / 2;
    else if (av == ALIGN_V_BOTTOM) y = r.y + r.h - h_text;
    if (y < top) y = top;
  } else {
    /* 单行：走 text_paint，align_v 也认，默认居中 */
    if (av == ALIGN_V_BOTTOM) y = r.y + r.h - px;
    else if (av != ALIGN_V_TOP) y = r.y + (r.h - px) / 2;
    if (y < top) y = top;
  }

  while (line_parser_next(&p) == RET_OK && n < max_lines) {
    if ((y + px) > bottom) break;
    lines[n].from = p.line_index;
    lines[n].to = p.line_index + p.line_size;
    if (lines[n].to > lb->text.size) lines[n].to = lb->text.size;
    lines[n].y = y;
    lines[n].h = (p.total_lines > 1) ? line_h : px;
    n++;
    y += line_h;
  }
  line_parser_deinit(&p);
  /* 注：临时建的那份 glyphs 不在这里放——调用方还要拿它量字宽。
     用完必须叫 leaf_lines_done（在这儿放就是 use-after-free：字宽量出来是乱的）。 */
  return n;
}

static void leaf_lines_done(glyphs_t* g, bool_t own) {
  if (own && g != NULL) glyphs_deinit(g);
}

/* label 里 [from,to) 这段的字宽：先拿 str 下标换 glyphs 下标（处理连字/组合符） */
static int32_t leaf_measure(glyphs_t* g, uint32_t from, uint32_t to) {
  int32_t a;
  int32_t b;
  const glyph_t* gl;
  if (g == NULL || to <= from) return 0;
  a = glyphs_get_glyph_index_from_str_index(g, from);
  b = glyphs_get_glyph_index_from_str_index(g, to - 1);
  gl = glyphs_get(g, (uint32_t)b);
  if (a < 0 || b < 0 || gl == NULL) return 0;
  b += (int32_t)gl->glyph_count;
  if (b <= a) return 0;
  return tk_roundi(glyphs_measure(g, (uint32_t)a, (uint32_t)(b - a)));
}

/* label：把控件局部坐标落到一个 UTF-16 下标（半格四舍五入，不拆代理对） */
static bool_t label_hit(widget_t* lb, int32_t lx, int32_t ly, int32_t* out_off) {
  leaf_line_t lines[LEAF_MAX_LINES];
  glyphs_t tmp;
  glyphs_t* g = NULL;
  bool_t own = FALSE;
  int32_t n;
  int32_t i;
  int32_t ln;

  n = leaf_lines(lb, &g, &tmp, &own, lines, LEAF_MAX_LINES);
  if (n <= 0 || g == NULL) {
    leaf_lines_done(g, own);
    return FALSE;
  }
  ln = -1;
  for (i = 0; i < n; i++) {
    if (ly >= lines[i].y && ly < lines[i].y + lines[i].h) {
      ln = i;
      break;
    }
  }
  if (ln < 0) ln = (ly < lines[0].y) ? 0 : n - 1; /* 上下越界：归到最近一行 */
  {
    int32_t x0 = leaf_content_area(lb).x;
    int32_t want = lx - x0;
    int32_t line0 = (int32_t)lines[ln].from;
    int32_t line1 = (int32_t)lines[ln].to;
    int32_t lo, hi, best, got, wl, full;
    full = leaf_measure(g, lines[ln].from, lines[ln].to);
    *out_off = line0;
    if (want <= 0) {
      got = line0;
    } else if (want >= full) {
      got = line1;
    } else {
      /* 先找“左边界还没过光标”的那个下标，再看光标到了这个字宽的一半没 */
      lo = line0;
      hi = line1;
      best = line0;
      while (lo <= hi) {
        int32_t mid = lo + (hi - lo) / 2;
        if (leaf_measure(g, lines[ln].from, (uint32_t)mid) <= want) {
          best = mid;
          lo = mid + 1;
        } else {
          hi = mid - 1;
        }
      }
      wl = leaf_measure(g, lines[ln].from, (uint32_t)best);
      if (best < line1) {
        int32_t wr = leaf_measure(g, lines[ln].from, (uint32_t)(best + 1));
        if (want - wl > wr - want) best = best + 1; /* 过了这个字的一半 → 算进去 */
      }
      got = best;
    }
    *out_off = got;
    if (sel_debug_on())
      log_debug("piGui: 选区 命中 label 局部=%d,%d want=%d 行[%d,%d) 行宽=%d 字号=%d → %d\n", lx, ly,
                want, line0, line1, full, (int)g->font_size, got);
  }
  leaf_lines_done(g, own);
  return TRUE;
}

/* ---------------- 叶子几何：code_view ---------------- */

static font_t* code_font_of(code_paint_ctx_t* pc) {
  font_manager_t* fm = font_manager();
  if (fm == NULL || pc == NULL) return NULL;
  return font_manager_get_font(fm, system_info_fix_font_name(pc->font_name),
                               (font_size_t)pc->font_px);
}

/* 视觉行 v 上，从行首走到字节 stop 为止的 x 宽度（逐码点量，和折行同一口径） */
static int32_t code_x_at(code_paint_ctx_t* pc, font_t* font, const code_vis_t* v, uint32_t stop) {
  int32_t x = 0;
  uint32_t i = v->off;
  uint32_t end = v->off + v->len;
  wchar_t wbuf[3];
  if (stop > end) stop = end;
  while (i < stop) {
    uint32_t wl = 1;
    uint32_t nb = cp_to_w(pc->doc->text, end, i, wbuf, &wl);
    if (nb == 0) break;
    x += code_measure_wstr(font, pc->font_px, wbuf, wl);
    i += nb;
  }
  return x;
}

/* code_view：把控件局部坐标落到一个字节偏移 */
static bool_t code_hit(widget_t* cv, int32_t lx, int32_t ly, int32_t* out_off) {
  code_paint_ctx_t* pc = leaf_pc(cv);
  font_t* font;
  int32_t i;
  int32_t vi;
  const code_vis_t* v;
  uint32_t end;
  int32_t x;
  if (pc == NULL || pc->doc == NULL || pc->doc->text == NULL || pc->n_vis <= 0) return FALSE;
  font = code_font_of(pc);
  if (font == NULL) return FALSE;
  vi = -1;
  for (i = 0; i < pc->n_vis; i++) {
    if (ly >= pc->vis[i].y && ly < pc->vis[i].y + pc->line_h) {
      vi = i;
      break;
    }
  }
  if (vi < 0) vi = (ly < pc->vis[0].y) ? 0 : pc->n_vis - 1; /* 上下越界：归到最近一行 */
  v = pc->vis + vi;
  end = v->off + v->len;
  if (lx <= 0) {
    *out_off = (int32_t)v->off;
    return TRUE;
  }
  i = v->off;
  x = 0;
  while (i < end) {
    wchar_t wb[3];
    uint32_t wl = 1;
    uint32_t nb = cp_to_w(pc->doc->text, end, i, wb, &wl);
    int32_t cw;
    if (nb == 0) break;
    cw = code_measure_wstr(font, pc->font_px, wb, wl);
    if (x + cw > lx) {
      /* 这个字跨过了光标：左半算前面、右半算后面 */
      *out_off = (int32_t)((lx - x < x + cw - lx) ? i : i + nb);
      return TRUE;
    }
    x += cw;
    i += nb;
  }
  *out_off = (int32_t)end;
  return TRUE;
}

/* 统一入口：把控件局部坐标落到一个序号（单位随控件类型） */
static bool_t leaf_hit(widget_t* w, int32_t lx, int32_t ly, int32_t* out_off) {
  if (!is_leaf(w)) return FALSE;
  if (leaf_is_code(w)) return code_hit(w, lx, ly, out_off);
  return label_hit(w, lx, ly, out_off);
}

/* ---------------- 命中：点落在哪个叶子上 ---------------- */

/* 将窗口坐标转为 sv 内容坐标（含 yoffset）与视口坐标（0..sv->h）。
 * 注意：AWTK 的 widget_to_local(sv, &p) 会把 scroll_view 的 yoffset 加进去，
 * 所以直接拿 p.y 跟 sv->h 比，只要聊天区滚过一屏（yoffset >= sv->h）就永远判在框外、选不了字！ */
static void sv_point_both(widget_t* sv, int32_t wx, int32_t wy, int32_t* cx, int32_t* cy,
                          int32_t* vx, int32_t* vy) {
  point_t p;
  int32_t xoff = 0;
  int32_t yoff = 0;
  p.x = wx;
  p.y = wy;
  widget_to_local(sv, &p);
  if (sv != NULL) {
    xoff = (int32_t)SCROLL_VIEW(sv)->xoffset;
    yoff = (int32_t)SCROLL_VIEW(sv)->yoffset;
  }
  if (cx != NULL) *cx = (int32_t)p.x;
  if (cy != NULL) *cy = (int32_t)p.y;
  if (vx != NULL) *vx = (int32_t)p.x - xoff;
  if (vy != NULL) *vy = (int32_t)p.y - yoff;
}

static void sv_point(widget_t* sv, int32_t wx, int32_t wy, int32_t* ox, int32_t* oy) {
  sv_point_both(sv, wx, wy, ox, oy, NULL, NULL);
}

/* 深度优先、先试后画的孩子（children 末尾在上层），命中最深的那个叶子 */
static widget_t* leaf_at(widget_t* w, int32_t svx, int32_t svy, int32_t acc_x, int32_t acc_y,
                         int32_t* out_lx, int32_t* out_ly) {
  int32_t i;
  int32_t cx = acc_x + w->x;
  int32_t cy = acc_y + w->y;
  if (!w->visible || w->w <= 0 || w->h <= 0) return NULL;
  /* 剪枝：点不在当前容器/行内就直接跳过，不再递归遍历几十条屏外消息的几千个子控件 */
  if (svx < cx || svx >= cx + w->w || svy < cy || svy >= cy + w->h) return NULL;
  if (is_leaf(w)) {
    if (out_lx != NULL) *out_lx = svx - cx;
    if (out_ly != NULL) *out_ly = svy - cy;
    return w;
  }
  if (w->children != NULL) {
    for (i = (int32_t)w->children->size - 1; i >= 0; i--) {
      widget_t* it = WIDGET(w->children->elms[i]);
      widget_t* got = leaf_at(it, svx, svy, cx, cy, out_lx, out_ly);
      if (got != NULL) return got;
    }
  }
  return NULL;
}

static widget_t* leaf_at_sv(widget_t* sv, int32_t svx, int32_t svy, int32_t* out_lx,
                            int32_t* out_ly) {
  int32_t i;
  if (sv == NULL || sv->children == NULL) return NULL;
  for (i = (int32_t)sv->children->size - 1; i >= 0; i--) {
    widget_t* it = WIDGET(sv->children->elms[i]);
    widget_t* got = leaf_at(it, svx, svy, 0, 0, out_lx, out_ly);
    if (got != NULL) return got;
  }
  return NULL;
}

/* 拖选时鼠标常划到行尾空白、段落间距或左右留白上：精确命中失败时吸附到最近的叶子，
 * 这样跨行、跨段、拖到行尾空白处也能顺滑连续选字，不会卡住不动。 */
typedef struct _nearest_leaf_ctx {
  int32_t svx;
  int32_t svy;
  widget_t* best;
  int32_t best_dx;
  int32_t best_dy;
  int32_t best_lx;
  int32_t best_ly;
} nearest_leaf_ctx_t;

static void leaf_nearest_walk(widget_t* w, int32_t acc_x, int32_t acc_y, nearest_leaf_ctx_t* nc) {
  int32_t i;
  int32_t cx = acc_x + w->x;
  int32_t cy = acc_y + w->y;
  int32_t dy = 0;
  int32_t dx = 0;
  if (!w->visible || w->w <= 0 || w->h <= 0) return;
  if (nc->svy < cy) dy = cy - nc->svy;
  else if (nc->svy >= cy + w->h) dy = nc->svy - (cy + w->h - 1);
  if (nc->svx < cx) dx = cx - nc->svx;
  else if (nc->svx >= cx + w->w) dx = nc->svx - (cx + w->w - 1);
  /* 剪枝：整块容器都比当前最优叶子更远，无需进子树 */
  if (nc->best != NULL && (dy > nc->best_dy || (dy == nc->best_dy && dx >= nc->best_dx))) return;
  if (is_leaf(w)) {
    nc->best = w;
    nc->best_dy = dy;
    nc->best_dx = dx;
    nc->best_lx = tk_max(0, tk_min(nc->svx - cx, w->w));
    nc->best_ly = tk_max(0, tk_min(nc->svy - cy, w->h - 1));
    return;
  }
  if (w->children != NULL) {
    for (i = 0; i < (int32_t)w->children->size; i++) {
      leaf_nearest_walk(WIDGET(w->children->elms[i]), cx, cy, nc);
    }
  }
}

static widget_t* leaf_nearest_sv(widget_t* sv, int32_t svx, int32_t svy, int32_t* out_lx,
                                 int32_t* out_ly) {
  nearest_leaf_ctx_t nc;
  int32_t i;
  memset(&nc, 0, sizeof(nc));
  nc.svx = svx;
  nc.svy = svy;
  if (sv == NULL || sv->children == NULL) return NULL;
  for (i = 0; i < (int32_t)sv->children->size; i++) {
    leaf_nearest_walk(WIDGET(sv->children->elms[i]), 0, 0, &nc);
  }
  if (nc.best != NULL) {
    if (out_lx != NULL) *out_lx = nc.best_lx;
    if (out_ly != NULL) *out_ly = nc.best_ly;
  }
  return nc.best;
}

/* ---------------- 选区范围：某个控件里该画哪一段 ---------------- */

/* TRUE 表示这个控件在选区里；[a,b) 用该控件自己的单位 */
static bool_t sel_range_of(widget_t* w, int32_t* a, int32_t* b) {
  int64_t seq;
  int64_t lo, hi;
  int32_t off_lo, off_hi;
  if (!s_sel.has) return FALSE;
  if (!is_leaf(w)) return FALSE;
  seq = leaf_seq(w);
  if (seq < 0) return FALSE;
  if (s_sel.key_a <= s_sel.key_f) {
    lo = s_sel.key_a;
    hi = s_sel.key_f;
    off_lo = s_sel.a_off;
    off_hi = s_sel.f_off;
  } else {
    lo = s_sel.key_f;
    hi = s_sel.key_a;
    off_lo = s_sel.f_off;
    off_hi = s_sel.a_off;
  }
  if (seq < lo || seq > hi) return FALSE;
  *a = (seq == lo) ? off_lo : 0;
  *b = (seq == hi) ? off_hi : SEL_UNIT_MAX;
  if (lo == hi && *a > *b) {
    int32_t t = *a;
    *a = *b;
    *b = t;
  }
  return *a < *b;
}

/* ---------------- 画选区底 ---------------- */

/* 和 VS Code 的选中底一个路子：半透明蓝，字在上头 */
#define SEL_BG_R 0x26
#define SEL_BG_G 0x4F
#define SEL_BG_B 0x78
#define SEL_BG_A 0xCC

static void sel_fill(canvas_t* c, int32_t x, int32_t y, int32_t w, int32_t h) {
  if (w <= 0 || h <= 0) return;
  canvas_set_fill_color(c, color_init(SEL_BG_R, SEL_BG_G, SEL_BG_B, SEL_BG_A));
  canvas_fill_rect(c, (xy_t)x, (xy_t)y, (wh_t)w, (wh_t)h);
}

/* label：画在文字底下（半透明），不用换算滚动偏移 */
static ret_t on_leaf_before_paint(void* ctx, event_t* e) {
  widget_t* lb;
  paint_event_t* pe;
  canvas_t* c;
  int32_t a = 0, b = 0;
  leaf_line_t lines[LEAF_MAX_LINES];
  glyphs_t tmp;
  glyphs_t* g = NULL;
  bool_t own = FALSE;
  int32_t n;
  int32_t i;
  int32_t x0;
  (void)ctx;
  if (!s_sel.has) return RET_OK;
  lb = WIDGET(e->target);
  if (lb == NULL || leaf_is_code(lb)) return RET_OK;
  if (LABEL(lb)->glyphs == NULL) return RET_OK; /* 还没算过 glyphs：这帧不画，下帧补 */
  if (!sel_range_of(lb, &a, &b)) return RET_OK;
  pe = paint_event_cast(e);
  c = (pe != NULL ? pe->c : NULL);
  if (c == NULL) return RET_OK;
  n = leaf_lines(lb, &g, &tmp, &own, lines, LEAF_MAX_LINES);
  if (n <= 0 || g == NULL) {
    leaf_lines_done(g, own);
    return RET_OK;
  }
  x0 = leaf_content_area(lb).x;
  for (i = 0; i < n; i++) {
    int32_t from, to;
    if ((int32_t)lines[i].from >= b || (int32_t)lines[i].to <= a) continue;
    from = tk_max((int32_t)lines[i].from, a);
    to = tk_min((int32_t)lines[i].to, b);
    sel_fill(c, x0 + leaf_measure(g, lines[i].from, (uint32_t)from), lines[i].y,
             leaf_measure(g, (uint32_t)from, (uint32_t)to), lines[i].h);
  }
  leaf_lines_done(g, own);
  return RET_OK;
}

static ret_t on_leaf_destroy(void* ctx, event_t* e) {
  (void)ctx;
  if (e != NULL) chat_clear_selection_for(WIDGET(e->target));
  return RET_OK;
}

/* code_view：画文字前把选区底画出来（自绘控件，自己控制层次） */
static void code_paint_selection(widget_t* cvw, canvas_t* c, code_paint_ctx_t* pc) {
  int32_t a = 0, b = 0;
  int32_t i;
  font_t* font;
  rect_t clip;
  int32_t vis_top = -0x3FFFFFFF;
  int32_t vis_bot = 0x3FFFFFFF;
  if (pc == NULL || pc->n_vis <= 0) return;
  if (!sel_range_of(cvw, &a, &b)) return;
  font = code_font_of(pc);
  if (font == NULL) return;
  canvas_get_clip_rect(c, &clip);
  if (clip.h > 0) {
    vis_top = (int32_t)clip.y - (int32_t)c->oy;
    vis_bot = vis_top + (int32_t)clip.h;
  }
  for (i = 0; i < pc->n_vis; i++) {
    const code_vis_t* v = pc->vis + i;
    uint32_t from, to;
    int32_t x0, x1;
    if (v->y + pc->line_h <= vis_top) continue;
    if (v->y >= vis_bot) break;
    if ((int32_t)v->off >= b || (int32_t)(v->off + v->len) <= a) continue;
    from = tk_max((int32_t)v->off, (uint32_t)a);
    to = tk_min((int32_t)(v->off + v->len), (uint32_t)b);
    x0 = code_x_at(pc, font, v, from);
    x1 = code_x_at(pc, font, v, to);
    sel_fill(c, x0, v->y, x1 - x0, pc->line_h);
  }
}

/* ---------------- 复制 ---------------- */

static void u16cp_to_u8(uint32_t cp, sb_t* out) {
  char buf[4];
  int32_t n = 0;
  if (cp < 0x80) {
    buf[n++] = (char)cp;
  } else if (cp < 0x800) {
    buf[n++] = (char)(0xC0 | (cp >> 6));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    buf[n++] = (char)(0xE0 | (cp >> 12));
    buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  } else {
    buf[n++] = (char)(0xF0 | (cp >> 18));
    buf[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
    buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[n++] = (char)(0x80 | (cp & 0x3F));
  }
  sb_append_n(out, buf, (size_t)n);
}

/* 把叶子里 [a,b) 这段文本追加到 out（单位随控件类型） */
static void leaf_append(widget_t* w, int32_t a, int32_t b, sb_t* out) {
  if (w == NULL || out == NULL || b <= a) return;
  if (leaf_is_code(w)) {
    code_paint_ctx_t* pc = leaf_pc(w);
    uint32_t len;
    if (pc == NULL || pc->doc == NULL || pc->doc->text == NULL) return;
    len = (uint32_t)strlen(pc->doc->text);
    if ((uint32_t)a >= len) return;
    if ((uint32_t)b > len) b = (int32_t)len;
    sb_append_n(out, pc->doc->text + a, (size_t)(b - a));
    return;
  }
  {
    int32_t i;
    int32_t n = (int32_t)w->text.size;
    if (a < 0) a = 0;
    if (b > n) b = n;
    for (i = a; i < b; i++) {
      uint32_t cp = (uint32_t)w->text.str[i];
      if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < b) {
        uint32_t lo = (uint32_t)w->text.str[i + 1];
        if (lo >= 0xDC00 && lo <= 0xDFFF) {
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          i++;
        }
      }
      u16cp_to_u8(cp, out);
    }
  }
}

typedef struct _copy_walk_t {
  sb_t out;
  int64_t lo, hi; /* 叶子键范围（含） */
  int32_t a, b;   /* 落在 lo/hi 那两个控件里的起止 */
  int32_t n_pieces;
  widget_t* prev_parent;
  int32_t prev_right;
} copy_walk_t;

static void copy_walk(widget_t* w, copy_walk_t* s) {
  int32_t i;
  int64_t seq;
  int32_t a, b;
  if (w == NULL) return;
  if (is_leaf(w)) {
    seq = leaf_seq(w);
    if (seq >= s->lo && seq <= s->hi) {
      a = (seq == s->lo) ? s->a : 0;
      b = (seq == s->hi) ? s->b : SEL_UNIT_MAX;
      if (s->n_pieces > 0) {
        /* 同一行内的多个行内样式片段（如正文 + 行内代码）直接拼接，不插多余换行 */
        bool_t same_inline_row = (w->parent != NULL && w->parent == s->prev_parent &&
                                  w->x >= s->prev_right - 4);
        if (!same_inline_row) sb_append(&s->out, "\n");
      }
      leaf_append(w, a, b, &s->out);
      s->prev_parent = w->parent;
      s->prev_right = w->x + w->w;
      s->n_pieces++;
    }
  }
  if (w->children != NULL) {
    for (i = 0; i < (int32_t)w->children->size; i++) copy_walk(WIDGET(w->children->elms[i]), s);
  }
}

bool_t chat_copy_selection(chat_view_t* cv) {
  copy_walk_t s;
  int64_t lo, hi;
  int32_t a, b;
  bool_t ok = FALSE;
  int32_t nbytes;
  (void)cv;
  if (!s_sel.has) return FALSE;
  if (s_sel.key_a <= s_sel.key_f) {
    lo = s_sel.key_a;
    hi = s_sel.key_f;
    a = s_sel.a_off;
    b = s_sel.f_off;
  } else {
    lo = s_sel.key_f;
    hi = s_sel.key_a;
    a = s_sel.f_off;
    b = s_sel.a_off;
  }
  if (lo < 0 || hi < 0) return FALSE;
  /* 选区落在同一个叶子内且往回拖（key 相同、偏移 a > b）时要交换，不然 leaf_append 看到
     b <= a 直接不取文字，复制就“失败”了（高亮那边 sel_range_of 有交换，所以只在复制时露馅）。 */
  if (lo == hi && a > b) {
    int32_t t = a;
    a = b;
    b = t;
  }
  memset(&s, 0, sizeof(s));
  s.lo = lo;
  s.hi = hi;
  s.a = a;
  s.b = b;
  copy_walk(s_sv, &s);
  nbytes = (int32_t)s.out.len;
  if (s.n_pieces > 0 && s.out.len > 0) ok = clip_set_text_utf8(sb_str(&s.out));
  sb_free(&s.out);
  log_debug("piGui: 复制选区：%d 段 %d 字节 ok=%d\n", s.n_pieces, nbytes, (int)ok);
  return ok;
}

/* 提取某条消息用于复制/移动端长按文本选择的纯文本（含展开的工具参数与结果） */
static void item_extract_copy_text(const item_t* it, sb_t* out) {
  if (it == NULL || out == NULL) return;
  if (sb_str(&it->text)[0] != '\0') sb_append(out, sb_str(&it->text));
  if (it->type == IT_TOOL || it->type == IT_THINKING) {
    if (sb_str(&it->meta)[0] != '\0') {
      if (out->len > 0) sb_append(out, "\n");
      sb_append(out, sb_str(&it->meta));
    }
    if (it->expanded || it->type == IT_TOOL || it->type == IT_THINKING) {
      if (sb_str(&it->args)[0] != '\0') {
        if (out->len > 0) sb_append(out, "\n");
        sb_append(out, sb_str(&it->args));
      }
      if (sb_str(&it->result)[0] != '\0') {
        if (out->len > 0) sb_append(out, "\n");
        sb_append(out, sb_str(&it->result));
      }
    }
  }
}

char* chat_item_text_at(chat_view_t* cv, int32_t wx, int32_t wy) {
  int32_t svx = 0, svy = 0;
  int32_t i;
  if (cv == NULL || cv->tr == NULL || s_sv == NULL) return NULL;
  sv_point(s_sv, wx, wy, &svx, &svy);
  for (i = 0; i < cv->tr->n; i++) {
    item_t* it = cv->tr->v[i];
    widget_t* row;
    if (it == NULL || it->row == NULL) continue;
    row = it->row;
    if (svx < row->x || svx >= row->x + row->w) continue;
    if (svy < row->y || svy >= row->y + row->h) continue;
    {
      sb_t out;
      char* res = NULL;
      sb_init(&out);
      item_extract_copy_text(it, &out);
      if (out.len > 0) res = xstrdup(sb_str(&out));
      sb_free(&out);
      return res;
    }
  }
  return NULL;
}

/* 右键菜单用：复制鼠标所在那条消息的原文 */
bool_t chat_copy_message_at(chat_view_t* cv, int32_t wx, int32_t wy) {
  char* text = chat_item_text_at(cv, wx, wy);
  bool_t ok = FALSE;
  if (text != NULL && text[0] != '\0') {
    ok = clip_set_text_utf8(text);
  }
  TKMEM_FREE(text);
  return ok;
}

/* ---------------- 鼠标 ---------------- */

#define SEL_DRAG_MIN 4   /* 超过这个距离才算“在选字”：不然工具行点一下就不能展开了 */
#define CLICK_GAP_MS 350 /* 连击间隔（双击/三击） */
#define CLICK_GAP_PX 8   /* 连击允许的位置抖动 */

/* “选区怎么没对上当鼠标位置看”：PIGUI_SELDEBUG=1 才打（只在按下/起来时打，不一帧一条） */
static int32_t s_sel_debug = -1;

static bool_t sel_debug_on(void) {
  if (s_sel_debug < 0) s_sel_debug = platform_env_exist("PIGUI_SELDEBUG") ? 1 : 0;
  return s_sel_debug == 1;
}

static void sel_dbg(const char* what, widget_t* sv, int32_t wx, int32_t wy, widget_t* leaf,
                    int32_t lx, int32_t ly, int32_t off) {
  point_t g;
  int32_t svx = 0, svy = 0;
  if (!sel_debug_on()) return;
  sv_point(sv, wx, wy, &svx, &svy);
  g.x = 0;
  g.y = 0;
  if (leaf != NULL) widget_to_global(leaf, &g);
  log_debug("piGui: 选区 %s 窗口=%d,%d sv局部=%d,%d 叶=%s 叶全局=%d,%d 叶局部=%d,%d 序号=%d\n", what,
            (int)wx, (int)wy, svx, svy,
            (leaf != NULL && widget_get_type(leaf) != NULL) ? widget_get_type(leaf) : "-", (int)g.x,
            (int)g.y, lx, ly, off);
}

static void sel_set(widget_t* w_a, int32_t a_off, widget_t* w_f, int32_t f_off) {
  int64_t ka = leaf_seq(w_a);
  int64_t kf = leaf_seq(w_f);
  s_sel.key_a = ka;
  s_sel.a_off = a_off;
  s_sel.key_f = kf;
  s_sel.f_off = f_off;
  s_sel.has = (ka != kf) || (a_off != f_off); /* 空选区不算选区 */
}

/* 拖动时只改“拖到哪头”，按下那头留着（不然每帧重新命中会把锚点碰小一跳） */
static void sel_set_end(widget_t* w_f, int32_t f_off) {
  int64_t kf = leaf_seq(w_f);
  s_sel.key_f = kf;
  s_sel.f_off = f_off;
  s_sel.has = (s_sel.key_a != kf) || (s_sel.a_off != f_off);
}

static widget_t* walk_by_key(widget_t* w, int64_t key) {
  int32_t i;
  widget_t* got;
  if (w == NULL) return NULL;
  if (is_leaf(w) && leaf_seq(w) == key) return w;
  if (w->children != NULL) {
    for (i = 0; i < (int32_t)w->children->size; i++) {
      got = walk_by_key(WIDGET(w->children->elms[i]), key);
      if (got != NULL) return got;
    }
  }
  return NULL;
}

static widget_t* leaf_by_key(int64_t key) {
  return (key < 0) ? NULL : walk_by_key(s_sv, key);
}

static void sel_invalidate(void) {
  if (s_sv != NULL) widget_invalidate_force(s_sv, NULL);
}

/* 拖到边缘外：跟着滚一点，让选区能超出可视区 */
static void sel_autoscroll(widget_t* sv, int32_t vpy) {
  int32_t cur = (int32_t)SCROLL_VIEW(sv)->yoffset;
  int32_t vh = (int32_t)SCROLL_VIEW(sv)->virtual_h;
  int32_t max = (vh > sv->h) ? (vh - sv->h) : 0;
  int32_t want = cur;
  /* vpy 是视口坐标（0..sv->h）：拖到顶上（vpy < 0）应往上滚（减 yoffset），以前写反了 +24 */
  if (vpy < 0) want = cur - 24;
  else if (vpy < 12) want = cur - (12 - vpy);
  else if (vpy >= sv->h) want = cur + 24;
  else if (vpy > sv->h - 12) want = cur + (12 - (sv->h - vpy));
  if (want < 0) want = 0;
  if (want > max) want = max;
  if (want != cur) {
    scroll_view_set_offset(sv, 0, want);
    sel_invalidate();
  }
}

/* 选词 / 选整行：code_view 按字节，label 按 UTF-16 下标 */
static void code_expand(code_paint_ctx_t* pc, int32_t* a, int32_t* b, bool_t whole_line) {
  const char* t;
  uint32_t len;
  uint32_t i, j;
  wchar_t wb[3];
  if (pc == NULL || pc->doc == NULL || pc->doc->text == NULL) return;
  t = pc->doc->text;
  len = (uint32_t)strlen(t);
  if ((uint32_t)*a >= len) return;
  if (whole_line) {
    i = (uint32_t)*a;
    while (i > 0 && t[i - 1] != '\n') i--;
    j = i;
    while (j < len && t[j] != '\n') j++;
    *a = (int32_t)i;
    *b = (int32_t)j;
    return;
  }
  {
    uint32_t wl = 1;
    uint32_t nb = cp_to_w(t, len, (uint32_t)*a, wb, &wl);
    bool_t word = cp_is_word((uint32_t)wb[0]);
    if (nb == 0) return;
    i = (uint32_t)*a;
    j = i + nb;
    if (!word) {
      *a = (int32_t)i;
      *b = (int32_t)j;
      return;
    }
    while (i > 0) {
      uint32_t prev = i - 1;
      wchar_t wb2[3];
      uint32_t wl2 = 1;
      uint32_t nb2;
      while (prev > 0 && (((unsigned char)t[prev]) & 0xC0) == 0x80) prev--;
      nb2 = cp_to_w(t, len, prev, wb2, &wl2);
      if (nb2 == 0 || !cp_is_word((uint32_t)wb2[0])) break;
      i = prev;
    }
    while (j < len) {
      wchar_t wb2[3];
      uint32_t wl2 = 1;
      uint32_t nb2 = cp_to_w(t, len, j, wb2, &wl2);
      if (nb2 == 0 || !cp_is_word((uint32_t)wb2[0])) break;
      j += nb2;
    }
    *a = (int32_t)i;
    *b = (int32_t)j;
  }
}

static void label_expand(widget_t* lb, int32_t* a, int32_t* b, bool_t whole_line) {
  int32_t n = (int32_t)lb->text.size;
  int32_t i, j;
  if (n <= 0 || *a < 0 || *a >= n) return;
  if (whole_line) {
    *a = 0;
    *b = n;
    return;
  }
  {
    bool_t word = cp_is_word((uint32_t)lb->text.str[*a]);
    i = *a;
    j = *a + 1;
    if (!word) {
      *b = j;
      return;
    }
    while (i > 0 && cp_is_word((uint32_t)lb->text.str[i - 1])) i--;
    while (j < n && cp_is_word((uint32_t)lb->text.str[j])) j++;
    *a = i;
    *b = j;
  }
}

static void leaf_expand(widget_t* w, int32_t* a, int32_t* b, bool_t whole_line) {
  if (leaf_is_code(w)) code_expand(leaf_pc(w), a, b, whole_line);
  else label_expand(w, a, b, whole_line);
}

/* 聊天区一旦形成选区，把焦点从输入框/过滤框移开，避免 Ctrl+C 和 Esc 被输入框抢走 */
static void sel_blur_input(void) {
  input_method_t* im = input_method();
  if (im != NULL && im->widget != NULL) {
    widget_t* iw = im->widget;
    widget_set_focused(iw, FALSE);
    if (im->widget == iw) input_method_request(im, NULL);
  }
}

/* 判断 (svx, svy) 是否落在聊天区内的可点击按钮（如代码块「复制」按钮）上 */
static bool_t button_at_walk(widget_t* w, int32_t svx, int32_t svy, int32_t acc_x, int32_t acc_y) {
  int32_t cx = acc_x + w->x;
  int32_t cy = acc_y + w->y;
  int32_t i;
  if (!w->visible) return FALSE;
  if (svx < cx || svx >= cx + w->w || svy < cy || svy >= cy + w->h) return FALSE;
  if (tk_str_eq(widget_get_type(w), WIDGET_TYPE_BUTTON)) return TRUE;
  /* 图片缩略图（view，点开看图器）和提问卡片的选项条（list_item，点选答案）也是“可点的非文字
     控件”：不挡住的话按下时会走下面的“吸附最近文字叶子”，把人带进拖选状态（点开图片后鼠标
     一动就在选字了）。 */
  if (w->name != NULL && (tk_str_eq(w->name, "imgthumb") || tk_str_eq(w->name, "qopt"))) return TRUE;
  if (w->children != NULL) {
    for (i = (int32_t)w->children->size - 1; i >= 0; i--) {
      if (button_at_walk(WIDGET(w->children->elms[i]), svx, svy, cx, cy)) return TRUE;
    }
  }
  return FALSE;
}

static bool_t button_at_sv(widget_t* sv, int32_t svx, int32_t svy) {
  int32_t i;
  if (sv == NULL || sv->children == NULL) return FALSE;
  for (i = (int32_t)sv->children->size - 1; i >= 0; i--) {
    if (button_at_walk(WIDGET(sv->children->elms[i]), svx, svy, 0, 0)) return TRUE;
  }
  return FALSE;
}

static bool_t chat_point_on_bar(int32_t wx, int32_t wy);

static bool_t chat_covered_by_overlay(widget_t* sv, int32_t wx, int32_t wy) {
  widget_t* win;
  widget_t* anc;
  int32_t i;
  bool_t past = FALSE;
  if (sv == NULL) return FALSE;
  win = widget_get_window(sv);
  if (win == NULL || win->children == NULL) return FALSE;
  anc = sv;
  while (anc->parent != NULL && anc->parent != win) anc = anc->parent;
  for (i = 0; i < (int32_t)win->children->size; i++) {
    widget_t* ch = WIDGET(win->children->elms[i]);
    if (ch == anc) {
      past = TRUE;
      continue;
    }
    if (!past || ch == NULL || !ch->visible || !ch->sensitive) continue;
    if (wx >= ch->x && wy >= ch->y && wx < ch->x + ch->w && wy < ch->y + ch->h) {
      return TRUE;
    }
  }
  return FALSE;
}

static ret_t on_chat_pointer_down(void* ctx, event_t* e) {
  widget_t* sv = (widget_t*)ctx;
  pointer_event_t* evt = pointer_event_cast(e);
  widget_t* leaf;
  int32_t lx = 0, ly = 0;
  int32_t off = 0;
  int32_t svx = 0, svy = 0, vpx = 0, vpy = 0;
  bool_t exact = TRUE;
  if (sv == NULL || evt == NULL) return RET_OK;
  if (SCROLL_VIEW(sv)->yslidable) return RET_OK; /* 移动端触摸拖拽滚屏优先，不抢拖选 */
  if (chat_covered_by_overlay(sv, (int32_t)evt->x, (int32_t)evt->y)) return RET_OK;
  if (chat_point_on_bar((int32_t)evt->x, (int32_t)evt->y)) return RET_OK; /* 滚动条：交给它自己拖 */
  sv_point_both(sv, (int32_t)evt->x, (int32_t)evt->y, &svx, &svy, &vpx, &vpy);
  if (vpx < 0 || vpy < 0 || vpx >= sv->w || vpy >= sv->h) {
    /* 点在聊天区外面（比如侧栏、输入框）：清掉选区 */
    if (s_sel.has) {
      chat_clear_selection();
      sel_invalidate();
    }
    return RET_OK;
  }
  if (button_at_sv(sv, svx, svy)) {
    /* 点在代码块「复制」等按钮上：不抢按钮事件 */
    return RET_OK;
  }
  leaf = leaf_at_sv(sv, svx, svy, &lx, &ly);
  if (leaf == NULL) {
    /* 点在聊天区行尾空白或段间距：吸附到最近叶子，允许从空白处起拖 */
    exact = FALSE;
    leaf = leaf_nearest_sv(sv, svx, svy, &lx, &ly);
  }
  if (leaf == NULL) {
    if (s_sel.has) {
      chat_clear_selection();
      sel_invalidate();
    }
    return RET_OK;
  }
  if (!leaf_hit(leaf, lx, ly, &off)) return RET_OK;
  s_sel.dragging = TRUE;
  s_sel.moved = FALSE;
  s_sel.down_exact = exact;
  s_sel.down_x = (int32_t)evt->x;
  s_sel.down_y = (int32_t)evt->y;
  /* 连击计数：同一个叶子（按键比，行重建后也算同一个）、时间距离也对得上才累加 */
  if (exact && s_click.key == leaf_seq(leaf) && e->time != 0 && s_click.t != 0 &&
      (int32_t)(e->time - s_click.t) < CLICK_GAP_MS &&
      tk_abs((int32_t)evt->x - s_click.x) < CLICK_GAP_PX &&
      tk_abs((int32_t)evt->y - s_click.y) < CLICK_GAP_PX) {
    s_click.n++;
  } else {
    s_click.n = exact ? 1 : 0;
  }
  s_click.t = e->time;
  s_click.x = (int32_t)evt->x;
  s_click.y = (int32_t)evt->y;
  s_click.key = exact ? leaf_seq(leaf) : -1;
  sel_set(leaf, off, leaf, off);
  sel_dbg("按下", sv, (int32_t)evt->x, (int32_t)evt->y, leaf, lx, ly, off);
  sel_invalidate();
  return RET_OK;
}

static ret_t on_chat_pointer_move(void* ctx, event_t* e) {
  widget_t* sv = (widget_t*)ctx;
  pointer_event_t* evt = pointer_event_cast(e);
  int32_t dx, dy;
  widget_t* leaf;
  int32_t lx = 0, ly = 0;
  int32_t off = 0;
  int32_t svx = 0, svy = 0, vpx = 0, vpy = 0;
  if (sv == NULL || evt == NULL || !s_sel.dragging) return RET_OK;
  dx = (int32_t)evt->x - s_sel.down_x;
  dy = (int32_t)evt->y - s_sel.down_y;
  if (!s_sel.moved && (tk_abs(dx) + tk_abs(dy)) < SEL_DRAG_MIN) return RET_OK;
  s_sel.moved = TRUE;
  /* RET_STOP 让事件不再往下传：hover 那套（手型、行高亮）自然冻住 */
  sv_point_both(sv, (int32_t)evt->x, (int32_t)evt->y, &svx, &svy, &vpx, &vpy);
  if (vpy < 12 || vpy > sv->h - 12) {
    sel_autoscroll(sv, vpy);
    sv_point_both(sv, (int32_t)evt->x, (int32_t)evt->y, &svx, &svy, &vpx, &vpy);
  }
  leaf = (vpx >= 0 && vpy >= 0 && vpx < sv->w && vpy < sv->h)
             ? leaf_at_sv(sv, svx, svy, &lx, &ly)
             : NULL;
  /* 鼠标拖到行尾空白或段间距时，吸附到最近叶子，避免选区卡死 */
  if (leaf == NULL) {
    int32_t cl_svy = svy;
    int32_t yoff = (int32_t)SCROLL_VIEW(sv)->yoffset;
    if (vpy < 0) cl_svy = yoff;
    else if (vpy >= sv->h) cl_svy = yoff + sv->h - 1;
    leaf = leaf_nearest_sv(sv, svx, cl_svy, &lx, &ly);
  }
  if (leaf != NULL && leaf_hit(leaf, lx, ly, &off)) {
    int64_t prev_k = s_sel.key_f;
    int32_t prev_o = s_sel.f_off;
    sel_set_end(leaf, off);
    if (s_sel.has) sel_blur_input();
    /* 只有选中终点真正变了才重画，避免在同一字符内每移动 1px 就整屏重绘 */
    if (s_sel.key_f != prev_k || s_sel.f_off != prev_o) sel_invalidate();
  }
  return RET_STOP;
}

static ret_t on_chat_pointer_up(void* ctx, event_t* e) {
  widget_t* sv = (widget_t*)ctx;
  bool_t was_moved = FALSE;
  (void)e;
  if (sv == NULL || !s_sel.dragging) return RET_OK;
  was_moved = s_sel.moved;
  s_sel.dragging = FALSE;
  if (!was_moved) {
    if (s_sel.down_exact && s_click.n >= 2) {
      widget_t* wa = leaf_by_key(s_sel.key_a);
      if (wa != NULL) {
        /* 双击选词 / 三击选整行 */
        int32_t a = s_sel.a_off;
        int32_t b = s_sel.a_off;
        leaf_expand(wa, &a, &b, s_click.n >= 3 ? TRUE : FALSE);
        sel_set(wa, a, wa, b);
        if (s_sel.has) sel_blur_input();
        if (sel_debug_on()) log_debug("piGui: 选区 连击 n=%d 范 [%d,%d)\n", s_click.n, a, b);
        sel_invalidate();
      }
      return RET_STOP;
    } else {
      /* 只是点了一下（展开/收起工具行、点复制按钮）：清掉选区并放行 RET_OK，让子控件正常收到 UP/CLICK */
      chat_clear_selection();
      sel_invalidate();
      return RET_OK;
    }
  }
  return RET_STOP;
}

/* 聊天滚动条（bar_chat）是 scroll_view 的兄弟控件，但几何上盖在它右边 10px 内。
   拖选监听的 BEFORE_CHILDREN 比滚动条自己的滑块更早看到按下/移动；不排除这块的话，
   按下滚动条会被当成拖选文字：选区抢走 pointer move（RET_STOP），滑块收不到移动，
   看起来就是滚动条按了不动、松手还选中一片文字。 */
static widget_t* s_sel_bar = NULL;

static bool_t chat_point_on_bar(int32_t wx, int32_t wy) {
  point_t p;
  if (s_sel_bar == NULL || !s_sel_bar->visible || s_sel_bar->w <= 0 || s_sel_bar->h <= 0)
    return FALSE;
  p.x = 0;
  p.y = 0;
  widget_to_screen(s_sel_bar, &p);
  return (wx >= p.x && wx < p.x + s_sel_bar->w && wy >= p.y && wy < p.y + s_sel_bar->h) ? TRUE
                                                                                       : FALSE;
}

void chat_wire_selection(widget_t* sv) {
  widget_t* win;
  s_sv = sv;
  s_sel_bar = NULL;
  chat_clear_selection();
  if (sv == NULL) return;
  if (sv->parent != NULL) s_sel_bar = widget_lookup(sv->parent, "bar_chat", FALSE);
  /* 桌面端靠滚轮和右侧滚动条滚屏，关掉 scroll_view 左键内容拖拽，否则跟左键拖选文字打架 */
  scroll_view_set_xslidable(sv, FALSE);
  scroll_view_set_yslidable(sv, FALSE);
  win = widget_get_window(sv);
  if (win == NULL) return;
  widget_on(win, EVT_POINTER_DOWN_BEFORE_CHILDREN, on_chat_pointer_down, sv);
  widget_on(win, EVT_POINTER_MOVE_BEFORE_CHILDREN, on_chat_pointer_move, sv);
  widget_on(win, EVT_POINTER_UP_BEFORE_CHILDREN, on_chat_pointer_up, sv);
}

/* ---------- 行内样式：切段 + 自己按实测像素宽排版 ---------- */
typedef struct _md_piece {
  int32_t run;
  int32_t off;
  int32_t len;
  int32_t w;
  bool_t space;
} md_piece_t;

static const char* md_run_style(const char* base, int32_t rs) {
  bool_t dim = base != NULL && (tk_str_eq(base, "t_dim") || tk_str_eq(base, "t_dim_bold"));
  bool_t head = base != NULL && tk_str_eq(base, "t_head");
  switch (rs) {
    case RUN_BOLD:
      return dim ? "t_dim_bold" : "t_head";
    case RUN_EM:
      return head ? "t_head" : (dim ? "t_dim_em" : "t_md_em");
    case RUN_CODE:
      return dim ? "t_dim_code" : "t_md_code";
    case RUN_LINK:
      return dim ? "t_dim_link" : "t_md_link";
    case RUN_STRIKE:
      return dim ? "t_dim_strike" : "t_md_strike";
    case RUN_MARKER:
      return "t_md_marker";
    default:
      return base;
  }
}

static uint32_t mdu8_cp(const char* s, uint32_t n, uint32_t i) {
  uint8_t c = (uint8_t)s[i];
  /* 续字节必须掩 & 0x3F 并验 (b & 0xC0) == 0x80：以前不掩码，
   * '中' U+4E2D 会被解成 0x6EAD、'😀' 解成 0x9F680，判宽全乱。 */
  if (c < 0x80) return c;
  if ((c & 0xE0) == 0xC0 && i + 1 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80)
    return ((uint32_t)(c & 0x1F) << 6) | ((uint8_t)s[i + 1] & 0x3F);
  if ((c & 0xF0) == 0xE0 && i + 2 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80 &&
      ((uint8_t)s[i + 2] & 0xC0) == 0x80)
    return ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)((uint8_t)s[i + 1] & 0x3F) << 6) |
           ((uint8_t)s[i + 2] & 0x3F);
  if ((c & 0xF8) == 0xF0 && i + 3 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80 &&
      ((uint8_t)s[i + 2] & 0xC0) == 0x80 && ((uint8_t)s[i + 3] & 0xC0) == 0x80)
    return ((uint32_t)(c & 0x07) << 18) | ((uint32_t)((uint8_t)s[i + 1] & 0x3F) << 12) |
           ((uint32_t)((uint8_t)s[i + 2] & 0x3F) << 6) | ((uint8_t)s[i + 3] & 0x3F);
  return c; /* 非法/截断：当单字节 */
}

/* 实际该走几字节（和 mdu8_cp 的解码一致）。拿 mdu8_len(cp) 反推长度在截断/非法
 * 字节上会多走（1变2），把 j 推过 n → memcpy 越界读堆。 */
static uint32_t mdu8_step(const char* s, uint32_t n, uint32_t i) {
  uint8_t c = (uint8_t)s[i];
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0 && i + 1 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80) return 2;
  if ((c & 0xF0) == 0xE0 && i + 2 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80 &&
      ((uint8_t)s[i + 2] & 0xC0) == 0x80)
    return 3;
  if ((c & 0xF8) == 0xF0 && i + 3 < n && ((uint8_t)s[i + 1] & 0xC0) == 0x80 &&
      ((uint8_t)s[i + 2] & 0xC0) == 0x80 && ((uint8_t)s[i + 3] & 0xC0) == 0x80)
    return 4;
  return 1;
}

/* 中日韩 / 全角标点 / emoji：一个字就是一个换行单位；英文单词才整块换行 */
static bool_t md_wide(uint32_t cp) {
  return (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
         (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
         (cp >= 0xFE30 && cp <= 0xFE6F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
         (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x3FFFD) ||
         (cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF);
}

static void md_run_reset(md_state_t* st) {
  int32_t i = 0;
  for (i = 0; i < st->nrun; i++) sb_clear(&st->run[i].s);
  st->nrun = 0;
}

static void md_run_add(md_state_t* st, const char* text, uint32_t n) {
  int32_t cur = st->span_n > 0 ? st->span[st->span_n - 1] : RUN_PLAIN;
  if (text == NULL || n == 0) return;
  if (st->nrun > 0 && st->run[st->nrun - 1].style == cur) {
    sb_append_n(&st->run[st->nrun - 1].s, text, (size_t)n);
    return;
  }
  if (st->nrun >= MD_MAX_RUNS) {
    sb_append_n(&st->run[MD_MAX_RUNS - 1].s, text, (size_t)n);
    return;
  }
  st->run[st->nrun].style = cur;
  sb_append_n(&st->run[st->nrun].s, text, (size_t)n);
  st->nrun++;
}

/* 同时进“纯文本”和“分段”两套缓冲（表格/代码块用纯文本那套） */
static void md_add(md_state_t* st, const char* text) {
  sb_append(&st->text, text);
  md_run_add(st, text, (uint32_t)strlen(text));
}

/* label 的“自适应宽度”= 文字 advance 之和 + 1px 余量 + 左右 margin（样式没写 margin 时默认 2+2）。
 * 行内排版要的是纯文字 advance，不然每个分段之间会被塞进 4~5px 的缝，中文看着就一个一个字散开。 */
static void md_label_margins(widget_t* lb, int32_t* ml, int32_t* mr) {
  style_t* st = lb != NULL ? lb->astyle : NULL; /* label_resize_to_content 里已经 update_style */
  int32_t margin = 2;
  *ml = 2;
  *mr = 2;
  if (st != NULL) {
    margin = style_get_int(st, STYLE_ID_MARGIN, 2);
    *ml = style_get_int(st, STYLE_ID_MARGIN_LEFT, margin);
    *mr = style_get_int(st, STYLE_ID_MARGIN_RIGHT, margin);
  }
}

/* 按 (base, rs) 解析并缓存字体对象、实际像素字号、基线高度与 ASCII 字宽表。
 * 同一段落/消息内每种样式只走一次 AWTK 控件样式解析，后续测宽全部 O(1)/直查字模缓存，
 * 不再逐字调用 widget_set_text_utf8 + label_resize_to_content。 */
static bool_t md_ensure_meas(md_state_t* st, const char* base, int32_t rs) {
  widget_t* lb;
  const char* want;
  char fname[64];
  font_t* font = NULL;
  int32_t px = 0;
  int32_t i;
  if (st == NULL || rs < 0 || rs >= RUN_N) return FALSE;
  want = md_run_style(base, rs);
  if (want == NULL) want = "t_md";
  if (st->meas_font[rs] != NULL && st->meas_style[rs] != NULL &&
      strcmp(st->meas_style[rs], want) == 0) {
    return TRUE;
  }
  lb = st->meas[rs];
  if (lb == NULL) {
    lb = add_label(st->row, want, "Hx \xe4\xb8\x80");
    st->meas[rs] = lb;
    if (lb != NULL) widget_set_visible(lb, FALSE);
  } else {
    widget_use_style(lb, want);
    widget_set_text_utf8(lb, "Hx \xe4\xb8\x80");
  }
  st->meas_style[rs] = want;
  st->meas_font[rs] = NULL;
  st->meas_px[rs] = 0;
  st->meas_asc[rs] = 0;
  st->meas_h[rs] = 0;
  for (i = 0; i < 128; i++) st->meas_ascii[rs][i] = -1;
  if (lb == NULL) return FALSE;
  if (label_resize_to_content(lb, 0, 0xffff, 0, 0xffff) == RET_OK) {
    st->meas_h[rs] = lb->h;
  }
  md_label_margins(lb, &st->meas_ml[rs], &st->meas_mr[rs]);
  px = leaf_font_px(lb, fname, sizeof(fname), &font);
  if (px <= 0 || font == NULL) return FALSE;
  st->meas_font[rs] = font;
  st->meas_px[rs] = px;
  {
    font_vmetrics_t vm = font_get_vmetrics(font, (font_size_t)px);
    st->meas_asc[rs] = vm.ascent > 0 ? (int32_t)vm.ascent : 0;
  }
  return TRUE;
}

static int32_t md_measure_n(md_state_t* st, const char* base, int32_t rs, const char* text,
                            uint32_t len, int32_t* h_out) {
  font_t* font;
  int32_t px;
  uint32_t i;
  bool_t all_ascii = TRUE;
  if (text == NULL || len == 0) return 0;
  if (!md_ensure_meas(st, base, rs)) return 0;
  if (h_out != NULL) *h_out = st->meas_h[rs];
  font = st->meas_font[rs];
  px = st->meas_px[rs];

  /* 快速路径 1：纯 ASCII 词（英文单词、空格、数字、符号），走 128 项字宽缓存 */
  for (i = 0; i < len; i++) {
    if (((unsigned char)text[i]) >= 0x80) {
      all_ascii = FALSE;
      break;
    }
  }
  if (all_ascii) {
    int32_t phys_w = 0;
    float_t dpr = chat_dpr();
    for (i = 0; i < len; i++) {
      unsigned char ch = (unsigned char)text[i];
      int16_t adv = st->meas_ascii[rs][ch];
      if (adv < 0) {
        glyph_t g;
        g.advance = 0;
        if (font_get_glyph(font, (wchar_t)ch, (font_size_t)px, &g) == RET_OK || g.advance > 0) {
          adv = (int16_t)g.advance;
        } else {
          adv = (int16_t)tk_roundi((float_t)(px / 2) * dpr);
        }
        st->meas_ascii[rs][ch] = adv;
      }
      phys_w += (int32_t)adv;
    }
    return tk_roundi((float_t)phys_w / dpr);
  }

  /* 快速路径 2：单个 BMP 码点（绝大多数中文汉字、全角标点），零拷贝直查字模缓存 */
  if (mdu8_step(text, len, 0) == len) {
    uint32_t cp = mdu8_cp(text, len, 0);
    if (cp < 0x10000) {
      glyph_t g;
      float_t dpr = chat_dpr();
      g.advance = 0;
      if (font_get_glyph(font, (wchar_t)cp, (font_size_t)px, &g) == RET_OK || g.advance > 0) {
        return tk_roundi((float_t)g.advance / dpr);
      }
      return cp > 0xFF ? px : (px / 2);
    }
  }

  /* 通用路径：emoji 代理对或混合非 ASCII 字符串（优先栈缓冲，零堆分配） */
  {
    char sbuf[256];
    wchar_t wbuf[256];
    char* tmp = sbuf;
    wchar_t* wp = wbuf;
    uint32_t wcap = (uint32_t)(sizeof(wbuf) / sizeof(wbuf[0]));
    int32_t w = 0;
    if (len >= sizeof(sbuf)) {
      tmp = (char*)TKMEM_ALLOC((size_t)len + 1);
      wcap = len + 2;
      wp = (wchar_t*)TKMEM_ALLOC((size_t)wcap * sizeof(wchar_t));
    }
    if (tmp != NULL && wp != NULL) {
      memcpy(tmp, text, (size_t)len);
      tmp[len] = '\0';
      tk_utf8_to_utf16(tmp, wp, wcap);
      w = code_measure_wstr(font, px, wp, (uint32_t)wcslen(wp));
    }
    if (tmp != sbuf && tmp != NULL) TKMEM_FREE(tmp);
    if (wp != wbuf && wp != NULL) TKMEM_FREE(wp);
    return w;
  }
}

static int32_t md_measure(md_state_t* st, const char* base, int32_t rs, const char* text,
                          int32_t* h_out) {
  if (text == NULL || *text == '\0') return 0;
  return md_measure_n(st, base, rs, text, (uint32_t)strlen(text), h_out);
}

/* 取该 label 实际渲染时的字体基线高度（ascent，像素）：
 * 正文（雅黑，ascent≈1.06 EM）与行内代码（Consolas，ascent≈0.74 EM）即使字号接近，
 * 顶对齐时基线也相差 5~6px，导致行内代码看着一直偏上。按真实 ascent 对齐基线。 */
static int32_t md_label_ascent(widget_t* lb) {
  style_t* st = lb != NULL ? lb->astyle : NULL;
  font_manager_t* fm = font_manager();
  const char* fname = NULL;
  int32_t fsize = 0;
  font_t* font = NULL;
  float_t base_size = 0.0f;
  int32_t px = 0;
  font_vmetrics_t vm;
  if (st == NULL || fm == NULL) return 0;
  fname = style_get_str(st, STYLE_ID_FONT_NAME, NULL);
  fname = system_info_fix_font_name(fname);
  fsize = style_get_int(st, STYLE_ID_FONT_SIZE, TK_DEFAULT_FONT_SIZE);
  if (fsize <= 0) return 0;
  font = font_manager_get_font(fm, fname, (font_size_t)fsize);
  if (font == NULL) return 0;
  base_size = (float_t)fsize;
  if (font_manager_get_standard_font_size(fm)) {
    vm = font_get_vmetrics(font, (font_size_t)fsize);
    if (vm.units_per_em > 0 && vm.font_ascender > vm.font_descender) {
      base_size =
          (float_t)fsize * (float_t)(vm.font_ascender - vm.font_descender) / (float_t)vm.units_per_em;
    }
  }
  px = tk_roundi(system_info()->font_scale * base_size);
  if (px < 1) px = 1;
  if (px > 0xFFFF) px = 0xFFFF;
  vm = font_get_vmetrics(font, (font_size_t)px);
  return vm.ascent > 0 ? (int32_t)vm.ascent : 0;
}

static void md_line_flush(md_state_t* st, const char* base, int32_t x, int32_t maxw,
                          const md_piece_t* pc, int32_t np) {
  int32_t px = x;
  int32_t lh = 0;
  int32_t max_asc = 0;
  int32_t i = 0;
  widget_t* lbs[MD_MAX_PIECE];
  int32_t asc[MD_MAX_PIECE];
  int32_t nlb = 0;
  while (i < np) {
    const md_run_t* r = st->run + pc[i].run;
    int32_t j = i;
    int32_t w = pc[i].w;
    int32_t len = 0;
    char* txt = NULL;
    widget_t* lb = NULL;
    int32_t ml = 0;
    int32_t mr = 0;
    int32_t avail = 0;
    int32_t h = 0;
    /* 相邻、同一样式的分段并成一个 label：中文一个字是一个分段，
     * 不然一行中文要几百个 label（慢，也容易被宽度边界卡住）。 */
    while (j + 1 < np && pc[j + 1].run == pc[i].run &&
           pc[j + 1].off == pc[j].off + pc[j].len) {
      j++;
      w += pc[j].w;
    }
    len = pc[j].off + pc[j].len - pc[i].off;
    {
      char sbuf[512];
      txt = (len < (int32_t)sizeof(sbuf)) ? sbuf : (char*)TKMEM_ALLOC((size_t)len + 1);
      if (txt != NULL) {
        memcpy(txt, sb_str(&r->s) + pc[i].off, (size_t)len);
        txt[len] = '\0';
        /* 对合并后的整段文本一次性算总宽，消除高分屏下逐字四舍五入累计误差 */
        {
          int32_t exact_w = md_measure_n(st, base, r->style, txt, (uint32_t)len, NULL);
          if (exact_w > 0) w = exact_w;
        }
        lb = add_label(st->row, md_run_style(base, r->style), txt);
        if (lb != NULL) {
          /* 已算好精确单行像素宽 w 与行高 meas_h：直接定位，省去每段 label_resize_to_content
           * 重新做 glyphs_t 分配与行解析（长思考过程/长段落展开提速 5~10 倍） */
          if (md_ensure_meas(st, base, r->style) && st->meas_h[r->style] > 0) {
            ml = st->meas_ml[r->style];
            mr = st->meas_mr[r->style];
            h = st->meas_h[r->style];
            widget_move_resize(lb, px - ml, st->y, w + ml + mr + 2, h);
          } else {
            md_label_margins(lb, &ml, &mr);
            avail = x + maxw - px;
            if (avail < w + ml + mr + 4) avail = w + ml + mr + 4;
            h = label_layout(lb, px - ml, st->y, avail);
          }
          if (h > lh) lh = h;
          if (nlb < MD_MAX_PIECE) {
            int32_t a = (md_ensure_meas(st, base, r->style) && st->meas_asc[r->style] > 0)
                            ? st->meas_asc[r->style]
                            : md_label_ascent(lb);
            lbs[nlb] = lb;
            asc[nlb] = a;
            if (a > max_asc) max_asc = a;
            nlb++;
          }
          if (st->out_body != NULL && *st->out_body == NULL) *st->out_body = lb;
        }
        if (txt != sbuf) TKMEM_FREE(txt);
      }
    }
    px += w;
    i = j + 1;
  }
  /* 按真实字体基线（ascent）对齐本行所有分段，彻底解决等宽行内代码比正文偏上的问题。 */
  for (i = 0; i < nlb; i++) {
    if (lbs[i] != NULL) {
      int32_t dy = 0;
      if (max_asc > 0 && asc[i] > 0) {
        dy = max_asc - asc[i];
      } else if (lbs[i]->h < lh) {
        dy = (lh - lbs[i]->h) / 2;
      }
      if (dy > 0) {
        widget_move(lbs[i], lbs[i]->x, st->y + dy);
        if (dy + lbs[i]->h > lh) lh = dy + lbs[i]->h;
      }
    }
  }
  if (lh > 0) st->y += lh;
}

static void md_trim_tail(md_state_t* st, md_piece_t* pc, int32_t* np, int32_t* cur_w) {
  while (*np > 0 && pc[*np - 1].space) {
    *cur_w -= pc[*np - 1].w;
    (*np)--;
  }
}

static void md_emit_inline(md_state_t* st, const char* style, int32_t indent_px) {
  int32_t x = st->pad + indent_px;
  int32_t maxw = st->inner_w - indent_px;
  md_piece_t pc[MD_MAX_PIECE];
  int32_t np = 0;
  int32_t cur_w = 0;
  int32_t base_h = 0;
  int32_t r = 0;
  if (maxw <= 0 || st->nrun <= 0) return;
  md_measure(st, style, RUN_PLAIN, "Hx \xe4\xb8\x80", &base_h);
  if (base_h <= 0) base_h = (int32_t)(22 * chat_scale());
  for (r = 0; r < st->nrun && r < MD_MAX_RUNS; r++) {
    const char* txt = sb_str(&st->run[r].s);
    uint32_t n = (uint32_t)st->run[r].s.len;
    uint32_t i = 0;
    if (txt == NULL) continue;
    while (i < n) {
      uint32_t j = 0;
      uint32_t cp = mdu8_cp(txt, n, i);
      bool_t space = FALSE;
      if (cp == '\n') {
        md_trim_tail(st, pc, &np, &cur_w);
        if (np > 0) {
          md_line_flush(st, style, x, maxw, pc, np);
          np = 0;
          cur_w = 0;
        } else {
          st->y += base_h;
        }
        i++;
        continue;
      }
      if (cp == ' ' || cp == '\t') {
        j = i;
        while (j < n && (txt[j] == ' ' || txt[j] == '\t')) j++;
        space = TRUE;
      } else if (md_wide(cp)) {
        j = i + mdu8_step(txt, n, i);
      } else {
        j = i;
        while (j < n) {
          uint32_t c2 = mdu8_cp(txt, n, j);
          if (c2 == ' ' || c2 == '\t' || c2 == '\n' || md_wide(c2)) break;
          j += mdu8_step(txt, n, j);
        }
      }
      {
        int32_t w = md_measure_n(st, style, st->run[r].style, txt + i, j - i, NULL);
        if (w <= 0) {
          i = j;
          continue;
        }
        if (cur_w + w > maxw && np > 0) {
          md_trim_tail(st, pc, &np, &cur_w);
          md_line_flush(st, style, x, maxw, pc, np);
          np = 0;
          cur_w = 0;
        }
        if (np == 0 && space) {
          i = j;
          continue;
        }
        if (np < MD_MAX_PIECE) {
          pc[np].run = r;
          pc[np].off = (int32_t)i;
          pc[np].len = (int32_t)(j - i);
          pc[np].w = w;
          pc[np].space = space;
          np++;
          cur_w += w;
        } else {
          /* 宽屏下中文富文本一行极易超过 MD_MAX_PIECE：以前静默丢字。
           * 满了就先把已攒的折成一行，这个字开新行接着算。 */
          md_line_flush(st, style, x, maxw, pc, np);
          np = 0;
          cur_w = 0;
          pc[0].run = r;
          pc[0].off = (int32_t)i;
          pc[0].len = (int32_t)(j - i);
          pc[0].w = w;
          pc[0].space = FALSE; /* 新行行首不留空白 */
          np = 1;
          cur_w = w;
        }
      }
      i = j;
    }
  }
  md_trim_tail(st, pc, &np, &cur_w);
  if (np > 0) md_line_flush(st, style, x, maxw, pc, np);
  sb_clear(&st->text); /* 和 md_emit 一样：清掉，免得下一个块进来时又吐一遍 */
}

static bool_t md_inline_needed(md_state_t* st) {
  int32_t i = 0;
  if (st->nrun <= 0) return FALSE;
  for (i = 0; i < st->nrun; i++)
    if (st->run[i].style != RUN_PLAIN) return TRUE;
  return FALSE;
}

static void md_flush(md_state_t* st) {
  int32_t sc = (int32_t)(14 * chat_scale());
  const char* style = st->dim_base ? "t_dim" : "t_md";
  int32_t indent = st->quote * sc;
  if (st->kind == MD_KIND_CODE) {
    md_emit_code(st);
    md_run_reset(st);
    st->kind = MD_KIND_PLAIN;
    return;
  }
  switch (st->kind) {
    case MD_KIND_HEAD:
      style = st->dim_base ? "t_dim_bold" : (st->level <= 3 ? "t_head" : "t_md");
      break;
    case MD_KIND_LI:
      style = st->dim_base ? "t_dim" : "t_md";
      indent = st->level * sc;
      break;
    case MD_KIND_QUOTE:
      style = "t_dim";
      break;
    case MD_KIND_HR:
      style = "t_dim";
      indent = 0;
      break;
    default:
      break;
  }
  {
    int32_t y_before = st->y;
    if (md_inline_needed(st)) md_emit_inline(st, style, indent);
    else md_emit(st, style, indent);
    if (st->quote > 0 && st->y > y_before + 6) {
      int32_t bx = st->pad + (st->quote - 1) * (int32_t)(14 * chat_scale());
      int32_t bw = tk_max(3, (int32_t)(3 * chat_scale()));
      widget_t* bar = view_create(st->row, bx, y_before, bw, st->y - y_before - 6);
      if (bar != NULL) widget_use_style(bar, "quote_bar");
    }
  }
  md_run_reset(st);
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
        if (st->span_n < MD_MAX_SPAN) st->span[st->span_n++] = RUN_MARKER;
        md_add(st, d->task_mark == ' ' ? "☐ " : "☑ ");
        if (st->span_n > 0) st->span_n--;
      } else if (lvl < MD_MAX_LIST_LEVEL && st->list_kind[lvl] == 1) {
        char num[32];
        tk_snprintf(num, sizeof(num), "%d. ", st->ol_no[lvl]++);
        if (st->span_n < MD_MAX_SPAN) st->span[st->span_n++] = RUN_MARKER;
        md_add(st, num);
        if (st->span_n > 0) st->span_n--;
      } else {
        if (st->span_n < MD_MAX_SPAN) st->span[st->span_n++] = RUN_MARKER;
        md_add(st, "\xe2\x80\xa2 ");
        if (st->span_n > 0) st->span_n--;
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
    case MD_BLOCK_CODE: {
      MD_BLOCK_CODE_DETAIL* d = (MD_BLOCK_CODE_DETAIL*)detail;
      md_flush(st);
      st->kind = MD_KIND_CODE;
      st->code_lang[0] = '\0';
      if (d != NULL && d->lang.text != NULL && d->lang.size > 0) {
        size_t n = d->lang.size < sizeof(st->code_lang) - 1 ? d->lang.size
                                                            : sizeof(st->code_lang) - 1;
        memcpy(st->code_lang, d->lang.text, n);
        st->code_lang[n] = '\0';
      }
      break;
    }
    case MD_BLOCK_HTML:
      md_flush(st);
      st->kind = MD_KIND_CODE;
      st->code_lang[0] = '\0';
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
      st->n_cell_sp = 0;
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
/* 单元格太宽就按格数截断（只在超长单元格上触发，估算够用）。 */
static void md_add_rule(widget_t* parent, const char* style, int32_t x, int32_t y, int32_t w,
                        int32_t h) {
  widget_t* line = view_create(parent, x, y, w, h);
  if (line != NULL) widget_use_style(line, style);
}

/* 若表格单元格里有行内样式（`代码` / **粗体** / [链接] / ~~删除~~），组装 1 行 hl_doc_t 自绘 */
static hl_doc_t* md_build_cell_hl(const md_state_t* st, int32_t cell_idx, const char* text,
                                  bool_t is_head) {
  bool_t has_rich = FALSE;
  int32_t i = 0;
  uint32_t len = 0;
  uint32_t pos = 0;
  hl_doc_t* doc = NULL;
  uint8_t def_kind = is_head ? HL_BRIGHT : HL_PLAIN;

  for (i = 0; i < st->n_cell_sp; i++) {
    if ((int32_t)st->cell_sp[i].cell == cell_idx) {
      has_rich = TRUE;
      break;
    }
  }
  if (!has_rich || text == NULL || *text == '\0') return NULL;
  len = (uint32_t)strlen(text);
  doc = (hl_doc_t*)TKMEM_ZALLOC(hl_doc_t);
  if (doc == NULL) return NULL;
  doc->text = xstrdup(text);
  doc->lines = (hl_line_t*)TKMEM_ZALLOC(hl_line_t);
  if (doc->text == NULL || doc->lines == NULL) {
    hl_doc_free(doc);
    return NULL;
  }
  doc->n_lines = 1;
  doc->cap_lines = 1;
  doc->cap_spans = 32;
  doc->spans = (hl_span_t*)TKMEM_ALLOC(sizeof(hl_span_t) * doc->cap_spans);
  if (doc->spans == NULL) {
    hl_doc_free(doc);
    return NULL;
  }

  for (i = 0; i < st->n_cell_sp; i++) {
    if ((int32_t)st->cell_sp[i].cell != cell_idx) continue;
    {
      uint32_t so = st->cell_sp[i].off;
      uint32_t sl = st->cell_sp[i].len;
      if (so >= len) continue;
      if (so + sl > len) sl = len - so;
      if (so > pos) {
        if (doc->n_spans >= doc->cap_spans) {
          uint32_t nc = doc->cap_spans * 2u;
          hl_span_t* ns = (hl_span_t*)TKMEM_REALLOC(doc->spans, sizeof(hl_span_t) * nc);
          if (ns == NULL) break;
          doc->spans = ns;
          doc->cap_spans = nc;
        }
        doc->spans[doc->n_spans].off = pos;
        doc->spans[doc->n_spans].len = so - pos;
        doc->spans[doc->n_spans].kind = def_kind;
        doc->n_spans++;
      }
      if (sl > 0 && so >= pos) {
        if (doc->n_spans >= doc->cap_spans) {
          uint32_t nc = doc->cap_spans * 2u;
          hl_span_t* ns = (hl_span_t*)TKMEM_REALLOC(doc->spans, sizeof(hl_span_t) * nc);
          if (ns == NULL) break;
          doc->spans = ns;
          doc->cap_spans = nc;
        }
        doc->spans[doc->n_spans].off = so;
        doc->spans[doc->n_spans].len = sl;
        doc->spans[doc->n_spans].kind = st->cell_sp[i].kind;
        doc->n_spans++;
        pos = so + sl;
      }
    }
  }
  if (pos < len) {
    if (doc->n_spans >= doc->cap_spans) {
      uint32_t nc = doc->cap_spans * 2u;
      hl_span_t* ns = (hl_span_t*)TKMEM_REALLOC(doc->spans, sizeof(hl_span_t) * nc);
      if (ns != NULL) {
        doc->spans = ns;
        doc->cap_spans = nc;
      }
    }
    if (doc->n_spans < doc->cap_spans) {
      doc->spans[doc->n_spans].off = pos;
      doc->spans[doc->n_spans].len = len - pos;
      doc->spans[doc->n_spans].kind = def_kind;
      doc->n_spans++;
    }
  }
  doc->lines[0].first = 0;
  doc->lines[0].count = doc->n_spans;
  return doc;
}

/* 表格按列像素坐标排版：每格独立 label + 1px view 网格线。
 * 以前拼成一个纯文本字符串靠补 ASCII 空格对齐，但中文与 Consolas 空格不是整数倍关系、
 * 横线 ─ 与空格宽度也不一致，竖线 │ 和 ┼ 必然错位半格。改成真按列排布后像素级对齐，
 * 长单元格也能在各自列内自然换行，不截断文案。 */
static void md_render_table(md_state_t* st) {
  int32_t c = 0;
  int32_t r = 0;
  int32_t cols = st->cols;
  int32_t rows = cols > 0 ? st->ncell / cols : 0;
  int32_t nat_w[MD_MAX_TABLE_COLS];
  int32_t col_w[MD_MAX_TABLE_COLS];
  int32_t col_x[MD_MAX_TABLE_COLS];
  int32_t avail = st->content_w - 2 * st->pad - 2 * INNER_PAD;
  int32_t pad_x = tk_max(8, (int32_t)(10 * s_chat_scale));
  int32_t pad_y = tk_max(5, (int32_t)(6 * s_chat_scale));
  /* 网格线 2px（高缩放可到 3px），且左右外边框封口 */
  int32_t rule_w = tk_max(2, (int32_t)(1.6f * s_chat_scale + 0.5f));
  int32_t text_avail = 0;
  int32_t nat_sum = 0;
  int32_t tbl_w = 0;
  int32_t top_y = INNER_PAD;
  int32_t y = INNER_PAD;
  const char* style = tk_str_eq(md_code_style(), "t_code") ? "t_table" : md_code_style();
  widget_t* well = NULL;

  if (rows <= 0 || cols <= 0 || st->tbl_fail || avail <= 0) return;
  if (cols > MD_MAX_TABLE_COLS) cols = MD_MAX_TABLE_COLS;

  /* 1. 实测每列自然宽度（按该列最宽单元格，走字模缓存免临时 label 建删） */
  for (c = 0; c < cols; c++) {
    int32_t w = 0;
    for (r = 0; r < rows; r++) {
      const char* cs = sb_str(&st->cell[r * st->cols + c]);
      int32_t cw = md_measure_n(st, style, RUN_PLAIN, cs, (uint32_t)strlen(cs), NULL);
      if (cw > w) w = cw;
    }
    nat_w[c] = tk_max(tk_max(20, (int32_t)(24 * s_chat_scale)), w + 6);
    nat_sum += nat_w[c];
  }

  /* 2. 分配每列实际宽度：留出左右封口边框（2 * rule_w）和列间分隔线（(cols-1) * rule_w） */
  text_avail = avail - cols * (2 * pad_x) - (cols + 1) * rule_w;
  if (text_avail < cols * 20) text_avail = cols * 20;

  if (nat_sum <= text_avail) {
    for (c = 0; c < cols; c++) col_w[c] = nat_w[c];
    col_w[cols - 1] += (text_avail - nat_sum);
  } else {
    int32_t rem_w = text_avail;
    int32_t wide_sum = 0;
    int32_t fair = text_avail / cols;
    bool_t fixed[MD_MAX_TABLE_COLS];
    for (c = 0; c < cols; c++) {
      if (nat_w[c] <= fair) {
        col_w[c] = nat_w[c];
        rem_w -= col_w[c];
        fixed[c] = TRUE;
      } else {
        fixed[c] = FALSE;
        wide_sum += nat_w[c];
      }
    }
    if (wide_sum > 0) {
      int32_t used = 0;
      int32_t last_wide = -1;
      for (c = 0; c < cols; c++) {
        if (!fixed[c]) {
          int32_t w = (int32_t)(((int64_t)rem_w * nat_w[c]) / wide_sum);
          if (w < 24) w = 24;
          col_w[c] = w;
          used += w;
          last_wide = c;
        }
      }
      if (last_wide >= 0 && rem_w > used) col_w[last_wide] += (rem_w - used);
    }
  }

  /* 3. 算每列起始 x 与总宽（含左右外边框） */
  {
    int32_t x = INNER_PAD + rule_w;
    for (c = 0; c < cols; c++) {
      col_x[c] = x;
      x += pad_x + col_w[c] + pad_x + rule_w;
    }
    tbl_w = x - INNER_PAD;
  }

  well = view_create(st->row, 0, 0, 10, 10);
  if (well == NULL) return; /* 表格容器建不出来：整段不显示，别把 NULL 往下递 */
  widget_use_style(well, "code_well");
  widget_set_name(well, "code_well"); /* 测试脚本按名字在控件树里找它 */

  /* 顶部横线 */
  md_add_rule(well, "tbl_rule", INNER_PAD, y, tbl_w, rule_w);
  y += rule_w;

  for (r = 0; r < rows; r++) {
    int32_t row_top = y;
    int32_t row_h = 0;
    bool_t is_head = (r < st->head_rows) ? TRUE : FALSE;
    const char* cell_style = is_head ? "t_table_head" : style;
    widget_t* head_bg = NULL;
    widget_t* row_ws[MD_MAX_TABLE_COLS];
    int32_t row_wh[MD_MAX_TABLE_COLS];
    bool_t row_is_cv[MD_MAX_TABLE_COLS];
    if (is_head) {
      head_bg = view_create(well, INNER_PAD + rule_w, row_top, tbl_w - 2 * rule_w, 10);
      if (head_bg != NULL) widget_use_style(head_bg, "tbl_head_bg");
    }
    for (c = 0; c < cols; c++) {
      int32_t ci = r * st->cols + c;
      const char* cell = sb_str(&st->cell[ci]);
      hl_doc_t* cdoc = md_build_cell_hl(st, ci, cell, is_head);
      int32_t h = 0;
      row_ws[c] = NULL;
      row_wh[c] = 0;
      row_is_cv[c] = FALSE;
      if (cdoc != NULL) {
        row_ws[c] = code_create_view(well, cell_style, cdoc, col_x[c] + pad_x, row_top + pad_y,
                                     col_w[c], &h);
        row_is_cv[c] = TRUE;
      } else {
        widget_t* lb = add_label(well, cell_style, cell);
        row_ws[c] = lb;
        if (lb != NULL) h = label_layout(lb, col_x[c] + pad_x, row_top + pad_y, col_w[c]);
      }
      row_wh[c] = h;
      if (h > row_h) row_h = h;
    }
    if (row_h <= 0) row_h = tk_max(16, (int32_t)(18 * s_chat_scale));
    if (head_bg != NULL) {
      widget_move_resize(head_bg, INNER_PAD + rule_w, row_top, tbl_w - 2 * rule_w,
                         row_h + 2 * pad_y);
    }
    /* 把每个单元格垂直居中：label 拉满 row_h（text_align_v="middle"），自绘 cv 按差值下移居中 */
    for (c = 0; c < cols; c++) {
      if (row_ws[c] != NULL) {
        if (row_is_cv[c]) {
          int32_t dy = (row_h - row_wh[c]) / 2;
          if (dy < 0) dy = 0;
          widget_move_resize(row_ws[c], col_x[c] + pad_x, row_top + pad_y + dy, col_w[c],
                             row_wh[c]);
        } else {
          widget_move_resize(row_ws[c], col_x[c] + pad_x, row_top + pad_y, col_w[c], row_h);
        }
      }
    }
    y = row_top + row_h + 2 * pad_y;
    md_add_rule(well, (r + 1 == st->head_rows) ? "tbl_rule_head" : "tbl_rule", INNER_PAD, y, tbl_w,
                rule_w);
    y += rule_w;
  }

  /* 竖线：左封口 + 列间分隔线 + 右封口，全部从顶线贯通到底线 */
  md_add_rule(well, "tbl_rule", INNER_PAD, top_y, rule_w, y - top_y);
  for (c = 1; c < cols; c++) {
    md_add_rule(well, "tbl_rule", col_x[c] - rule_w, top_y, rule_w, y - top_y);
  }
  md_add_rule(well, "tbl_rule", INNER_PAD + tbl_w - rule_w, top_y, rule_w, y - top_y);

  widget_move_resize(well, st->pad, st->y, st->content_w - 2 * st->pad, y + INNER_PAD);
  st->y += y + INNER_PAD + 6;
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
  md_state_t* st = (md_state_t*)ud;
  int32_t style = RUN_PLAIN;
  (void)detail;
  switch (type) {
    case MD_SPAN_STRONG:
      style = RUN_BOLD;
      break;
    case MD_SPAN_EM:
      style = RUN_EM;
      break;
    case MD_SPAN_CODE:
      style = RUN_CODE;
      break;
    case MD_SPAN_A:
      style = RUN_LINK;
      break;
    case MD_SPAN_DEL:
      style = RUN_STRIKE;
      break;
    default:
      break;
  }
  if (st->span_n < MD_MAX_SPAN) st->span[st->span_n++] = style;
  return 0;
}

static int md_leave_span(MD_SPANTYPE type, void* detail, void* ud) {
  md_state_t* st = (md_state_t*)ud;
  (void)type;
  (void)detail;
  if (st->span_n > 0) st->span_n--;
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
      md_run_add(st, "\n", 1);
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
    uint32_t off = (uint32_t)st->cell[st->ncell].len;
    sb_append_n(&st->cell[st->ncell], text, (size_t)size);
    if (st->span_n > 0 && st->n_cell_sp < MD_MAX_CELL_SPANS && off < 65000u && size < 65000u) {
      int32_t sp_style = st->span[st->span_n - 1];
      uint8_t hk = HL_PLAIN;
      if (sp_style == RUN_CODE) hk = HL_ACCENT;
      else if (sp_style == RUN_BOLD) hk = HL_BRIGHT;
      else if (sp_style == RUN_LINK) hk = HL_FUNC;
      else if (sp_style == RUN_EM) hk = HL_TYPE;
      else if (sp_style == RUN_STRIKE) hk = HL_COMMENT;
      if (hk != HL_PLAIN) {
        st->cell_sp[st->n_cell_sp].cell = (uint16_t)st->ncell;
        st->cell_sp[st->n_cell_sp].off = (uint16_t)off;
        st->cell_sp[st->n_cell_sp].len = (uint16_t)size;
        st->cell_sp[st->n_cell_sp].kind = hk;
        st->n_cell_sp++;
      }
    }
  } else {
    sb_append_n(&st->text, text, (size_t)size);
    md_run_add(st, text, (uint32_t)size);
  }
  return 0;
}

static int32_t chat_render_markdown(widget_t* row, const char* text, int32_t y, int32_t content_w,
                                    int32_t inner_w, widget_t** out_body, bool_t dim_base,
                                    int32_t pad) {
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
  st.pad = pad;
  st.dim_base = dim_base;
  sb_init(&st.text);
  for (i = 0; i < MD_MAX_RUNS; i++) sb_init(&st.run[i].s);
  md_parse(text, (MD_SIZE)strlen(text), &s_parser, &st);
  md_flush(&st);
  sb_free(&st.text);
  for (i = 0; i < MD_MAX_RUNS; i++) sb_free(&st.run[i].s);
  for (i = 0; i < (uint32_t)st.ncell && i < MD_MAX_TABLE_CELLS; i++) sb_free(&st.cell[i]);
  /* 量宽用的隐藏 label 用完就得拆：以前留在 row 上，每条 assistant 消息最多泄 6 个隐藏子控件 */
  for (i = 0; i < (uint32_t)RUN_N; i++) {
    if (st.meas[i] != NULL) widget_destroy(st.meas[i]);
  }
  return st.y;
}
#endif /* WITH_MD4C */

static const char* anim_dots(int32_t frame) {
  static const char* kFrames[4] = {"● · ·", "· ● ·", "· · ●", "· ● ·"};
  return kFrames[frame & 3];
}

static int32_t s_anim_frame = 0;

static void format_thinking_header(const item_t* it, int32_t frame, sb_t* out) {
  if (it->status == ST_RUNNING && !it->settled) {
    int64_t el = (it->start_ms > 0) ? (now_ms() - it->start_ms) : 0;
    if (el < 0) el = 0;
    sb_appendf(out, "%s %s %llds", anim_dots(frame), TR("Thinking…"), (long long)(el / 1000));
  } else {
    char dur[64];
    format_duration(it->end_ms > it->start_ms ? (it->end_ms - it->start_ms) : 0, dur,
                    sizeof(dur));
    if (it->end_ms > it->start_ms) {
      sb_appendf(out, TR("Thought for %s"), dur);
    } else {
      sb_append(out, TR("Thinking process"));
    }
  }
  if (it->text.len > 0) sb_appendf(out, "  [%s]", it->expanded ? "-" : "+");
}

static bool_t is_blank_sb(const sb_t* s) {
  size_t i;
  if (s == NULL || s->len == 0 || s->p == NULL) return TRUE;
  for (i = 0; i < s->len; i++) {
    char c = s->p[i];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return FALSE;
  }
  return TRUE;
}

/* 把 it->images 里的图片文件排成缩略图（一行放不下就换行），
   每张是 list_item（可点：打开查看器）+ 自绘 bitmap。返回新的 y（没图时原样返回）。 */
static int32_t row_render_images(item_t* it, widget_t* row, int32_t y, int32_t inner_w) {
  size_t i = 0;
  int32_t cx = PAD;
  int32_t cy = y;
  int32_t line_h = 0;
  int32_t placed = 0;
  int32_t max_side = (int32_t)(220 * s_chat_scale);
  int32_t gap = (int32_t)(10 * s_chat_scale);
  int32_t min_side = (int32_t)(36 * s_chat_scale);
  if (it == NULL || it->images.len == 0 || it->images.p == NULL) return y;
  while (i < it->images.len) {
    size_t start = i;
    char* path;
    bitmap_t* bmp;
    int32_t bw = 0, bh = 0;
    int32_t tw, th;
    widget_t* w;
    while (i < it->images.len && it->images.p[i] != '\n') i++;
    path = xstrndup(it->images.p + start, i - start);
    if (i < it->images.len) i++;
    if (path[0] == '\0') {
      TKMEM_FREE(path);
      continue;
    }
    bmp = img_file_bitmap(path, &bw, &bh);
    if (bmp == NULL || bw <= 0 || bh <= 0) {
      TKMEM_FREE(path);
      continue;
    }
    {
      float_t k = tk_min((float_t)max_side / (float_t)bw, (float_t)max_side / (float_t)bh);
      if (k > 1.0f) k = 1.0f;
      tw = (int32_t)((float_t)bw * k);
      th = (int32_t)((float_t)bh * k);
      if (tw < min_side) tw = min_side;
      if (th < min_side) th = min_side;
    }
    if (tw + 4 > inner_w) {
      float_t k = (float_t)(inner_w - 4) / (float_t)tw;
      tw = inner_w - 4;
      th = (int32_t)((float_t)th * k);
      if (th < min_side) th = min_side;
    }
    if (cx > PAD && cx + tw + 4 > PAD + inner_w) {
      cx = PAD;
      cy += line_h + gap;
      line_h = 0;
    }
    /* 用 view 而不是 list_item：list_item 自己实现了 on_paint_self，EVT_PAINT 不会派发；
       view 没有 on_paint_self，才能挂自绘；点击用 EVT_POINTER_DOWN（所有 widget 都会派发） */
    w = view_create(row, cx, cy, tw + 4, th + 4);
    if (w != NULL) {
      widget_set_name(w, "imgthumb");
      widget_use_style(w, "img_thumb");
      widget_set_prop_str(w, "imgpath", path);
      widget_on(w, EVT_PAINT, on_thumb_paint, NULL);
      widget_on(w, EVT_POINTER_DOWN, on_thumb_down, NULL);
      widget_on(w, EVT_POINTER_UP, on_thumb_click, NULL);
      cx += tw + 4 + gap;
      if (th + 4 > line_h) line_h = th + 4;
      placed++;
    }
    TKMEM_FREE(path);
  }
  if (placed == 0) return y;
  return cy + line_h + (int32_t)(4 * chat_scale());
}

/* 提问卡片上的一个选项：一项一行、占满内容宽（上下排列）。
 * 选项文字可以是多行的（扩展给的选项带 \n 或者很长要换行），所以用 list_item（整行可点）
 * 里套一个会自动折行的 label，按量出来的高度把这一项撑开，不再用固定高度的按钮（会被截断）。 */
static void q_option_add(widget_t* row, item_t* it, const char* text, int32_t index,
                        int32_t* py, int32_t max_w, int32_t min_h) {
  widget_t* li;
  widget_t* lb;
  char ib[16];
  int32_t pad_x = (int32_t)(14 * s_chat_scale);
  int32_t pad_y = (int32_t)(8 * s_chat_scale);
  int32_t h = min_h;
  if (text == NULL || text[0] == '\0') text = " ";
  li = list_item_create(row, PAD, *py, max_w, min_h);
  if (li == NULL) return;
  widget_set_name(li, "qopt");
  widget_use_style(li, "q_option");
  style_scale_visit(li);
  tk_snprintf(ib, sizeof(ib), "%d", index);
  widget_set_prop_str(li, "qidx", ib);
  widget_set_prop_str(li, "qtext", text);
  widget_on(li, EVT_CLICK, on_question_opt_click, it);
  lb = add_label(li, "q_opt_text", text);
  if (lb != NULL) {
    int32_t th = label_layout(lb, pad_x, pad_y, max_w - 2 * pad_x);
    h = tk_max(min_h, th + 2 * pad_y);
    widget_move_resize(lb, pad_x, pad_y, max_w - 2 * pad_x, th);
  }
  widget_move_resize(li, PAD, *py, max_w, h);
  *py += h + (int32_t)(8 * s_chat_scale);
}

static ret_t on_fork_btn_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  canvas_t* c = (pe != NULL) ? pe->c : NULL;
  vgcanvas_t* vg = (c != NULL) ? canvas_get_vgcanvas(c) : NULL;
  (void)ctx;
  if (w == NULL || vg == NULL) return RET_OK;
  {
    bool_t hot = (w->state != NULL && (tk_str_eq(w->state, WIDGET_STATE_OVER) ||
                                       tk_str_eq(w->state, WIDGET_STATE_PRESSED)));
    float_t cx = (float_t)w->w * 0.5f;
    float_t cy = (float_t)w->h * 0.5f;
    float_t r = tk_min((float_t)w->w, (float_t)w->h) * 0.23f;
    float_t lw = tk_max(1.2f, 1.35f * s_chat_scale);
    color_t col = hot ? color_init(0xE6, 0xED, 0xF3, 0xFF) : color_init(0x8B, 0x94, 0x9E, 0xFF);
    vgcanvas_save(vg);
    vgcanvas_translate(vg, (float_t)c->ox, (float_t)c->oy);
    vgcanvas_set_antialias(vg, TRUE);
    vgcanvas_set_stroke_color(vg, col);
    vgcanvas_set_line_width(vg, lw);
    vgcanvas_set_line_cap(vg, "round");
    vgcanvas_set_line_join(vg, "round");
    vgcanvas_begin_path(vg);
    vgcanvas_move_to(vg, cx - r, cy + r * 0.65f);
    vgcanvas_line_to(vg, cx + r, cy - r * 0.65f);
    vgcanvas_move_to(vg, cx - r, cy - r * 0.65f);
    vgcanvas_line_to(vg, cx + r, cy + r * 0.65f);
    vgcanvas_move_to(vg, cx + r * 0.42f, cy - r * 0.65f);
    vgcanvas_line_to(vg, cx + r, cy - r * 0.65f);
    vgcanvas_line_to(vg, cx + r, cy - r * 0.08f);
    vgcanvas_move_to(vg, cx + r * 0.42f, cy + r * 0.65f);
    vgcanvas_line_to(vg, cx + r, cy + r * 0.65f);
    vgcanvas_line_to(vg, cx + r, cy + r * 0.08f);
    vgcanvas_stroke(vg);
    vgcanvas_restore(vg);
  }
  return RET_OK;
}

static int32_t row_render(item_t* it, widget_t* row, int32_t content_w) {
  int32_t inner_w = content_w - 2 * PAD;
  int32_t y = PAD;
  int32_t row_w = content_w;

  it->lb_body = NULL;
  it->lb_meta = NULL;
  it->lb_detail = NULL;
  it->lb_caller = NULL;
  widget_destroy_children(row);

  if (it->type == IT_USER) {
    widget_t* lb;
    int32_t h;
    if (it->caller.len > 0 && !is_blank_sb(&(it->caller))) {
      char cb[200];
      widget_t* lbc;
      tk_snprintf(cb, sizeof(cb), "\xe2\x86\xb3 %s", sb_str(&(it->caller)));
      lbc = add_label(row, "t_meta", cb);
      it->lb_caller = lbc;
      if (lbc != NULL) y += label_layout(lbc, PAD, y, inner_w);
    }
    lb = add_label(row, "t_user", sb_str(&it->text));
    if (lb == NULL) {
      it->row_h = y;
      return content_w;
    }
    h = label_layout(lb, PAD, y, inner_w);
    it->lb_body = lb;
    row_w = tk_min(content_w, lb->w + 2 * PAD);
    y += h + PAD;
    /* 消息里带的图片文件：缩略图（点开看大图） */
    if (it->images.len > 0) {
      y = row_render_images(it, row, y, inner_w);
      row_w = content_w;
    }
  } else if (it->type == IT_ASSISTANT) {
    if (is_blank_sb(&it->text) && it->images.len == 0) {
      it->row_h = 0;
      return 0;
    }
    if (!is_blank_sb(&it->text)) {
#ifdef WITH_MD4C
      if (it->settled) {
        widget_t* body = NULL;
        y = chat_render_markdown(row, sb_str(&it->text), y, content_w, inner_w, &body, FALSE, PAD);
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
    }
    if (it->images.len > 0) y = row_render_images(it, row, y, inner_w);
    /* 每条已完成的 LLM 回复末尾挂 Fork；但中间阶段回复（后面还跟着思考/工具过程、
       还没回答完）不挂，只挂一轮最后那条最终回复。 */
    if (it->settled && !it->streaming && it->status != ST_ERROR && !is_blank_sb(&(it->text)) &&
        row_is_turn_final_assistant(it)) {
      /* 低调深色描边小方块 + 矢量分叉/交叉箭头图标 */
      int32_t bw = tk_max(26, (int32_t)(26 * s_chat_scale));
      int32_t bh = tk_max(22, (int32_t)(22 * s_chat_scale));
      widget_t* btn = button_create(row, PAD, y + (int32_t)(4 * s_chat_scale), bw, bh);
      if (btn != NULL) {
        widget_set_name(btn, "btn_fork");
        widget_use_style(btn, "fork_btn");
        style_scale_visit(btn);
        widget_set_text_utf8(btn, "");
        widget_set_prop_str(btn, "tips", TR("Fork"));
        widget_on(btn, EVT_AFTER_PAINT, on_fork_btn_paint, NULL);
        widget_on(btn, EVT_CLICK, on_fork_btn_click, it);
        y += bh + (int32_t)(4 * s_chat_scale);
      }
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
    format_thinking_header(it, s_anim_frame, &line);
    lb = add_label(row, "t_dim", sb_str(&line));
    it->lb_meta = lb;
    y += label_layout(lb, PAD, y, inner_w);
    sb_free(&line);
    if (it->expanded && it->text.len > 0) {
      widget_t* well = view_create(row, 0, 0, 10, 10);
      int32_t well_w = content_w - 2 * PAD;
      if (well == NULL) {
        it->row_h = y;
        return content_w;
      }
      widget_use_style(well, "code_well");
      widget_set_name(well, "code_well"); /* 测试脚本按名字在控件树里找它 */
#ifdef WITH_MD4C
      if (it->status != ST_RUNNING) {
        int32_t y_end = chat_render_markdown(well, sb_str(&it->text), INNER_PAD, well_w,
                                             well_w - 2 * INNER_PAD, NULL, TRUE, INNER_PAD);
        int32_t well_h = tk_max(INNER_PAD * 2 + 16, y_end + tk_max(2, INNER_PAD - 6));
        widget_move_resize(well, PAD, y + 6, well_w, well_h);
        y += well_h + 6;
      } else
#endif
      {
        widget_t* lb2 = add_label(well, "t_dim", sb_str(&it->text));
        int32_t h = label_layout(lb2, INNER_PAD, INNER_PAD, well_w - 2 * INNER_PAD);
        widget_move_resize(well, PAD, y + 6, well_w, h + 2 * INNER_PAD);
        y += h + 2 * INNER_PAD + 6;
      }
    }
  } else if (it->type == IT_TOOL) {
    char dur[64] = {0};
    const char* tog = row_expandable(it) ? (it->expanded ? "[-]" : "[+]") : NULL;
    uint8_t st_kind = (it->status == ST_ERROR) ? HL_DEL
                                               : (it->status == ST_RUNNING ? HL_NUM : HL_STR);
    hl_doc_t* tdoc = NULL;
    widget_t* cv = NULL;
    int32_t th = 0;

    if (it->status == ST_RUNNING && it->start_ms > 0) {
      int64_t el = now_ms() - it->start_ms;
      if (el < 0) el = 0;
      tk_snprintf(dur, sizeof(dur), "%llds", (long long)(el / 1000));
    } else if (it->status == ST_DONE && it->end_ms > it->start_ms) {
      format_duration(it->end_ms - it->start_ms, dur, sizeof(dur));
    }
    tdoc = hl_parse_tool_line(status_mark(it), st_kind,
                              it->tool == NULL ? TR("Tool") : it->tool,
                              it->meta.len > 0 ? sb_str(&(it->meta)) : NULL,
                              dur[0] != '\0' ? dur : NULL, tog);
    if (tdoc != NULL) {
      cv = code_create_view(row, "t_tool", tdoc, PAD, y, inner_w, &th);
      it->lb_meta = cv;
      y += th;
    } else {
      widget_t* lb = add_label(row, "t_tool", it->tool == NULL ? TR("Tool") : it->tool);
      it->lb_meta = lb;
      y += label_layout(lb, PAD, y, inner_w);
    }

    if (it->expanded) {
      widget_t* well = view_create(row, 0, 0, 10, 10);
      if (well != NULL) {
        int32_t avail_w = content_w - 2 * PAD - 2 * INNER_PAD;
        int32_t wy = INNER_PAD;
        widget_use_style(well, "code_well");
  widget_set_name(well, "code_well"); /* 测试脚本按名字在控件树里找它 */
        if (it->args.len > 0) {
          sb_t cap;
          const char* raw;
          const char* lang = "";
          hl_doc_t* adoc = NULL;
          int32_t ah = 0;
          widget_t* hdr = add_label(well, "t_dim", TR("Input:"));
          wy += label_layout(hdr, INNER_PAD, wy, avail_w) + 4;
          sb_init(&cap);
          append_capped(&cap, sb_str(&(it->args)), 2000);
          raw = sb_str(&cap);
          if (raw[0] == '{' || raw[0] == '[') lang = "json";
          else if (it->tool != NULL && (tk_str_eq(it->tool, "bash") || tk_str_eq(it->tool, "shell")))
            lang = "bash";
          adoc = hl_parse(raw, lang);
          if (adoc != NULL) {
            code_create_view(well, md_code_style(), adoc, INNER_PAD, wy, avail_w, &ah);
            wy += ah + 8;
          }
          sb_free(&cap);
        }
        if (it->result.len > 0) {
          sb_t cap;
          const char* raw;
          const char* lang = "";
          hl_doc_t* rdoc = NULL;
          int32_t rh = 0;
          widget_t* hdr = add_label(well, "t_dim", TR("Result:"));
          wy += label_layout(hdr, INNER_PAD, wy, avail_w) + 4;
          sb_init(&cap);
          append_capped(&cap, sb_str(&(it->result)), MAX_DETAIL_CHARS);
          raw = sb_str(&cap);
          if (strstr(raw, "\n@@ ") != NULL || strncmp(raw, "--- ", 4) == 0 ||
              strncmp(raw, "diff ", 5) == 0) {
            lang = "diff";
          } else if (raw[0] == '{' || raw[0] == '[') {
            lang = "json";
          }
          rdoc = hl_parse(raw, lang);
          if (rdoc != NULL) {
            code_create_view(well, md_code_style(), rdoc, INNER_PAD, wy, avail_w, &rh);
            wy += rh;
          }
          sb_free(&cap);
        }
        if (it->args.len == 0 && it->result.len == 0) {
          widget_t* lb2 = add_label(well, "t_dim", TR("(no record)"));
          wy += label_layout(lb2, INNER_PAD, wy, avail_w);
        }
        widget_move_resize(well, PAD, y + 6, content_w - 2 * PAD, wy + INNER_PAD);
        y += wy + INNER_PAD + 6;
      }
    }
    /* 展开的工具结果里带的图片（如 read 读到图片）：缩略图 */
    if (it->expanded && it->images.len > 0) y = row_render_images(it, row, y, inner_w);
  } else if (it->type == IT_QUESTION) {
    /* 扩展提问卡片：标题 + 说明 + 选项 chip（或“已答：xxx”）；不再弹模态窗。 */
    const char* method = it->tool == NULL ? "select" : it->tool;
    bool_t running = (it->status == ST_RUNNING);
    widget_t* lb = add_label(row, "t_qtitle", sb_str(&(it->text)));
    it->lb_body = lb;
    y += label_layout(lb, PAD, y, inner_w) + (int32_t)(6 * chat_scale());
    if (it->meta.len > 0 && !is_blank_sb(&(it->meta))) {
      widget_t* mb = add_label(row, "t_qbody", sb_str(&(it->meta)));
      y += label_layout(mb, PAD, y, inner_w) + (int32_t)(6 * chat_scale());
    }
    if (!running) {
      sb_t line;
      widget_t* ab;
      sb_init(&line);
      if (it->status == ST_ABORTED) {
        sb_append(&line, TR("Question cancelled"));
      } else {
        const char* ans = sb_str(&(it->result));
        sb_appendf(&line, TR("Answered: %s"), (ans != NULL && ans[0] != '\0') ? ans : "…");
      }
      ab = add_label(row, "t_qbody", sb_str(&line));
      y += label_layout(ab, PAD, y, inner_w);
      sb_free(&line);
    } else {
      int32_t chip_h = tk_max(34, (int32_t)(40 * chat_scale()));
      int32_t cy = y;
      if (tk_str_eq(method, "confirm")) {
        q_option_add(row, it, TR("Confirm"), 0, &cy, inner_w, chip_h);
        q_option_add(row, it, TR("Cancel"), 1, &cy, inner_w, chip_h);
      } else if (tk_str_eq(method, "select")) {
        cJSON* arr = it->args.len > 0 ? cJSON_Parse(sb_str(&(it->args))) : NULL;
        int32_t idx = 0;
        cJSON* opt = NULL;
        if (cJSON_IsArray(arr)) {
          cJSON_ArrayForEach(opt, arr) {
            if (!cJSON_IsString(opt)) continue;
            q_option_add(row, it, opt->valuestring, idx, &cy, inner_w, chip_h);
            idx++;
          }
        }
        if (arr != NULL) cJSON_Delete(arr);
        q_option_add(row, it, TR("Cancel"), -1, &cy, inner_w, chip_h);
      }
      y = cy;
      {
        const char* hint = tk_str_eq(method, "confirm")
                               ? TR("Please answer yes or no (or click a button).")
                               : (tk_str_eq(method, "select")
                                      ? TR("Pick an option above, or type your own answer below.")
                                      : TR("Type your answer below and press Enter."));
        widget_t* hb = add_label(row, "t_qbody", hint);
        y += label_layout(hb, PAD, y, inner_w);
      }
    }
  } else { /* IT_SYSTEM */
    widget_t* lb = add_label(row, "t_meta", sb_str(&it->text));
    it->lb_body = lb;
    y += label_layout(lb, PAD, y, inner_w);
    if (it->images.len > 0) y = row_render_images(it, row, y, inner_w);
  }

  it->row_h = y;
  return row_w;
}

/* 重新发号：没重排的行也要走一遍，删过行之后行号才对得上（很便宜） */
void chat_init(chat_view_t* cv, widget_t* scroll, transcript_t* tr) {
  s_tr = tr;
  cv->scroll = scroll;
  cv->tr = tr;
  cv->width = scroll == NULL ? 600 : scroll->w;
  cv->total_h = 0;
  cv->follow = TRUE;
  /* 拖选复制：事件挂在窗口上（BEFORE_CHILDREN），只有鼠标落在聊天区里才干活 */
  chat_wire_selection(scroll);
}

/* 属于「可折叠过程段」的条目：思考、工具调用，以及夹在中间的空文本 IT_ASSISTANT 占位项。
 * 凡是带实际文字的 IT_ASSISTANT（哪怕是中间阶段说明）都留在外面直接显示，避免吞掉有用信息。 */
static bool_t is_process_or_blank(const item_t* it) {
  if (it == NULL) return FALSE;
  if (it->type == IT_THINKING || it->type == IT_TOOL) return TRUE;
  if (it->type == IT_ASSISTANT && is_blank_sb(&it->text)) return TRUE;
  return FALSE;
}

static widget_t* ensure_group_row(item_t* first, widget_t* sv) {
  widget_t* row;
  if (first->group_row != NULL) return first->group_row;
  row = list_item_create(sv, 0, 0, 100, 32);
  if (row == NULL) return NULL;
  widget_use_style(row, "row_tool");
  widget_set_name(row, "row_group");
  widget_on(row, EVT_CLICK, on_group_click, first);
  first->group_row = row;
  first->group_sig = 0;
  return row;
}

static void format_group_header(int32_t frame, int32_t n_think, int32_t n_tool, int64_t total_ms,
                                bool_t open, bool_t live, sb_t* line) {
  if (live) {
    sb_appendf(line, "%s %s", anim_dots(frame), TR("Working"));
  } else {
    sb_append(line, TR("Process"));
  }
  sb_append(line, " · ");
  if (n_think > 0 && n_tool > 0) {
    sb_appendf(line, TR("%d thinking · %d tool calls"), (int)n_think, (int)n_tool);
  } else if (n_think > 0) {
    sb_appendf(line, TR("%d thinking"), (int)n_think);
  } else {
    sb_appendf(line, TR("%d tool calls"), (int)n_tool);
  }
  if (total_ms > 0) {
    char dur[64];
    format_duration(total_ms, dur, sizeof(dur));
    sb_appendf(line, " (%s)", dur);
  }
  sb_appendf(line, "  [%s]", open ? "-" : "+");
}

static void render_group_row(item_t* first, widget_t* row, int32_t col_w, int32_t n_think,
                             int32_t n_tool, int64_t total_ms, bool_t open, bool_t live) {
  sb_t line;
  widget_t* lb;
  int32_t inner_w = col_w - 2 * PAD;
  int32_t h;
  widget_destroy_children(row);
  sb_init(&line);
  format_group_header(s_anim_frame, n_think, n_tool, total_ms, open, live, &line);
  lb = add_label(row, "t_dim", sb_str(&line));
  sb_free(&line);
  if (lb != NULL) {
    widget_set_sensitive(lb, FALSE);
    h = label_layout(lb, PAD, PAD, inner_w);
    first->group_row_h = h + 2 * PAD;
  } else {
    first->group_row_h = 32;
  }
}

/* 本轮（最后一条用户消息之后）已经出现过任何实际内容？
   两步之间短暂没有 running 项时用它压住底部“Waiting for model response…”行，
   否则这行会随着思考/工具切换反复冒出又消失，高度和滚动条也是一跳一跳。 */
static bool_t chat_turn_has_content(const transcript_t* tr) {
  int32_t i;
  if (tr == NULL) return FALSE;
  for (i = tr->n - 1; i >= 0; i--) {
    const item_t* it = tr->v[i];
    if (it == NULL) continue;
    if (it->type == IT_USER) break;
    if (it->type == IT_THINKING || it->type == IT_TOOL || it->type == IT_QUESTION) return TRUE;
    if (it->type == IT_ASSISTANT && !is_blank_sb(&it->text)) return TRUE;
    if (it->type == IT_SYSTEM) return TRUE;
  }
  return FALSE;
}

static bool_t chat_has_visible_running(const transcript_t* tr) {
  int32_t i;
  if (tr == NULL) return FALSE;
  for (i = tr->n - 1; i >= 0; i--) {
    const item_t* it = tr->v[i];
    if (it == NULL) continue;
    if (it->type == IT_USER) break;
    if (it->type == IT_TOOL && it->status == ST_RUNNING) return TRUE;
    if (it->type == IT_THINKING && !it->settled && it->status == ST_RUNNING) return TRUE;
    /* 有张开着、还等着人回答的提问卡片：这轮在等人，不是在模型那儿等，
       别在下面再转一行“Waiting for model response”误导人 */
    if (it->type == IT_QUESTION && it->status == ST_RUNNING) return TRUE;
    if (it->type == IT_ASSISTANT && it->streaming && !is_blank_sb(&it->text)) return TRUE;
  }
  return FALSE;
}

void chat_rebuild(chat_view_t* cv) {
  int32_t i;
  if (cv == NULL || cv->scroll == NULL || cv->tr == NULL) return;
  chat_clear_selection(); /* 行全要拆：选区里存的是控件指针 */
  for (i = 0; i < cv->tr->n; i++) {
    cv->tr->v[i]->row = NULL;
    cv->tr->v[i]->dirty = TRUE;
    cv->tr->v[i]->group_row = NULL;
    cv->tr->v[i]->group_sig = 0;
  }
  cv->wait_row = NULL;
  cv->wait_lb = NULL;
  chat_destroy_rows(cv->scroll);
  chat_layout(cv);
  /* 重新载入（切会话）且处于追底状态时滚到最新一条；加载更早历史（follow=FALSE）时绝不能跳回底部 */
  if (cv->follow) chat_scroll_to_bottom(cv);
}

void chat_set_width(chat_view_t* cv, int32_t width) {
  int32_t i;
  if (cv == NULL || width <= 0) return;
  if (cv->width == width) return;
  cv->width = width;
  for (i = 0; i < cv->tr->n; i++) {
    cv->tr->v[i]->dirty = TRUE;
    cv->tr->v[i]->group_sig = 0;
  }
}

void chat_layout(chat_view_t* cv) {
  int32_t i;
  int32_t y = GAP;
  int32_t w = 0; /* 以前在这里就读 cv->width，可 cv 可能是 NULL（判空在下面） */
  int32_t col_w;
  int32_t col_x;
  bool_t changed = FALSE;

  if (cv == NULL || cv->scroll == NULL || cv->tr == NULL) return;
  /* 宽度可能刚变过（例如窗口最大化/还原）：先同步，保证所有行都按新宽度重排。
   * 以前是 `if (w <= 0) w = cv->scroll->w; w = cv->width;` ——回退宽刚赋完就被盖掉，
   * cv->width 无效时仍旧拿无效值去排版。 */
  if (cv->scroll->w > 0 && (cv->width <= 0 || cv->width != cv->scroll->w)) {
    chat_set_width(cv, cv->scroll->w);
  }
  if (cv->width <= 0) return; /* 拿不到有效宽度：这轮不排，别用 0/负数算坐标 */
  w = cv->width;

  /* 行太长不好读：内容列居中，最宽 MAX_COL_W。 */
  col_w = tk_min(w - 2 * GAP, MAX_COL_W);
  col_x = GAP + (w - 2 * GAP - col_w) / 2;

  for (i = 0; i < cv->tr->n; ) {
    /* 把两段可见对话文字之间连续的「思考 / 工具 / 空助手占位」合并成 1 条可折叠摘要栏；
     * 所有非空 IT_ASSISTANT（包括阶段汇报与最终回答）一律留在外面直接显示。 */
    if (is_process_or_blank(cv->tr->v[i])) {
      int32_t start = i;
      int32_t end = i;
      int32_t n_think = 0, n_tool = 0;
      int64_t total_ms = 0;
      bool_t proc_live = FALSE;
      int32_t j;
      while (end + 1 < cv->tr->n && is_process_or_blank(cv->tr->v[end + 1])) end++;

      for (j = start; j <= end; j++) {
        item_t* mj = cv->tr->v[j];
        if (mj->type == IT_THINKING) {
          if (mj->streaming || (!mj->settled && mj->status == ST_RUNNING) ||
              mj->end_ms > mj->start_ms || mj->text.len > 0) {
            n_think++;
          }
        } else if (mj->type == IT_TOOL) {
          n_tool++;
        }
        if (mj->end_ms > mj->start_ms) total_ms += (mj->end_ms - mj->start_ms);
        if (mj->streaming || (!mj->settled && mj->status == ST_RUNNING)) proc_live = TRUE;
      }

      /* 连续 >= 2 步思考/工具时折叠为 1 条摘要栏；单条工具（如一键安装日志）或单条思考直接展示 */
      if (n_think + n_tool >= 2) {
        item_t* first = cv->tr->v[start];
        bool_t turn_live = cv->waiting; /* 本轮还在跑（a.streaming） */
        bool_t open;
        bool_t live_hdr;
        int32_t sig;
        widget_t* grow;

        /* 只有处于本轮末尾（后面尚未出现可见回复）且本轮仍在跑时，才保持自动展开；
           一旦后面已经出现可见回复文字（!is_tail_group）或整轮结束，自动折叠回 [+]。 */
        bool_t is_tail_group = (end == cv->tr->n - 1) ? TRUE : FALSE;
        if (first->group_toggled) {
          open = first->group_open;
        } else {
          if (proc_live) first->group_auto_open = TRUE;
          if (!proc_live && (!turn_live || !is_tail_group)) first->group_auto_open = FALSE;
          open = proc_live || (first->group_auto_open && turn_live && is_tail_group);
        }
        live_hdr = proc_live || (open && turn_live && is_tail_group);

        for (j = start + 1; j <= end; j++) cv->tr->v[j]->group_row = NULL;
        first->group_open = open;
        grow = ensure_group_row(first, cv->scroll);
        if (grow != NULL) {
          /* 不要把耗时算进 sig：耗时每 100ms 都变，会不停销毁重建摘要栏（还会整页重画）。
             运行中的耗时/小点由 chat_tick_live 原地刷，收尾时 open 一变自然会重建。 */
          sig = ((n_think & 0x3ff) << 20) ^ ((n_tool & 0x3ff) << 10) ^
                (live_hdr ? 2 : 0) ^ (open ? 1 : 0);
          if (sig == 0) sig = 1;
          if (first->group_sig != sig) {
            s_seq_row = start;
            s_seq_n = 0;
            s_seq_key = (int64_t)first->uid * SEQ_ROW_STRIDE;
            render_group_row(first, grow, col_w, n_think, n_tool, total_ms, open, live_hdr);
            first->group_sig = sig;
            changed = TRUE;
            widget_invalidate_force(grow, NULL);
          }
          widget_move_resize(grow, col_x, y, col_w, first->group_row_h);
          y += first->group_row_h + GAP;
        }

        if (!open) {
          for (j = start; j <= end; j++) {
            if (cv->tr->v[j]->row != NULL) {
              cv->tr->v[j]->row = NULL;
              cv->tr->v[j]->dirty = TRUE;
              changed = TRUE;
            }
          }
        } else {
          for (j = start; j <= end; j++) {
            item_t* it = cv->tr->v[j];
            widget_t* row;
            if (it->type == IT_ASSISTANT && is_blank_sb(&it->text)) {
              if (it->row != NULL) {
                it->row = NULL;
                changed = TRUE;
              }
              continue;
            }
            row = ensure_row(it, cv->scroll);
            if (row == NULL) continue;
            s_seq_row = j;
            s_seq_n = 0;
            s_seq_key = (int64_t)it->uid * SEQ_ROW_STRIDE;
            if (it->dirty) {
              row_render(it, row, col_w);
              it->dirty = FALSE;
              changed = TRUE;
              widget_invalidate_force(row, NULL); /* 内容变了但高度没变时 move_resize 不会标脏 */
            }
            if (it->row_h <= 0) {
              widget_move_resize(row, col_x, y, 0, 0);
              continue;
            }
            widget_move_resize(row, col_x, y, col_w, it->row_h);
            y += it->row_h + GAP;
          }
        }

        i = end + 1;
        continue;
      }
      /* 不足 2 步：清除可能残留的 group_row，逐条按普通行渲染 */
      cv->tr->v[i]->group_row = NULL;
    } else {
      cv->tr->v[i]->group_row = NULL;
    }

    {
      item_t* it = cv->tr->v[i];
      widget_t* row = ensure_row(it, cv->scroll);
      i++;
      if (row == NULL) continue;

      /* 选区要用“谁在前谁在后”：每行发一段号（行号×100000 + 行内序号）。
         没重排的行也得重新发号——上头删过行时行号会整体错位。 */
      s_seq_row = i - 1;
      s_seq_n = 0;
      s_seq_key = (int64_t)it->uid * SEQ_ROW_STRIDE;
      {
        int32_t row_w;
        if (it->dirty) {
          row_w = row_render(it, row, col_w);
          it->dirty = FALSE;
          changed = TRUE;
          widget_invalidate_force(row, NULL); /* 同上：内容变了高度可能不变 */
        } else {
          /* 选区键按不变的 it->uid 编址，未脏行的 pi_seq 不会变，无需递归重标整棵控件树 */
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
  }

  /* 发出消息后、模型尚未返回首字/思考/工具前：底部显示动态等待提示行 */
  if (cv->waiting && !chat_has_visible_running(cv->tr) && !chat_turn_has_content(cv->tr)) {
    int64_t el = (cv->wait_start_ms > 0) ? (now_ms() - cv->wait_start_ms) : 0;
    char wbuf[256];
    int32_t wh = 32;
    if (el < 0) el = 0;
    tk_snprintf(wbuf, sizeof(wbuf), "%s %s %llds", anim_dots(cv->anim_frame),
                TR("Waiting for model response…"), (long long)(el / 1000));
    if (cv->wait_row == NULL) {
      cv->wait_row = list_item_create(cv->scroll, 0, 0, col_w, 32);
      if (cv->wait_row != NULL) {
        widget_use_style(cv->wait_row, "row_plain");
        widget_set_name(cv->wait_row, "row_waiting");
        cv->wait_lb = add_label(cv->wait_row, "t_dim", wbuf);
        if (cv->wait_lb != NULL) widget_set_sensitive(cv->wait_lb, FALSE);
      }
    } else if (cv->wait_lb != NULL) {
      widget_set_text_utf8(cv->wait_lb, wbuf);
    }
    if (cv->wait_row != NULL && cv->wait_lb != NULL) {
      wh = label_layout(cv->wait_lb, PAD, PAD, col_w - 2 * PAD) + 2 * PAD;
      widget_move_resize(cv->wait_row, col_x, y, col_w, wh);
      y += wh + GAP;
    }
  } else {
    cv->wait_row = NULL;
    cv->wait_lb = NULL;
  }

  /* 选区锚的那条记录没了（删了、回退了、换会话了）：选区跟着作废，
     不然拿旧键去套新内容，高亮会跑到不该去的地方。 */
  if (s_sel.has) {
    int64_t ua = s_sel.key_a / SEQ_ROW_STRIDE;
    int64_t uf = s_sel.key_f / SEQ_ROW_STRIDE;
    bool_t fa = FALSE, ff = FALSE;
    for (i = 0; i < cv->tr->n; i++) {
      int64_t u = cv->tr->v[i]->uid;
      if (u == ua) fa = TRUE;
      if (u == uf) ff = TRUE;
      if (fa && ff) break;
    }
    if (!fa || !ff) chat_clear_selection();
  }

  /* 移除不属于当前模型的行 */
  {
    widget_t* sv = cv->scroll;
    int32_t k;
    /* 同上：children 没建时是 NULL */
    int32_t nchild = (sv == NULL || sv->children == NULL) ? 0 : (int32_t)sv->children->size;
    for (k = nchild - 1; k >= 0; k--) {
      widget_t* child = WIDGET(sv->children->elms[k]);
      bool_t found = FALSE;
      if (child == cv->wait_row) found = TRUE;
      for (i = 0; !found && i < cv->tr->n; i++) {
        if (cv->tr->v[i]->row == child || cv->tr->v[i]->group_row == child) {
          found = TRUE;
          break;
        }
      }
      if (!found && !is_bar(child)) {
        widget_invalidate_force(child, NULL);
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
  /* 不在这里把整个 scroll_view 标脏：行重排/移位时 widget_move_resize 已标脏旧/新位置，
     上面每个重建过的行也单独标了脏。以前整块重画会让可见区域所有 label 每帧重新初始化
     字形，流式输出时主线程全耗在这上面，输入框和输入法跟着卡。 */
  (void)changed;
}

void chat_tick_live(chat_view_t* cv, bool_t streaming, int64_t turn_start_ms, int32_t frame) {
  int32_t i;
  bool_t need_wait;
  bool_t have_wait;
  bool_t was_live;
  if (cv == NULL || cv->tr == NULL) return;
  was_live = cv->waiting;
  cv->waiting = streaming;
  cv->wait_start_ms = turn_start_ms;
  cv->anim_frame = frame;
  s_anim_frame = frame;
  /* 一轮刚结束：通知重排，把运行中自动展开的过程组收回去 */
  if (was_live && !streaming) chat_notify_dirty();

  need_wait = streaming && !chat_has_visible_running(cv->tr) && !chat_turn_has_content(cv->tr);
  have_wait = (cv->wait_row != NULL);
  if (need_wait != have_wait) {
    chat_notify_dirty();
    return;
  }
  if (need_wait && cv->wait_lb != NULL) {
    int64_t el = (turn_start_ms > 0) ? (now_ms() - turn_start_ms) : 0;
    char wbuf[256];
    if (el < 0) el = 0;
    tk_snprintf(wbuf, sizeof(wbuf), "%s %s %llds", anim_dots(frame),
                TR("Waiting for model response…"), (long long)(el / 1000));
    widget_set_text_utf8(cv->wait_lb, wbuf);
    widget_invalidate(cv->wait_lb, NULL);
  }

  /* 原地刷新正在运行的思考行、工具行和过程摘要栏（不触发整页重排） */
  for (i = cv->tr->n - 1; i >= 0; i--) {
    item_t* it = cv->tr->v[i];
    if (it == NULL) continue;
    if (it->type == IT_USER) break;
    if (it->type == IT_THINKING && !it->settled && it->status == ST_RUNNING &&
        it->row != NULL && it->lb_meta != NULL) {
      sb_t line;
      sb_init(&line);
      format_thinking_header(it, frame, &line);
      widget_set_text_utf8(it->lb_meta, sb_str(&line));
      sb_free(&line);
      widget_invalidate(it->lb_meta, NULL);
    } else if (it->type == IT_TOOL && it->status == ST_RUNNING && it->row != NULL) {
      if ((frame & 3) == 0) {
        it->dirty = TRUE;
        chat_notify_dirty();
      }
    }
    if (it->group_row != NULL && it->group_row->children != NULL &&
        it->group_row->children->size > 0) {
      int32_t j = i;
      int32_t n_think = 0, n_tool = 0;
      int64_t total_ms = 0;
      bool_t proc_live = FALSE;
      while (j < cv->tr->n && is_process_or_blank(cv->tr->v[j])) {
        item_t* mj = cv->tr->v[j];
        if (mj->type == IT_THINKING) {
          if (mj->streaming || (!mj->settled && mj->status == ST_RUNNING) ||
              mj->end_ms > mj->start_ms || mj->text.len > 0) {
            n_think++;
          }
        } else if (mj->type == IT_TOOL) {
          n_tool++;
        }
        if (mj->end_ms > mj->start_ms) {
          total_ms += (mj->end_ms - mj->start_ms);
        } else if ((mj->streaming || (!mj->settled && mj->status == ST_RUNNING)) &&
                   mj->start_ms > 0) {
          int64_t el = now_ms() - mj->start_ms;
          if (el > 0) total_ms += el;
        }
        if (mj->streaming || (!mj->settled && mj->status == ST_RUNNING)) proc_live = TRUE;
        j++;
      }
      if (proc_live) {
        widget_t* glb = WIDGET(it->group_row->children->elms[0]);
        if (glb != NULL) {
          sb_t line;
          sb_init(&line);
          format_group_header(frame, n_think, n_tool, total_ms, it->group_open, TRUE, &line);
          widget_set_text_utf8(glb, sb_str(&line));
          sb_free(&line);
          widget_invalidate(glb, NULL);
        }
      }
    }
  }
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
