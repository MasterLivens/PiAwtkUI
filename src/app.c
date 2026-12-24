/**
 * \file app.c
 * \brief 主窗口：侧栏、会话记录、输入区与 pi RPC 的接线。
 */
#include "app.h"
#include "app_log.h"
#include "chat.h"
#include "i18n.h"
#include "imgview.h"
#include "image_viewer.h"
#include "installer.h"
#include "clip.h"
#include "coloremoji.h"
#include "fonts.h"
#include "model.h"
#include "pi.h"
#include "pi_launch.h"
#include "sessions.h"
#include "session_route.h"
#include "mention.h"
#include "remote.h"
#include "util.h"
#include "tkc/mutex.h"
#include "tkc/process.h"
#include "tkc/thread.h"
#include "style_scale.h"
#include "updater.h"

#include <cJSON.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef AWTK_WITH_BACKEND_PLUGINS
#include "base/awtk_backend.h"
#endif

/* 版本号由 CMake 定过来（CMakeLists 里的 PIGUI_VERSION），万一手工编也要能编过 */
#ifndef PIGUI_VERSION
#define PIGUI_VERSION "0.0.0-dev"
#endif

#define PUMP_INTERVAL 30
#define MAX_MODELS 400
#define MAX_LEVELS 8
#define INPUT_BUF 65536

/* 字号一律是 100%（96 DPI）基准下的逻辑像素：XML / 代码里写 14 就是 100% 下的 14 像素。
 * 放大只走 AWTK 原生那一个口子：system_info()->font_scale（见 scale_compute）。
 *   font_scale = 屏幕 DPI ÷ 96 × 用户倍数 × 系统“文本大小”倍数
 * 所以换屏幕、按 Ctrl+=、在系统里调大文本都不用改 XML 里的字号。
 * 布局尺寸（行高/内边距/列宽）还是像素，按 SC() 乘：比例就是上面这个 s_scale（同一个值）。
 * 行距也按这个比例走（style_scale.h）。 */
static float s_scale = 1.0f;
static float s_user_zoom = 1.0f;  /* 用户自己调的倍数（持久化）；屏幕比例另算 */
static float s_text_scale = 1.0f; /* 系统“文本大小”（辅助功能→让文本更大）倍数；PIGUI_NO_TEXT_SCALE=1 可不跟 */
static float s_dpi = 1.0f;        /* 屏幕 DPI ÷ 96 */
static uint64_t s_scale_at = 0;   /* 缩放后隔 150ms 没人再按才真重排 */
static bool_t s_scale_pending = FALSE;
static char* s_res_root = NULL;

float app_scale(void) {
  return s_scale;
}

const char* app_res_root(void) {
  return s_res_root;
}

#define SC(v) ((int32_t)((v) * app_scale()))

/* 基准像素字号 → 当前屏幕上的像素（已含 DPI 和用户倍数）。
 * 拿字号算几何（菜单宽、图标基线、行高）就用它，别再乘一次 SC()，否则双重放大。 */
static int32_t font_px(int32_t base_px) {
  return SC(base_px);
}

static void relayout_window(void);
static void update_attach_ui(void);
static void attach_add(const char* path);
static widget_t* open_dialog(const char* name);
static widget_t* open_dialog_no_fit(const char* name);
static void refresh_sidebar_now(void);
#define path_same(a, b) sessions_path_same((a), (b))
static void catalog_rescan(void);
static void catalog_merge_remote_cache(catalog_t* c);
static void remote_catalog_refresh_async(void);
static void remote_catalog_refresh_soon(void);
static void sv_sync_bar(widget_t* sv, int32_t virtual_h);
static widget_t* sv_bar_of(widget_t* sv);
static void sv_wire(widget_t* sv);
static void update_side_foot(void);
static void update_header(void);
static void refresh_sidebar_now(void);
static void row_menu_act(const char* id);
static void add_folder_start(void);
static void remote_folder_open(const char* host_name);
static void dlg_fit(widget_t* dlg);
static void set_text_safe(widget_t* w, const char* text);
static void do_stop(char** paths, int32_t n, bool_t keep_sel);
static void ask_stop(char** paths, int32_t n);
static void delete_or_ask(char** paths, int32_t n);
static void undo_bar_show(const char* msg);
static void undo_bar_hide(void);
static void install_bar_show(const char* dir);
static void install_bar_hide(void);
static void install_poll_step(void);
static void prompt_no_models_dialog(void);
static int32_t undo_last_delete(void);
static ret_t undo_tick(const timer_info_t* timer);
static void dlg_pin(widget_t* w, int32_t x, int32_t y, int32_t cw, int32_t ch);
static bool_t ui_is_typing(void);
static widget_t* ui_focus_widget(void);
static void focus_row_move(int32_t dir);
static int32_t sel_ordered_paths(char*** out_paths, int32_t max);
static bool_t remote_host_is_collapsed(const char* host_id);

static widget_t* s_btnClip = NULL;
static widget_t* s_btnClipX = NULL;
static widget_t* s_lbAttach = NULL;
static widget_t* s_wSidebar = NULL; /* 侧栏容器（多选工具条挂在它身上） */
static widget_t* s_wComposer = NULL; /* 输入区（附件图标条挂在它身上） */
static widget_t* s_attBar = NULL;    /* 输入框里的附件图标条（动态建，见 att_bar_rebuild） */
static int32_t s_att_gen = 0;        /* 附件列表一变就 ++，relayout 时据此重建图标 */
static int32_t s_att_built_gen = -1;
static int32_t s_att_built_chip = 0;
static void att_bar_ensure(void);
static void att_bar_rebuild(void);
static void att_bar_relayout(void);
/* 多选模式时侧栏顶部那条：选了几个 + 删除 + 好了（动态建，见 sel_bar_ensure） */
static widget_t* s_wSelBar = NULL;
static widget_t* s_lbSelCount = NULL;
static widget_t* s_btnSelDel = NULL;
static widget_t* s_btnSelDone = NULL;
static widget_t* s_btnSelStop = NULL;
static void sel_bar_text(void);
static void sel_refresh(void);
static ret_t on_session_context(void* ctx, event_t* e);
static ret_t on_project_context(void* ctx, event_t* e);
static bool_t s_comp_two_row = FALSE; /* 底下那排按钮挤不下就拆排（见 relayout_window） */
static int32_t s_comp_lines_a = 1;    /* 模型/思考占几排 */

static void scale_zoom(float delta);
static void scale_apply_now(void);
static ret_t scale_fixup_timer(const timer_info_t* timer);
static void scale_reset(void);
static void scale_init(void);
static void scale_compute(void);
static void scale_apply(void);
static ret_t on_scroll_view_wheel(void* ctx, event_t* e);
static void mention_relayout(void);
static void mention_shutdown(void);
static ret_t dpi_timer(const timer_info_t* info);
static widget_t* sv_bar_of(widget_t* sv);
static void sv_sync_bar(widget_t* sv, int32_t virtual_h);
static void chat_follow_note(void);
static void update_jump_hint(void);
static ret_t on_jump_to_bottom(void* ctx, event_t* e);

void app_set_res_root(const char* root) {
  TKMEM_FREE(s_res_root);
  s_res_root = root == NULL ? NULL : xstrdup(root);
}

#define SIDEBAR_ROW_H ((int32_t)(32 * app_scale()))
#define SIDEBAR_HEAD_H ((int32_t)(36 * app_scale()))

typedef struct _model_entry {
  char* label;
  char* provider;
  char* id;
  bool_t reasoning;
} model_entry_t;

#define MAX_ATTACH 8
/* 排队消息撤回（Alt+Q）：最近一次发送的原始输入 + 附件 + 完整消息文本快照 */
static void queue_undo_arm(void);
static void queue_undo_clear(void);
static void queue_undo_on_queue_update(cJSON* rec);
static bool_t queue_undo_withdraw(void);
static void queue_undo_prepare(const char* raw_text, bool_t steer);
static bool_t queue_undo_promote(void);
static void queue_bar_update(void);
static void queue_undo_finish_promote(void);
static void queue_undo_finish_interrupt(void);
static void queue_undo_on_disposition(const char* disp);
static void queue_undo_restore_then_clear(void);
static char* s_q_sent_msg = NULL;
static char* s_q_raw_text = NULL;
static char* s_q_attach[MAX_ATTACH];
static int32_t s_q_attach_n = 0;
static bool_t s_q_sent_pending = FALSE;
static bool_t s_q_armed = FALSE;
static bool_t s_q_clear_pending = FALSE;
static bool_t s_q_steer = FALSE;
static bool_t s_q_promote_pending = FALSE;
static bool_t s_q_interrupt_pending = FALSE; /* 插队：已发 abort，等中止回执后立刻发排队消息 */
static pi_t* s_q_owner = NULL; /* 这条排队消息属于哪个 pi 进程，不能跟着前台切换跑到别的会话 */
static bool_t s_q_restore_pending = FALSE; /* 撤回回执到达时原会话已在后台，切回再填回输入框 */
static void queue_undo_foreground_changed(void);
static widget_t* s_lbQueued = NULL;
static widget_t* s_btnQueuedSteer = NULL;
#define MAX_LOAD_ITEMS 120
typedef struct _attach {
  char* path;
  bool_t is_image;
} attach_t;

typedef struct _app {
  pi_t* pi;
  transcript_t tr;
  catalog_t catalog;
  chat_view_t chat;

  widget_t* win;
  widget_t* sv_chat;
  widget_t* sv_sessions;
  widget_t* input;
  widget_t* cb_model;
  widget_t* cb_thinking;
  widget_t* btn_send;
  widget_t* lb_state;
  widget_t* lb_project;
  widget_t* lb_session;
  widget_t* lb_usage;
  widget_t* lb_mode;
  widget_t* lb_side_foot;

  char* cwd;
  char* session_path;
  char* session_host;
  char* session_name;
  char* last_dir;
  char* state_text;
  char* usage_text;
  char* model_label;
  char* filter_text;
  char* pending_send;
  bool_t state_ready;
  bool_t side_focus_row; /* 刚打开/切了会话：下次刷侧栅要把那一行滚进可视区 */
  bool_t hint_new_session; /* 新会话那条提示该不该继续显示（见 hint_new_session_add） */
  attach_t attach[MAX_ATTACH];
  int32_t n_attach;
  /* 历史消息分页：留住上次 get_messages 的原始 JSON，向上滚到头就再加载更早的 */
  char* msgs_json;
  int32_t msgs_total;
  int32_t msg_start;
  /* 扩展 setStatus 的多键状态，显示在侧栏底部 */

  model_entry_t models[MAX_MODELS];
  int32_t n_models;
  char* levels[MAX_LEVELS];
  int32_t n_levels;
  char* thinking_level;

  int32_t queue_count;
  int32_t n_commands;
  bool_t streaming;
  bool_t chat_dirty;
  bool_t sidebar_dirty;

  item_t* cur_assistant;
  sb_t blocks[16];
  int64_t run_started_ms;
} app_t;

static app_t a;
static int64_t s_app_started_ms = 0;

#define JGET(o, k) cJSON_GetObjectItemCaseSensitive((o), (k))
static const char* jstr(cJSON* o, const char* key) {
  cJSON* v = JGET(o, key);
  return (cJSON_IsString(v) && v->valuestring != NULL) ? v->valuestring : NULL;
}
static double jnum(cJSON* o, const char* key, double dflt) {
  cJSON* v = JGET(o, key);
  return cJSON_IsNumber(v) ? v->valuedouble : dflt;
}
static bool_t jbool(cJSON* o, const char* key) {
  cJSON* v = JGET(o, key);
  return cJSON_IsTrue(v) ? TRUE : FALSE;
}

#define NZ(s) ((s) == NULL ? "" : (s))

static void copy_str(char* dst, size_t size, const char* src) {
  if (size == 0) return;
  snprintf(dst, size, "%s", NZ(src));
}

static void set_dialog_text(widget_t* dlg, const char* name, const char* text);
static void disable_im_recursive(widget_t* root);

static void disable_im_recursive(widget_t* root) {
  int32_t i;
  if (root == NULL || root->children == NULL) return;
  if (root->vt != NULL && root->vt->type != NULL) {
    if (tk_str_eq(root->vt->type, WIDGET_TYPE_EDIT)) {
      edit_set_open_im_when_focused(root, FALSE);
    } else if (tk_str_eq(root->vt->type, WIDGET_TYPE_MLEDIT)) {
      /* mledit 和 edit 是两个不同的结构体，不能拿 edit 的 setter 去写 mledit。 */
      mledit_set_open_im_when_focused(root, FALSE);
    }
  }
  if (root->children == NULL) return; /* 懒建的 children：没子控件时是 NULL */
  for (i = 0; i < (int32_t)root->children->size; i++) {
    disable_im_recursive(WIDGET(root->children->elms[i]));
  }
}

/* 弹窗里的输入框光 widget_set_focused 不够。
 *
 * 这些弹窗的 XML 都给 edit/mledit 配了 open_im_when_focused="false"（不要 AWTK 自带的
 * 拼音引擎和软键盘弹出来），代价是聚焦时不会去要输入法：input_method 的目标还停在
 * 主窗口那个输入框、或者已被主窗口失活时清成 NULL。人敲键盘进来的字（Linux 上是
 * SDL_TEXTINPUT → input_method_dispatch_to_widget）就全被丢掉，弹窗里一个字也打不进去 ——
 * 表现出来就是“扩展要我回答时答不了”。所以弹窗得自己把输入法目标指过去
 * （rename_session_open 早就那么干了，见那里注释）。 */
static void dlg_focus_edit_for_im(widget_t* dlg, const char* name) {
  widget_t* ed = dlg == NULL ? NULL : widget_lookup(dlg, name, TRUE);
  if (ed == NULL) return;
  widget_set_focused(ed, TRUE);
  input_method_request(input_method(), ed);
}

static void mark_chat_dirty(void) {
  a.chat_dirty = TRUE;
}

static void mark_sidebar_dirty(void) {
  a.sidebar_dirty = TRUE;
}

static item_t* add_item(item_type_t type, const char* key) {
  item_t* it = tr_append(&(a.tr), type, key);
  if (it != NULL) {
    it->start_ms = now_ms();
    mark_chat_dirty();
  }
  return it;
}

static void add_system_item(const char* text) {
  item_t* it = add_item(IT_SYSTEM, NULL);
  if (it != NULL) {
    sb_set(&(it->text), NZ(text));
    it->settled = TRUE;
  }
}

static void add_system_item_f(const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  add_system_item(buf);
}

/* 新建会话后把焦点交给输入框，并在聊天区留一条看得见的提示。
 *
 * 为什么要有这个函数：点完侧栏项目行的「+」，焦点还在刚才那个按钮/侧栏上，
 * 人接着打字就什么都进不来；而 pi 那边 new_session 只是一条命令，会话文件要到
 * 第一条消息才真落盘，侧栏那一刻也不会多出一行——两件事叠在一起，看上去就是
 * “点了加号，会话建不出来”。（真鼠标自动化测试复现的：点完「+」 focused 不在 input，
 * 直接打字 input 还是空的。） */
/* 新会话那条提示要能抗住“从 pi 拉历史重建转录”，也要能在人开口后真的消失。
 *
 * 为什么单独拆出来：new_session 的回执紧跟一次 get_messages，render_from 开头就
 * tr_clear，刚加的那条提示跟着被抹掉 —— 人那边看到的就是“新会话已建立…”一闪就没了
 * （不到一秒）。所以拿个标记记住“这个会话还没开口”，转录每重建一次就补回去一次。
 * 条目带个固定的 key，补的时候不会叠好几条，人发出第一条消息时也能拿得出来抹掉。 */
#define HINT_NEW_SESSION_KEY "pigui:hint-new-session"

static void hint_new_session_add(void) {
  item_t* it;
  if (!a.hint_new_session) return;
  if (tr_find(&(a.tr), HINT_NEW_SESSION_KEY) != NULL) return; /* 已经有了就别叠 */
  it = tr_append(&(a.tr), IT_SYSTEM, HINT_NEW_SESSION_KEY);
  if (it == NULL) return;
  sb_set(&(it->text), TR("New session started: type below and press Enter."));
  it->settled = TRUE;
  it->start_ms = now_ms();
  mark_chat_dirty();
}

/* 人开口了：不再提，而且界面里那条提示也得真没掉（不只是不再补）。 */
static void hint_new_session_clear(void) {
  item_t* it;
  a.hint_new_session = FALSE;
  it = tr_find(&(a.tr), HINT_NEW_SESSION_KEY);
  if (it == NULL) return;
  if (tr_remove(&(a.tr), it)) chat_rebuild(&(a.chat));
}

static void composer_take_over(void) {
  if (a.input != NULL) {
    widget_set_text_utf8(a.input, "");
    widget_set_focused(a.input, TRUE);
  }
  a.hint_new_session = TRUE;
  hint_new_session_add();
}

/* ------------------------------------------------ 扩展提问（聊天区里的卡片）
 *
 * 扩展用 ctx.ui.select / confirm / input / editor 问人时要回一个 extension_ui_response。
 * 以前是弹模态窗：挡住正在看的聊天、select 只能点固定选项、键盘还打不进去。
 * 现在改成往聊天区最后插一张“提问卡片”（IT_QUESTION）：选项是卡片上的 chip，
 * 也可以直接在底部输入框打字回车当答案（select 也能回自由文本——协议里 select 的
 * value 就是任意字符串）。应答要发回“提问的那个 pi 进程”（后台会话也会问）。
 */
#define MAX_PENDING_Q 8

typedef enum _q_state_t { Q_FREE = 0, Q_PENDING, Q_ANSWERED, Q_CANCELLED } q_state_t;

typedef struct _pending_q {
  char id[80];
  pi_t* pi;
  char method[16]; /* select | confirm | input | editor */
  char* title;
  char* body;    /* confirm 的正文 / input 的 placeholder / editor 的 prefill */
  char* options; /* select 选项：JSON 数组文本 */
  q_state_t state;
} pending_q_t;

static pending_q_t s_q[MAX_PENDING_Q];
static int32_t s_q_n = 0;

static void respond_ui_to(pi_t* pi, cJSON* resp) {
  if (resp == NULL) return;
  if (pi == NULL) pi = a.pi;
  if (pi == NULL) {
    cJSON_Delete(resp);
    return;
  }
  pi_send(pi, resp, NULL);
}

static void respond_value_to(pi_t* pi, const char* id, const char* value) {
  cJSON* r = cJSON_CreateObject();
  if (r == NULL) return;
  cJSON_AddStringToObject(r, "type", "extension_ui_response");
  cJSON_AddStringToObject(r, "id", id == NULL ? "" : id);
  if (value == NULL) {
    cJSON_AddBoolToObject(r, "cancelled", 1);
  } else {
    cJSON_AddStringToObject(r, "value", value);
  }
  respond_ui_to(pi, r);
}

static void respond_confirmed_to(pi_t* pi, const char* id, bool_t confirmed) {
  cJSON* r = cJSON_CreateObject();
  if (r == NULL) return;
  cJSON_AddStringToObject(r, "type", "extension_ui_response");
  cJSON_AddStringToObject(r, "id", id == NULL ? "" : id);
  if (confirmed) {
    cJSON_AddBoolToObject(r, "confirmed", 1);
  } else {
    cJSON_AddBoolToObject(r, "cancelled", 1);
  }
  respond_ui_to(pi, r);
}

static pending_q_t* q_find(const char* id) {
  int32_t i;
  if (id == NULL || id[0] == '\0') return NULL;
  for (i = 0; i < s_q_n; i++) {
    if (s_q[i].state == Q_PENDING && tk_str_eq(s_q[i].id, id)) return s_q + i;
  }
  return NULL;
}

static item_t* q_add_card(pending_q_t* q) {
  item_t* it;
  if (q == NULL) return NULL;
  it = tr_append(&(a.tr), IT_QUESTION, q->id);
  if (it == NULL) return NULL;
  it->tool = xstrdup(q->method);
  sb_set(&(it->text), q->title == NULL ? TR("Question") : q->title);
  if (q->body != NULL) sb_set(&(it->meta), q->body);
  if (q->options != NULL) sb_set(&(it->args), q->options);
  it->status = ST_RUNNING;
  it->settled = FALSE;
  it->start_ms = now_ms();
  it->dirty = TRUE;
  mark_chat_dirty();
  return it;
}

/* 槽位收尾：释放字符串并把槽位标成空闲，下次提问可复用。
   以前只改 state、s_q_n 一直涨，第 9 次提问起就全部被直接取消，字符串也一直漏。 */
static void q_release(pending_q_t* q) {
  if (q == NULL) return;
  TKMEM_FREE(q->title);
  TKMEM_FREE(q->body);
  TKMEM_FREE(q->options);
  memset(q, 0, sizeof(*q));
  q->state = Q_FREE;
}

/* 收到扩展的提问：登记 + 插卡片（不再弹窗） */
static void q_ask(pi_t* pi, const char* id, const char* method, const char* title,
                  const char* body, const char* options_json) {
  pending_q_t* q = NULL;
  int32_t i;
  if (id == NULL || method == NULL) return;
  for (i = 0; i < MAX_PENDING_Q; i++) {
    if (s_q[i].state == Q_FREE) {
      q = s_q + i;
      break;
    }
  }
  if (q == NULL) {
    /* 8 个同时未答都占满了：直接取消，总比让 pi 永远等着强 */
    if (tk_str_eq(method, "confirm"))
      respond_confirmed_to(pi, id, FALSE);
    else
      respond_value_to(pi, id, NULL);
    return;
  }
  memset(q, 0, sizeof(*q));
  copy_str(q->id, sizeof(q->id), id);
  copy_str(q->method, sizeof(q->method), method);
  q->pi = pi;
  q->title = xstrdup(title == NULL ? TR("Question") : title);
  q->body = body == NULL ? NULL : xstrdup(body);
  q->options = options_json == NULL ? NULL : xstrdup(options_json);
  q->state = Q_PENDING;
  if (s_q_n < i + 1) s_q_n = i + 1; /* 只用来遍历：高水位，可回退 */
  log_debug("piGui: 扩展提问 %s（%s）→ 聊天区卡片\n", method, id);
  q_add_card(q);
}

static void q_mark_done(pending_q_t* q, item_status_t st, const char* answer) {
  item_t* it = NULL;
  char id[sizeof(q->id)];
  if (q == NULL || q->state != Q_PENDING) return;
  copy_str(id, sizeof(id), q->id);
  it = tr_find(&(a.tr), id);
  if (it != NULL && it->type == IT_QUESTION) {
    it->status = st;
    it->settled = TRUE;
    it->end_ms = now_ms();
    if (answer != NULL) sb_set(&(it->result), answer);
    it->dirty = TRUE;
    mark_chat_dirty();
  }
  q_release(q);
  while (s_q_n > 0 && s_q[s_q_n - 1].state == Q_FREE) s_q_n--;
}

static void q_cleanup(void) {
  int32_t i;
  for (i = 0; i < s_q_n; i++) q_release(s_q + i);
  s_q_n = 0;
}

static void q_resolve_value(pending_q_t* q, const char* value) {
  if (q == NULL || q->state != Q_PENDING) return;
  respond_value_to(q->pi, q->id, value);
  q_mark_done(q, value == NULL ? ST_ABORTED : ST_DONE, value);
}

static void q_resolve_confirm(pending_q_t* q, bool_t yes) {
  if (q == NULL || q->state != Q_PENDING) return;
  respond_confirmed_to(q->pi, q->id, yes);
  q_mark_done(q, ST_DONE, yes ? TR("Yes") : TR("No"));
}

static void q_resolve_cancel(pending_q_t* q) {
  if (q == NULL || q->state != Q_PENDING) return;
  if (tk_str_eq(q->method, "confirm"))
    respond_confirmed_to(q->pi, q->id, FALSE);
  else
    respond_value_to(q->pi, q->id, NULL);
  q_mark_done(q, ST_ABORTED, NULL);
}

/* 卡片上点了一个 chip：select=选项号（-1=取消），confirm=0 确定/1 取消，input/editor=-1 取消 */
static void on_chat_question_click(item_t* it, int32_t index, const char* text) {
  pending_q_t* q = q_find(it == NULL ? NULL : it->key);
  if (q == NULL) return;
  /* 点完把焦点还给输入框：人接着打字就能直接进输入框（不用再点一下） */
  if (a.input != NULL) widget_set_focused(a.input, TRUE);
  if (tk_str_eq(q->method, "confirm")) {
    if (index == 0)
      q_resolve_confirm(q, TRUE);
    else
      q_resolve_confirm(q, FALSE);
    return;
  }
  if (index < 0) {
    q_resolve_cancel(q);
    return;
  }
  q_resolve_value(q, text == NULL ? "" : text);
}

/* 当前该由输入框回答的那个问题：只认当前前台进程（a.pi）的待答题。
   以前还会回退到“任意待答题”，于是后台会话/切走会话遗留的提问会把用户在输入框
   敲的普通消息当成答案吞掉；那些提问的卡片仍然可以点 chip 回答。 */
static pending_q_t* q_current(void) {
  int32_t i;
  if (a.pi == NULL) return NULL;
  for (i = 0; i < s_q_n; i++) {
    if (s_q[i].state == Q_PENDING && s_q[i].pi == a.pi) return s_q + i;
  }
  return NULL;
}

static bool_t text_is_yes(const char* s) {
  if (s == NULL) return FALSE;
  if (tk_str_ieq(s, "y") || tk_str_ieq(s, "yes") || tk_str_ieq(s, "ok") ||
      tk_str_ieq(s, "true") || tk_str_eq(s, "1") || tk_str_eq(s, "是") ||
      tk_str_eq(s, "好") || tk_str_eq(s, "对") || tk_str_eq(s, "确定") || tk_str_eq(s, "确认") ||
      tk_str_eq(s, "行") || tk_str_eq(s, "嗯"))
    return TRUE;
  return FALSE;
}

static bool_t text_is_no(const char* s) {
  if (s == NULL) return FALSE;
  if (tk_str_ieq(s, "n") || tk_str_ieq(s, "no") || tk_str_ieq(s, "false") ||
      tk_str_eq(s, "0") || tk_str_eq(s, "否") || tk_str_eq(s, "不") || tk_str_eq(s, "取消") ||
      tk_str_eq(s, "不行") || tk_str_eq(s, "没有"))
    return TRUE;
  return FALSE;
}

/* 输入框回车时先问这个：有待答问题就把这句话当答案用掉，不发成新 prompt。
 * 返回 0=没在用（照常发送），1=已当答案用掉（可以清输入框），2=处理了但要留着文字。 */
static int32_t q_try_answer_text(const char* text) {
  pending_q_t* q = q_current();
  if (q == NULL) return 0;
  if (tk_str_eq(q->method, "confirm")) {
    const char* t = text == NULL ? "" : text;
    char buf[64];
    int32_t n = 0;
    /* 去掉首尾空白再比 */
    while (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n') t++;
    while (*t != '\0' && n < (int32_t)sizeof(buf) - 1) buf[n++] = *t++;
    while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\t' || buf[n - 1] == '\r' || buf[n - 1] == '\n')) n--;
    buf[n] = '\0';
    if (text_is_yes(buf)) {
      q_resolve_confirm(q, TRUE);
      return 1;
    }
    if (text_is_no(buf)) {
      q_resolve_confirm(q, FALSE);
      return 1;
    }
    add_system_item(TR("Please answer yes or no (or click a button)."));
    return 2;
  }
  q_resolve_value(q, text == NULL ? "" : text);
  return 1;
}

/* 转录重建（从 pi 拉历史 / 切会话）后，把还等着答的问题卡片补回去 */
static void q_restore_cards(void) {
  int32_t i;
  for (i = 0; i < s_q_n; i++) {
    if (s_q[i].state != Q_PENDING) continue;
    if (tr_find(&(a.tr), s_q[i].id) != NULL) continue;
    q_add_card(s_q + i);
  }
}

/* 那个 pi 进程退了：它名下还等着答的题全标成已取消（不能再等一个不会回话的进程） */
static void q_cancel_for_pi(pi_t* pi) {
  int32_t i;
  if (pi == NULL) return;
  for (i = 0; i < s_q_n; i++) {
    if (s_q[i].state == Q_PENDING && s_q[i].pi == pi) q_mark_done(s_q + i, ST_ABORTED, NULL);
  }
}

static void update_header(void) {
  bool_t remote = (a.session_host != NULL && a.session_host[0] != '\0') ? TRUE : FALSE;
  widget_t* header = (a.win != NULL) ? widget_lookup(a.win, "header", TRUE) : NULL;
  if (header != NULL) widget_use_style(header, remote ? "header_remote" : "header");
  if (a.lb_project != NULL) {
    widget_set_text_utf8(a.lb_project,
                         a.cwd == NULL ? TR("No session open") : dir_basename(a.cwd));
    widget_use_style(a.lb_project, remote ? "brand_remote" : "brand");
  }
  if (a.lb_session != NULL) {
    sb_t s;
    sb_init(&s);
    if (remote) {
      sb_append(&s, a.session_host);
      if (a.session_name != NULL && a.session_name[0] != '\0') {
        sb_append(&s, "  ·  ");
        sb_append(&s, a.session_name);
      }
    } else if (a.session_name != NULL) {
      sb_append(&s, a.session_name);
    }
    if (a.pi != NULL && pi_is_alive(a.pi)) {
      if (s.len > 0) sb_append(&s, "  ");
      sb_append(&s, "");
    }
    widget_set_text_utf8(a.lb_session, sb_str(&s));
    sb_free(&s);
  }
  if (a.lb_state != NULL) {
    widget_set_text_utf8(a.lb_state, a.state_text == NULL ? TR("· not connected") : a.state_text);
  }
  if (a.lb_usage != NULL) {
    widget_set_text_utf8(a.lb_usage, a.usage_text == NULL ? "" : a.usage_text);
  }
  if (a.lb_mode != NULL) {
    sb_t s;
    sb_init(&s);
    if (a.streaming) {
      sb_appendf(&s, a.queue_count > 0 ? TR("running · %d queued") : TR("running…"), a.queue_count);
    } else if (a.n_commands > 0) {
      sb_appendf(&s, TR("%d commands"), a.n_commands);
    }
    widget_set_text_utf8(a.lb_mode, sb_str(&s));
    sb_free(&s);
  }
}

static void set_state(const char* text) {
  TKMEM_FREE(a.state_text);
  a.state_text = xstrdup(text);
  update_header();
}

/* 状态行闪一句再回到原本那句（复制完成这类瞬时反馈用）。
 * 中间要是 pi 那边也改了状态行，就不插手了（下面这个判断就是防这个）。 */
static char s_state_flash[256];
static char s_state_saved[256];

static ret_t state_flash_tick(const timer_info_t* info) {
  (void)info;
  if (s_state_flash[0] != '\0' && a.state_text != NULL && tk_str_eq(a.state_text, s_state_flash)) {
    set_state(s_state_saved);
  }
  s_state_flash[0] = '\0';
  return RET_REMOVE;
}

static void state_flash(const char* text) {
  const char* cur = (a.state_text == NULL) ? "" : a.state_text;
  if (text == NULL) return;
  tk_strncpy_s(s_state_saved, sizeof(s_state_saved), cur, strlen(cur));
  tk_strncpy_s(s_state_flash, sizeof(s_state_flash), text, strlen(text));
  set_state(text);
  if (a.win != NULL) widget_add_timer(a.win, state_flash_tick, 1500);
}

/* ------------------------------------------------------------ 命令 */

static void cmd_get_state(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_state");
}

static void cmd_get_stats(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_session_stats");
}

static void cmd_get_models(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_available_models");
}

static void cmd_get_commands(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_commands");
}

static void cmd_get_thinking_levels(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_available_thinking_levels");
}

static void cmd_get_messages_legacy(void) {
  if (a.pi != NULL) pi_send_simple(a.pi, "get_messages");
}

/* 优先用 get_entries 拿完整会话入口（含压缩前的旧消息），失败/老版本 pi 再退回 get_messages。
 * get_messages 返回的是压缩后的有效模型上下文，压缩后重开会话会看不到摘要之前的历史。 */
static void cmd_get_messages(void) {
  cJSON* cmd;
  if (a.pi == NULL) return;
  cmd = cJSON_CreateObject();
  if (cmd == NULL) return;
  cJSON_AddStringToObject(cmd, "type", "get_entries");
  pi_send(a.pi, cmd, "get_entries");
}

/* ------------------------------------------------------------ 内容解析 */

static void content_to_text(cJSON* content, sb_t* out) {
  if (content == NULL) return;
  if (cJSON_IsString(content)) {
    sb_append(out, content->valuestring);
    return;
  }
  if (cJSON_IsArray(content)) {
    cJSON* item = NULL;
    bool_t first = TRUE;
    cJSON_ArrayForEach(item, content) {
      cJSON* type = JGET(item, "type");
      if (!cJSON_IsString(type)) continue;
      if (tk_str_eq(type->valuestring, "text")) {
        cJSON* t = JGET(item, "text");
        if (!first) sb_append(out, "\n\n");
        first = FALSE;
        if (cJSON_IsString(t)) sb_append(out, t->valuestring);
      } else if (tk_str_eq(type->valuestring, "image")) {
        if (!first) sb_append(out, "\n\n");
        first = FALSE;
        sb_append(out, TR("[image]"));
      }
    }
  }
}

/* 把一条消息/工具结果里带的图片（文本里的图片路径 + base64 image block）收进 it->images。
   路径相对当前项目目录解析；重复的会去重。 */
static void item_set_images(item_t* it, cJSON* content) {
  if (it == NULL) return;
  sb_clear(&(it->images));
  if (content != NULL) img_collect_from_content(content, a.cwd, &(it->images));
}

static void content_to_thinking(cJSON* content, sb_t* out) {
  if (!cJSON_IsArray(content)) return;
  {
    cJSON* item = NULL;
    cJSON_ArrayForEach(item, content) {
      cJSON* type = JGET(item, "type");
      if (cJSON_IsString(type) && tk_str_eq(type->valuestring, "thinking")) {
        cJSON* t = JGET(item, "thinking");
        if (cJSON_IsString(t)) {
          if (out->len > 0) sb_append(out, "\n\n");
          sb_append(out, t->valuestring);
        }
      }
    }
  }
}

static void one_line(char* out, size_t size, const char* text) {
  size_t i = 0;
  size_t o = 0;
  if (text == NULL) {
    *out = '\0';
    return;
  }
  for (; text[i] != '\0' && o + 1 < size; i++) {
    if (text[i] == '\n' || text[i] == '\r') break;
    out[o++] = text[i];
  }
  if (text[i] != '\0' && o + 4 < size) {
    /* 按字节截容易把 UTF-8 半个字切下来（后面会变成乱码），先修边界 */
    o = utf8_trim_partial(out, o);
    out[o++] = ' ';
    out[o++] = '\xe2';
    out[o++] = '\x80';
    out[o++] = '\xa6';
    out[o] = '\0';
  } else {
    out[utf8_trim_partial(out, o)] = '\0';
  }
}

static void summarize_args(const char* tool, cJSON* args, sb_t* meta) {
  const char* keys[] = {"command", "path", "file_path", "pattern", "query", "url", "prompt"};
  uint32_t i;
  if (args == NULL) return;
  for (i = 0; i < ARRAY_SIZE(keys); i++) {
    cJSON* v = JGET(args, keys[i]);
    if (cJSON_IsString(v) && v->valuestring != NULL) {
      char line[180];
      one_line(line, sizeof(line), v->valuestring);
      sb_append(meta, line);
      return;
    }
  }
  {
    char* text = cJSON_PrintUnformatted(args);
    if (text != NULL) {
      char line[180];
      one_line(line, sizeof(line), text);
      sb_append(meta, line);
      TKMEM_FREE(text);
    }
  }
  (void)tool;
}

/* ------------------------------------------------------------ 事件处理 */

static void models_free(void) {
  int32_t i;
  for (i = 0; i < a.n_models; i++) {
    TKMEM_FREE(a.models[i].label);
    TKMEM_FREE(a.models[i].provider);
    TKMEM_FREE(a.models[i].id);
  }
  a.n_models = 0;
}

static void levels_free(void) {
  int32_t i;
  for (i = 0; i < a.n_levels; i++) TKMEM_FREE(a.levels[i]);
  a.n_levels = 0;
}

/* 选择弹窗（模型 / 思考等级 / 扩展 select） */

typedef enum _pick_kind_t {
  PICK_MODEL = 0,
  PICK_THINKING = 1,
  PICK_EXT = 2,
  PICK_LANG = 3,
  PICK_ROW_MENU = 4 /* 侧栏右键菜单（项少、不需要过滤框） */
} pick_kind_t;

typedef struct _pick_ctx_t {
  pick_kind_t kind;
  char ext_id[80];
  char* text;
} pick_ctx_t;

#define MAX_PICK_CTX 600
static pick_ctx_t* s_pick_ctx[MAX_PICK_CTX];
static int32_t s_pick_ctx_n = 0;
static char** s_pick_items = NULL;
static int32_t s_pick_items_n = 0;
/* picker_show 自己拷的一份 items。传进来的 items 是调用方的：扩展 select 那条路是
   show_ext_ui 里 TKMEM_FREE(items) 立刻释放（指向的字符串还是 rec 里 cJSON 的），
   以前过滤框打不进字就没进过 picker_rebuild，一过滤就读已释放内存 -> 段错。 */
static char** s_pick_owned = NULL;
static int32_t s_pick_owned_n = 0;
/* 跟 s_pick_items 一一对应的“每项自己的 ctx id”（右键菜单要用：
   同一个菜单里每一项得带不同的动作）。NULL = 全部用 s_pick_ext_id。 */
static char** s_pick_item_ids = NULL;
static pick_kind_t s_pick_kind = PICK_EXT;
static char s_pick_ext_id[80] = {0};
static widget_t* s_pick_dlg = NULL;
static widget_t* s_pick_sv = NULL;
static widget_t* s_pick_filter = NULL;

static pick_ctx_t* pick_ctx_new(pick_kind_t kind, const char* id, const char* text) {
  pick_ctx_t* c = NULL;
  if (s_pick_ctx_n >= MAX_PICK_CTX) return NULL;
  c = (pick_ctx_t*)TKMEM_ALLOC(sizeof(pick_ctx_t));
  if (c == NULL) return NULL;
  memset(c, 0, sizeof(pick_ctx_t));
  c->kind = kind;
  copy_str(c->ext_id, sizeof(c->ext_id), id);
  c->text = xstrdup(text == NULL ? "" : text);
  s_pick_ctx[s_pick_ctx_n++] = c;
  return c;
}

static void pick_ctxs_free(void) {
  int32_t i;
  for (i = 0; i < s_pick_ctx_n; i++) {
    TKMEM_FREE(s_pick_ctx[i]->text);
    TKMEM_FREE(s_pick_ctx[i]);
  }
  s_pick_ctx_n = 0;
}

static void pick_owned_free(void) {
  int32_t i;
  for (i = 0; i < s_pick_owned_n; i++) TKMEM_FREE(s_pick_owned[i]);
  TKMEM_FREE(s_pick_owned);
  s_pick_owned = NULL;
  s_pick_owned_n = 0;
}

static void update_model_button(void) {
  if (a.cb_model == NULL) return;
  widget_set_text_utf8(a.cb_model, a.model_label == NULL ? TR("Model") : a.model_label);
}

static void update_thinking_button(void) {
  if (a.cb_thinking == NULL) return;
  widget_set_text_utf8(a.cb_thinking,
                       a.thinking_level == NULL ? TR("Thinking level") : a.thinking_level);
}

/* ---------------- 界面语言 ----------------
 * XML 里写的固定文案一律是英文（英文就是 key），窗口/弹窗刚建好时换成当前语言；
 * 代码里动态设的那些走各自的刷新函数（都是 TR(...)）。
 * 缺翻译就显示英文原文，不会出空白。 */
static ret_t i18n_tree_visit(void* ctx, const void* data) {
  char buf[512];
  widget_t* w = (widget_t*)data;
  (void)ctx;
  if (w == NULL || w->vt == NULL) return RET_OK;
  if (widget_get_text_utf8(w, buf, sizeof(buf)) == RET_OK && buf[0] != '\0') {
    const char* t = TR(buf);
    if (!tk_str_eq(t, buf)) widget_set_text_utf8(w, t);
  }
  if (tk_str_eq(w->vt->type, WIDGET_TYPE_EDIT)) {
    edit_t* ed = EDIT(w);
    if (ed->tips != NULL && ed->tips[0] != '\0') {
      const char* t = TR(ed->tips);
      if (!tk_str_eq(t, ed->tips)) edit_set_tips(w, t);
    }
  } else if (tk_str_eq(w->vt->type, WIDGET_TYPE_MLEDIT)) {
    mledit_t* me = MLEDIT(w);
    if (me->tips != NULL && me->tips[0] != '\0') {
      const char* t = TR(me->tips);
      if (!tk_str_eq(t, me->tips)) mledit_set_tips(w, t);
    }
  }
  return RET_OK;
}

static void i18n_apply_tree(widget_t* root) {
  if (root != NULL) widget_foreach(root, i18n_tree_visit, NULL);
}

/* 左侧竖栏全用通用图标，不写字：
 *   1）图标不跟着语言走 —— 万一换成了看不懂的语言，还能认得出入口换回来；
 *   2）竖栏不用为拉丁/西里尔字母拉长。
 * 写成 \x 转义的 UTF-8，免得编辑器改了源文件编码就把图标弄坏（彩色 emoji 走 Twemoji 回退）。
 * main.xml 里也写了同样的图标，这边再设一次是保险。 */
static const struct {
  const char* name;
  const char* icon;
} s_rail_icons[] = {
    {"btn_folder", "\xf0\x9f\x93\x82"}, /* 📂 选项目文件夹 */
    {"btn_refresh", "\xf0\x9f\x94\x84"}, /* 🔄 重扫会话 */
    {"btn_lang", "\xf0\x9f\x8c\x90"},    /* 🌐 界面语言 */
    {"btn_remote", "\xf0\x9f\x96\xa5"}, /* 🖥 远端主机 */
    {"btn_about", "\xe2\x84\xb9\xef\xb8\x8f"}, /* ℹ️ 关于 */
};
#define RAIL_ICON_FONT 18 /* 图标比文字大一号才看得清（100% 基准像素，字身 EM） */

static void rail_apply_icons(widget_t* win) {
  int32_t i = 0;
  if (win == NULL) return;
  for (i = 0; i < (int32_t)(sizeof(s_rail_icons) / sizeof(s_rail_icons[0])); i++) {
    widget_t* w = widget_lookup(win, s_rail_icons[i].name, TRUE);
    if (w != NULL) widget_set_text_utf8(w, s_rail_icons[i].icon);
  }
}

static void rail_icon_fonts(widget_t* win) {
  int32_t i = 0;
  if (win == NULL) return;
  for (i = 0; i < (int32_t)(sizeof(s_rail_icons) / sizeof(s_rail_icons[0])); i++) {
    widget_t* w = widget_lookup(win, s_rail_icons[i].name, TRUE);
    if (w != NULL) widget_set_style_int(w, "font_size", RAIL_ICON_FONT);
  }
}

/* 换语言后要重设的固定文案（名字对 main.xml）。左侧那四个是图标，不在这儿。
 * 主窗口不能重跑 i18n_apply_tree（里面的文案已经被代码换成当前语言了），所以手工点名。 */
static const struct {
  const char* name;
  const char* key;
} s_static_texts[] = {
    {"lb_side_title", "Sessions"}, {"btn_clip", "Attach"},
    {"btn_clip_x", "Clear"},      {"btn_stop", "Stop"},
    {"btn_send", "Send"},         {"lb_jump", "Back to bottom"},
};

static void i18n_refresh_ui(void) {
  int32_t i = 0;
  const int32_t n = (int32_t)(sizeof(s_static_texts) / sizeof(s_static_texts[0]));
  if (a.win == NULL) return;
  for (i = 0; i < n; i++) {
    widget_t* w = widget_lookup(a.win, s_static_texts[i].name, TRUE);
    if (w != NULL) widget_set_text_utf8(w, TR(s_static_texts[i].key));
  }
  rail_apply_icons(a.win); /* 四个竖栏图标不跟着语言变（换错了也能找到） */
  if (a.input != NULL)
    mledit_set_tips(a.input, TR("Type a message  ·  Enter sends  ·  Shift+Enter newline"));
  {
    widget_t* f = widget_lookup(a.win, "filter", TRUE);
    if (f != NULL) edit_set_tips(f, TR("Filter sessions…"));
  }
  if (s_btnSelDel != NULL) widget_set_text_utf8(s_btnSelDel, TR("Delete"));
  if (s_btnSelDone != NULL) widget_set_text_utf8(s_btnSelDone, TR("Done"));
  sel_bar_text();
  update_model_button();
  update_thinking_button();
  update_header();
  update_side_foot();
  update_attach_ui();
  relayout_window();
  refresh_sidebar_now();
  add_system_item_f(TR("Interface language switched to %s"), i18n_current_label());
}

static ret_t on_pick_item(void* ctx, event_t* e) {
  pick_ctx_t* c = (pick_ctx_t*)ctx;
  bool_t close_after = TRUE;
  (void)e;
  if (c == NULL) return RET_OK;
  switch (c->kind) {
    case PICK_MODEL: {
      int32_t i;
      for (i = 0; i < a.n_models; i++) {
        if (tk_str_eq(a.models[i].label, c->text)) {
          cJSON* cmd = cJSON_CreateObject();
          if (cmd != NULL) {
            char* req_id;
            cJSON_AddStringToObject(cmd, "type", "set_model");
            cJSON_AddStringToObject(cmd, "provider", a.models[i].provider);
            cJSON_AddStringToObject(cmd, "modelId", a.models[i].id);
            req_id = pi_send(a.pi, cmd, "setmodel");
            TKMEM_FREE(req_id);
          }
          TKMEM_FREE(a.model_label);
          a.model_label = xstrdup(a.models[i].label);
          update_model_button();
          break;
        }
      }
    } break;
    case PICK_THINKING: {
      cJSON* cmd = cJSON_CreateObject();
      if (cmd != NULL) {
        char* req_id;
        cJSON_AddStringToObject(cmd, "type", "set_thinking_level");
        cJSON_AddStringToObject(cmd, "level", c->text);
        req_id = pi_send(a.pi, cmd, "setthinking");
        TKMEM_FREE(req_id);
      }
      TKMEM_FREE(a.thinking_level);
      a.thinking_level = xstrdup(c->text);
      update_thinking_button();
    } break;
    case PICK_LANG: {
      const lang_info_t* l = i18n_lang_by_label(c->text);
      log_debug("piGui: 选语言 %s\n", c->text == NULL ? "?" : c->text);
      if (l != NULL && !tk_str_eq(l->code, i18n_lang())) {
        if (!i18n_set_and_save_lang(l->code))
          add_system_item_f(TR("Language file missing: %s"), l->code);
        else
          i18n_refresh_ui();
      }
    } break;
    case PICK_ROW_MENU: {
      char idbuf[80];
      widget_t* old_dlg = s_pick_dlg;
      tk_strncpy(idbuf, c->ext_id, sizeof(idbuf) - 1);
      idbuf[sizeof(idbuf) - 1] = '\0';
      log_debug("piGui: 右键菜单选了 %s（id=%s）\n", c->text == NULL ? "?" : c->text, idbuf);
      /* 先关旧菜单再执行动作：动作本身可能再弹新菜单/对话框（如「打开项目文件夹」），
         不能等执行完又把新弹出来的东西当成旧菜单关掉。 */
      s_pick_dlg = NULL;
      if (old_dlg != NULL) window_close(old_dlg);
      close_after = FALSE;
      row_menu_act(idbuf);
    } break;
    case PICK_EXT:
    default:
      respond_value_to(a.pi, c->ext_id, c->text);
      break;
  }
  if (close_after && s_pick_dlg != NULL) {
    window_close(s_pick_dlg);
    s_pick_dlg = NULL;
  }
  return RET_OK;
}

static void picker_rebuild(void) {
  int32_t i;
  int32_t y = 0;
  char filter[256] = {0};
  if (s_pick_sv == NULL) return;
  if (s_pick_filter != NULL) widget_get_text_utf8(s_pick_filter, filter, sizeof(filter));
  chat_destroy_rows(s_pick_sv);
  pick_ctxs_free(); /* 旧按钮连带它们的 ctx 一起消失：不释放每过滤一字就泄一批，
                       堆到 MAX_PICK_CTX 后 pick_ctx_new 返 NULL，条目点击全静默失效 */
  for (i = 0; i < s_pick_items_n; i++) {
    const char* text = s_pick_items[i];
    const char* id = s_pick_item_ids != NULL ? s_pick_item_ids[i] : s_pick_ext_id;
    if (*filter != '\0' && !str_contains_ci(text, filter)) continue;
    {
      widget_t* btn = button_create(s_pick_sv, 0, y, s_pick_sv->w, 38);
      widget_set_name(btn, "pitem"); /* 测试脚本靠这个名 + text= 认菜单项 */
      widget_use_style(btn, "plist"); /* 列表条目靠左（chip 现在是动作按钮，文字居中） */
      widget_set_text_utf8(btn, text);
      widget_on(btn, EVT_CLICK, on_pick_item, pick_ctx_new(s_pick_kind, id, text));
      y += 40;
    }
  }
  scroll_view_set_virtual_h(s_pick_sv, y + 6);
  widget_invalidate_force(s_pick_sv, NULL);
}

static ret_t on_pick_filter_changed(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  picker_rebuild();
  return RET_OK;
}

static ret_t on_pick_cancel(void* ctx, event_t* e);

/* 过滤框里的按键：Enter = 选当前过滤出来的第一项（不用摸鼠标），Esc = 取消。
 * 扩展为什么要回答的时候，键盘也能把话说完。 */
static ret_t on_pick_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  char filter[256] = {0};
  int32_t i;
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_ESCAPE) {
    on_pick_cancel(NULL, e);
    return RET_STOP;
  }
  if (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER) {
    if (s_pick_filter != NULL) widget_get_text_utf8(s_pick_filter, filter, sizeof(filter));
    for (i = 0; i < s_pick_items_n; i++) {
      const char* text = s_pick_items[i];
      const char* id = s_pick_item_ids != NULL ? s_pick_item_ids[i] : s_pick_ext_id;
      if (*filter != '\0' && !str_contains_ci(text, filter)) continue;
      on_pick_item(pick_ctx_new(s_pick_kind, id, text), e);
      return RET_STOP;
    }
  }
  return RET_OK;
}

static ret_t on_pick_cancel(void* ctx, event_t* e) {
  (void)ctx;
  if (s_pick_kind == PICK_EXT && s_pick_ext_id[0] != '\0') respond_value_to(a.pi, s_pick_ext_id, NULL);
  if (s_pick_dlg != NULL) window_close(s_pick_dlg);
  s_pick_dlg = NULL;
  (void)e;
  return RET_OK;
}

static void picker_show(const char* title, char** items, char** ids, int32_t n, pick_kind_t kind,
                        const char* ext_id) {
  widget_t* dlg = open_dialog("dlg_select");
  if (dlg == NULL) return;
  pick_ctxs_free();
  disable_im_recursive(dlg);
  s_pick_dlg = dlg;
  s_pick_kind = kind;
  s_pick_item_ids = ids;
  s_pick_sv = widget_lookup(dlg, "options", TRUE);
  if (s_pick_sv != NULL)
    widget_on(s_pick_sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, s_pick_sv);
  s_pick_filter = widget_lookup(dlg, "filter", TRUE);
  /* items 是调用方持有的（扩展 select 那条路传完就 TKMEM_FREE，字符串还是 rec 里的
     cJSON），拷一份自己用，别借指针。 */
  pick_owned_free();
  if (n > 0 && items != NULL) {
    int32_t i;
    s_pick_owned = (char**)TKMEM_ZALLOCN(char*, n);
    if (s_pick_owned != NULL) {
      for (i = 0; i < n; i++) s_pick_owned[i] = xstrdup(items[i] == NULL ? "" : items[i]);
      s_pick_owned_n = n;
    }
  }
  s_pick_items = s_pick_owned;
  s_pick_items_n = s_pick_owned == NULL ? 0 : n;
  copy_str(s_pick_ext_id, sizeof(s_pick_ext_id), ext_id);
  set_dialog_text(dlg, "lb_title", title);
  widget_on(widget_lookup(dlg, "btn_cancel", TRUE), EVT_CLICK, on_pick_cancel, NULL);
  if (s_pick_filter != NULL) {
    widget_set_text_utf8(s_pick_filter, "");
    widget_on(s_pick_filter, EVT_VALUE_CHANGED, on_pick_filter_changed, NULL);
    /* 边打边过滤：AWTK 的 edit 敲键时只发 VALUE_CHANGING，VALUE_CHANGED 要失焦才发 */
    widget_on(s_pick_filter, EVT_VALUE_CHANGING, on_pick_filter_changed, NULL);
    widget_on(s_pick_filter, EVT_KEY_DOWN, on_pick_key, NULL);
  }
  picker_rebuild();
  /* 过滤框一开就能打字（同样得自己指输入法目标，理由见 dlg_focus_edit_for_im） */
  dlg_focus_edit_for_im(dlg, "filter");
}

/* 「语言」按钮：弹一个列表，选完就换（存到 %LOCALAPPDATA%\piGui\lang.txt，下次启动照用）。
 * 列表项用该语言自己写的名字（简体中文 / English / 日本語 …）。 */
static char* s_lang_items[16];
static int32_t s_lang_items_n = 0;

static ret_t on_btn_lang(void* ctx, event_t* e) {
  int32_t i = 0;
  int32_t n = 0;
  int32_t cap = (int32_t)(sizeof(s_lang_items) / sizeof(s_lang_items[0]));
  const lang_info_t* langs = i18n_langs(&n);
  (void)ctx;
  (void)e;
  if (s_lang_items_n == 0) {
    for (i = 0; i < n && i < cap; i++) {
      s_lang_items[i] = xstrdup(i18n_lang_label(langs + i));
      if (s_lang_items[i] != NULL) s_lang_items_n = i + 1;
    }
  }
  if (s_lang_items_n <= 0) return RET_OK;
  log_debug("piGui: 按了「语言」（当前=%s）\n", i18n_lang());
  /* 标题带上当前语言代码：就算现在处在看不懂的语言里，也能认出 (de) 这种代码 */
  {
    char* title = xstrdupf(TR("Interface language (%s)"), i18n_lang());
    picker_show(title == NULL ? TR("Interface language") : title, s_lang_items, NULL,
                s_lang_items_n,
                PICK_LANG, NULL);
    TKMEM_FREE(title);
  }
  return RET_OK;
}

static void update_model_label(const char* provider, const char* id, const char* name) {
  sb_t s;
  sb_init(&s);
  sb_append(&s, provider == NULL ? "?" : provider);
  sb_append_char(&s, '/');
  sb_append(&s, id == NULL ? "?" : id);
  if (name != NULL && id != NULL && !tk_str_eq(name, id)) sb_appendf(&s, " · %s", name);
  TKMEM_FREE(a.model_label);
  a.model_label = xstrdup(sb_str(&s));
  sb_free(&s);
  update_model_button();
}

static void apply_model(cJSON* model) {
  update_model_label(jstr(model, "provider"), jstr(model, "id"), jstr(model, "name"));
}

static void on_tool_start(item_t* it, const char* tool, cJSON* args, int64_t when) {
  if (it->tool == NULL && tool != NULL) it->tool = xstrdup(tool);
  it->status = ST_RUNNING;
  it->start_ms = when;
  it->end_ms = 0;
  if (args != NULL) {
    char* text = cJSON_PrintUnformatted(args);
    if (text != NULL) {
      sb_set(&(it->args), text);
      TKMEM_FREE(text);
    }
    sb_set(&(it->meta), "");
    summarize_args(tool, args, &(it->meta));
  }
  it->dirty = TRUE;
  mark_chat_dirty();
}

static void on_tool_end(item_t* it, cJSON* result, bool_t is_error, double duration_ms) {
  if (result != NULL) {
    sb_t txt;
    cJSON* content = cJSON_IsObject(result) ? JGET(result, "content") : result;
    sb_init(&txt);
    if (cJSON_IsObject(result)) {
      content_to_text(content, &txt);
      if (txt.len == 0) {
        char* raw = cJSON_PrintUnformatted(result);
        if (raw != NULL) {
          sb_set(&txt, raw);
          TKMEM_FREE(raw);
        }
      }
    } else {
      content_to_text(content, &txt);
    }
    sb_set(&(it->result), sb_str(&txt));
    sb_free(&txt);
    item_set_images(it, content);
  }
  it->status = is_error ? ST_ERROR : ST_DONE;
  it->end_ms = it->start_ms + (int64_t)duration_ms;
  if (it->end_ms < it->start_ms) it->end_ms = now_ms();
  if (a.tr.pending > 0) a.tr.pending--;
  it->dirty = TRUE;
  mark_chat_dirty();
}

static item_t* ensure_tool_item(const char* call_id, const char* tool) {
  item_t* it = tr_find(&(a.tr), call_id);
  if (it == NULL) {
    it = add_item(IT_TOOL, call_id);
    if (it != NULL) a.tr.pending++;
  }
  if (it != NULL && it->tool == NULL && tool != NULL) it->tool = xstrdup(tool);
  return it;
}

static void blocks_reset(void) {
  int32_t i;
  for (i = 0; i < 16; i++) sb_free(&(a.blocks[i]));
  for (i = 0; i < 16; i++) sb_init(&(a.blocks[i]));
}

static void blocks_join(item_t* it) {
  int32_t i;
  sb_clear(&(it->text));
  for (i = 0; i < 16; i++) {
    if (a.blocks[i].len == 0) continue;
    if (it->text.len > 0) sb_append(&(it->text), "\n\n");
    sb_append(&(it->text), sb_str(&(a.blocks[i])));
  }
}

static void apply_assistant_message(item_t* it, cJSON* msg) {
  cJSON* content = JGET(msg, "content");
  sb_t text;
  sb_init(&text);
  content_to_text(content, &text);
  sb_set(&(it->text), sb_str(&text));
  sb_free(&text);
  item_set_images(it, content);

  if (cJSON_IsArray(content)) {
    cJSON* item = NULL;
    cJSON_ArrayForEach(item, content) {
      cJSON* type = JGET(item, "type");
      if (!cJSON_IsString(type)) continue;
      if (tk_str_eq(type->valuestring, "toolCall")) {
        const char* id = jstr(item, "id");
        const char* name = jstr(item, "name");
        item_t* tool = ensure_tool_item(id, name);
        if (tool != NULL) {
          cJSON* args = JGET(item, "arguments");
          if (args != NULL) {
            char* raw = cJSON_PrintUnformatted(args);
            if (raw != NULL) {
              sb_set(&(tool->args), raw);
              TKMEM_FREE(raw);
            }
            sb_set(&(tool->meta), "");
            summarize_args(name, args, &(tool->meta));
          }
          if (tool->status == ST_RUNNING) {
            tool->status = ST_DONE;
            if (a.tr.pending > 0) a.tr.pending--;
          }
          tool->dirty = TRUE;
        }
      } else if (tk_str_eq(type->valuestring, "thinking")) {
        sb_t th;
        sb_init(&th);
        content_to_thinking(content, &th);
        if (th.len > 0) {
          item_t* find = tr_last(&(a.tr), IT_THINKING);
          if (find == NULL || find->settled) {
            find = add_item(IT_THINKING, NULL);
          }
          if (find != NULL) {
            sb_set(&(find->text), sb_str(&th));
            find->status = ST_DONE;
            find->settled = TRUE;
            find->dirty = TRUE;
          }
        }
        sb_free(&th);
      }
    }
  }
  it->settled = TRUE;
  it->streaming = FALSE;
  it->status = ST_DONE; /* 之前只改了 settled/streaming，status 还停在 ST_RUNNING，
                           导致这次进程中实时收到的回复不显示 Fork（只有历史加载的才显示） */
  it->end_ms = now_ms();
  it->dirty = TRUE;
  mark_chat_dirty();
}

static void on_message_start(cJSON* rec) {
  cJSON* msg = JGET(rec, "message");
  const char* role = jstr(msg, "role");
  if (role == NULL) return;
  if (tk_str_eq(role, "user")) {
    /* 排队消息真正开始执行时，pi 会发 message_start(role=user)；
       即使 queue_update 早于 queued 回执到达，这里也把“已排队”提示清掉 */
    if (s_q_armed && !s_q_clear_pending) queue_undo_clear();
    item_t* it = add_item(IT_USER, NULL);
    if (it != NULL) {
      content_to_text(JGET(msg, "content"), &(it->text));
      item_set_images(it, JGET(msg, "content"));
      it->settled = TRUE;
    }
  } else if (tk_str_eq(role, "assistant")) {
    item_t* it = add_item(IT_ASSISTANT, NULL);
    if (it != NULL) {
      it->streaming = TRUE;
      it->status = ST_RUNNING;
      a.cur_assistant = it;
      blocks_reset();
    }
  }
}

static void on_message_update(cJSON* rec) {
  cJSON* ev = JGET(rec, "assistantMessageEvent");
  const char* type = jstr(ev, "type");
  item_t* it = a.cur_assistant;
  int32_t idx = (int32_t)jnum(ev, "contentIndex", 0);
  if (type == NULL || it == NULL) return;

  if (idx < 0 || idx >= 16) idx = 0;

  if (tk_str_eq(type, "text_start")) {
    sb_clear(&(a.blocks[idx]));
  } else if (tk_str_eq(type, "text_delta")) {
    const char* delta = jstr(ev, "delta");
    if (delta != NULL) {
      sb_append(&(a.blocks[idx]), delta);
      sb_append(&(it->text), delta);
      it->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "text_end")) {
    const char* content = jstr(ev, "content");
    if (content != NULL) {
      sb_set(&(a.blocks[idx]), content);
      blocks_join(it);
      it->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "thinking_start")) {
    item_t* th = tr_last(&(a.tr), IT_THINKING);
    if (th == NULL || th->settled) {
      th = add_item(IT_THINKING, NULL);
      if (th != NULL) {
        th->status = ST_RUNNING;
        th->start_ms = now_ms();
      }
    }
  } else if (tk_str_eq(type, "thinking_delta")) {
    const char* delta = jstr(ev, "delta");
    item_t* th = tr_last(&(a.tr), IT_THINKING);
    if (delta != NULL && th != NULL) {
      sb_append(&(th->text), delta);
      th->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "thinking_end")) {
    const char* content = jstr(ev, "content");
    item_t* th = tr_last(&(a.tr), IT_THINKING);
    if (th != NULL) {
      if (content != NULL && *content != '\0') sb_set(&(th->text), content);
      th->settled = TRUE;
      th->status = ST_DONE;
      th->end_ms = now_ms();
      th->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "toolcall_start")) {
    const char* id = jstr(ev, "id");
    const char* name = jstr(ev, "toolName");
    item_t* tool = ensure_tool_item(id, name);
    if (tool != NULL) on_tool_start(tool, name, NULL, now_ms());
  } else if (tk_str_eq(type, "toolcall_end")) {
    cJSON* call = JGET(ev, "toolCall");
    const char* id = jstr(call, "id");
    item_t* tool = id == NULL ? tr_last(&(a.tr), IT_TOOL) : ensure_tool_item(id, jstr(call, "name"));
    if (tool != NULL) {
      cJSON* args = JGET(call, "arguments");
      if (args != NULL) {
        char* raw = cJSON_PrintUnformatted(args);
        if (raw != NULL) {
          sb_set(&(tool->args), raw);
          TKMEM_FREE(raw);
        }
        sb_set(&(tool->meta), "");
        summarize_args(tool->tool, args, &(tool->meta));
      }
      tool->dirty = TRUE;
      mark_chat_dirty();
    }
  }
}

static void on_message_end(cJSON* rec) {
  cJSON* msg = JGET(rec, "message");
  const char* role = jstr(msg, "role");
  if (role == NULL) return;
  if (tk_str_eq(role, "assistant") && a.cur_assistant != NULL) {
    apply_assistant_message(a.cur_assistant, msg);
    a.cur_assistant = NULL;
  } else if (tk_str_eq(role, "user")) {
    item_t* it = tr_last(&(a.tr), IT_USER);
    if (it != NULL) {
      /* message_start 时已经填过一次，这里以最终内容为准，先清空避免重复 */
      sb_clear(&(it->text));
      content_to_text(JGET(msg, "content"), &(it->text));
      item_set_images(it, JGET(msg, "content"));
      it->settled = TRUE;
      it->dirty = TRUE;
      mark_chat_dirty();
    }
  }
}

/* 从 messages 的第 start 条开始渲染（start>0 时顶部放一条“更早”提示） */
static void render_from(cJSON* messages, int32_t start) {
  cJSON* msg = NULL;
  int32_t seen = 0;
  tr_clear(&(a.tr));
  a.cur_assistant = NULL;
  if (!cJSON_IsArray(messages)) {
    hint_new_session_add();
    return;
  }
  if (start > 0) {
    item_t* it = tr_append(&(a.tr), IT_SYSTEM, NULL);
    if (it != NULL) {
      sb_appendf(&(it->text), TR("(%d earlier messages; scroll up to load them)"), start);
      it->settled = TRUE;
    }
  }
  cJSON_ArrayForEach(msg, messages) {
    const char* role;
    if (seen++ < start) continue;
    role = jstr(msg, "role");
    if (role == NULL) continue;
    if (tk_str_eq(role, "user")) {
      item_t* it = tr_append(&(a.tr), IT_USER, NULL);
      if (it != NULL) {
        content_to_text(JGET(msg, "content"), &(it->text));
        item_set_images(it, JGET(msg, "content"));
        it->settled = TRUE;
      }
    } else if (tk_str_eq(role, "assistant")) {
      item_t* it = tr_append(&(a.tr), IT_ASSISTANT, NULL);
      if (it != NULL) apply_assistant_message(it, msg);
    } else if (tk_str_eq(role, "toolResult")) {
      const char* call_id = jstr(msg, "toolCallId");
      item_t* tool = call_id == NULL ? NULL : tr_find(&(a.tr), call_id);
      if (tool == NULL) {
        tool = tr_append(&(a.tr), IT_TOOL, call_id);
        if (tool != NULL) tool->tool = xstrdup(jstr(msg, "toolName"));
      }
      if (tool != NULL) {
        sb_t txt;
        sb_init(&txt);
        content_to_text(JGET(msg, "content"), &txt);
        sb_set(&(tool->result), sb_str(&txt));
        sb_free(&txt);
        item_set_images(tool, JGET(msg, "content"));
        tool->status = jbool(msg, "isError") ? ST_ERROR : ST_DONE;
        tool->dirty = TRUE;
      }
    } else if (tk_str_eq(role, "system")) {
      item_t* it = tr_append(&(a.tr), IT_SYSTEM, NULL);
      if (it != NULL) {
        content_to_text(JGET(msg, "content"), &(it->text));
        item_set_images(it, JGET(msg, "content"));
        it->settled = TRUE;
      }
    }
  }
  a.tr.pending = 0;
  hint_new_session_add(); /* 上面 tr_clear 把新会话提示抹了，补回来 */
  q_restore_cards();      /* 还等着答的提问卡片也补回去 */
  log_debug("piGui: 历史消息条目=%d（从第 %d 条开始）\n", a.tr.n, start);
  platform_mem_probe("历史渲染前");
  chat_rebuild(&(a.chat));
  platform_mem_probe("历史渲染后");
}

/* 留住本次 get_messages 的全部消息，先只渲染最近 MAX_LOAD_ITEMS 条；
 * 整轮折叠后若内容还不够撑满一屏且前面还有历史消息，自动多拉几批，避免“无法往上滚加载”。 */
static void load_messages(cJSON* messages) {
  if (!cJSON_IsArray(messages)) return;
  a.msgs_total = cJSON_GetArraySize(messages);
  TKMEM_FREE(a.msgs_json);
  a.msgs_json = cJSON_PrintUnformatted(messages);
  a.msg_start = a.msgs_total > MAX_LOAD_ITEMS ? (a.msgs_total - MAX_LOAD_ITEMS) : 0;
  a.chat.follow = TRUE;
  render_from(messages, a.msg_start);
  while (a.msg_start > 0 && a.sv_chat != NULL && a.sv_chat->h > 0 &&
         a.chat.total_h <= a.sv_chat->h + 40) {
    a.msg_start = a.msg_start > MAX_LOAD_ITEMS ? (a.msg_start - MAX_LOAD_ITEMS) : 0;
    render_from(messages, a.msg_start);
  }
  if (a.sv_chat != NULL) sv_sync_bar(a.sv_chat, a.chat.total_h);
}

/* 向上滚到头：再加载更早的 MAX_LOAD_ITEMS 条，并保住当前阅读位置 */
static void load_earlier(void) {
  cJSON* arr = NULL;
  widget_t* sv = a.sv_chat;
  int32_t new_start, old_total, old_off;
  if (a.msgs_json == NULL || a.msg_start <= 0) return;
  new_start = a.msg_start - MAX_LOAD_ITEMS;
  if (new_start < 0) new_start = 0;
  old_total = a.chat.total_h;
  old_off = sv != NULL ? (int32_t)SCROLL_VIEW(sv)->yoffset : 0;
  arr = cJSON_Parse(a.msgs_json);
  if (arr == NULL) return;
  a.msg_start = new_start;
  a.chat.follow = FALSE; /* 在读历史，别再自动跳到底 */
  log_debug("piGui: 加载更早消息 -> 从第 %d 条开始\n", new_start);
  render_from(arr, new_start);
  /* 若新加载的一批消息恰好全部并入已有折叠组导致高度未变，且前面还有更早消息，继续往前拉一批 */
  while (a.msg_start > 0 && a.chat.total_h <= old_total) {
    a.msg_start = a.msg_start > MAX_LOAD_ITEMS ? (a.msg_start - MAX_LOAD_ITEMS) : 0;
    render_from(arr, a.msg_start);
  }
  cJSON_Delete(arr);
  if (sv != NULL) {
    int32_t delta = a.chat.total_h - old_total;
    int32_t target = old_off + (delta > 0 ? delta + 8 : 0);
    int32_t max_off = tk_max(0, a.chat.total_h - sv->h);
    if (target > max_off) target = max_off;
    if (target < 0) target = 0;
    scroll_view_set_offset(sv, 0, target);
    sv_sync_bar(sv, a.chat.total_h);
  }
}

/* 把 pi get_entries 返回的 entries 还原成完整消息数组：从 leafId 沿 parentId 走当前分支，
 * 只取 type=message 的原始消息（跳过 compaction 摘要本身，但保留压缩前的旧消息）。
 * 这样 UI 展示的是完整历史，同时 pi 发给模型的上下文仍按它自己的压缩结果。 */
static cJSON* messages_from_entries(cJSON* entries, const char* leaf_id) {
  int32_t n, i;
  int32_t np = 0;
  int32_t guard = 0;
  cJSON** path = NULL;
  cJSON* messages = NULL;
  const char* cur = leaf_id;
  if (!cJSON_IsArray(entries)) return NULL;
  n = cJSON_GetArraySize(entries);
  if (n <= 0) return NULL;
  if (cur == NULL || *cur == '\0') {
    cJSON* last = cJSON_GetArrayItem(entries, n - 1);
    cur = jstr(last, "id");
    if (cur == NULL || *cur == '\0') return NULL;
  }
  path = (cJSON**)TKMEM_ALLOC(sizeof(cJSON*) * (size_t)n);
  if (path == NULL) return NULL;
  while (cur != NULL && *cur != '\0' && guard < n) {
    cJSON* found = NULL;
    cJSON* e = NULL;
    cJSON_ArrayForEach(e, entries) {
      if (tk_str_eq(jstr(e, "id"), cur)) {
        found = e;
        break;
      }
    }
    if (found == NULL) break;
    path[np++] = found;
    cur = jstr(found, "parentId");
    guard++;
  }
  if (np <= 0) {
    TKMEM_FREE(path);
    return NULL;
  }
  messages = cJSON_CreateArray();
  if (messages == NULL) {
    TKMEM_FREE(path);
    return NULL;
  }
  for (i = np - 1; i >= 0; i--) {
    cJSON* e = path[i];
    if (tk_str_eq(jstr(e, "type"), "message")) {
      cJSON* msg = JGET(e, "message");
      if (cJSON_IsObject(msg)) {
        cJSON* copy = cJSON_Duplicate(msg, 1);
        if (copy != NULL) cJSON_AddItemToArray(messages, copy);
      }
    }
  }
  TKMEM_FREE(path);
  return messages;
}

static void show_ext_ui(pi_t* pi, cJSON* rec);

/* ------------------------------------------------------------ 多进程：后台会话继续跑
 * 一个会话 = 一个 pi 进程。点别的会话**不打断**正在跑的那轮：
 *   · 目标会话已经有进程 → 直接切过去看它（那边继续跑）
 *   · 前台进程闲着       → 复用前台进程发 switch_session（没在跑，谈不上打断）
 *   · 前台进程正忙       → 把它转后台，给目标会话另起一个进程（--session 绑定）
 * 同一会话里上一轮没结束就发提示词 → 用 follow_up 排队（pi 会在当前轮结束后开始这一轮），
 * 不再用 steer 插话，也不再靠 switch_session。
 * 进程上限 WORKER_MAX；满了先收空闲的后台进程，正在跑的不收。 */
#define WORKER_MAX 10

typedef struct _worker {
  pi_t* pi;
  char* cwd;
  char* session_path; /* 这个进程绑定的会话文件（get_state 会校准） */
  char* host_id;      /* NULL/空 = 本机；否则是 remote_host_t.name */
  bool_t fg;          /* 前台：界面显示它的转录 */
  bool_t streaming;   /* 它那一轮还没结束 */
  int32_t queue_count; /* 它自己队列里的待处理消息数（跟会话走，不跟界面全局走） */
} worker_t;

static bool_t host_same_id(const char* a, const char* b) {
  const char* x = (a != NULL && a[0] != '\0') ? a : "";
  const char* y = (b != NULL && b[0] != '\0') ? b : "";
  return tk_str_eq(x, y);
}

static worker_t s_wk[WORKER_MAX];
static int32_t s_wk_n = 0; /* 高位水位，槽位回收后置空不搬动 */

static void on_record(void* ctx, cJSON* rec);

static worker_t* fg_worker(void) {
  int32_t i;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && s_wk[i].fg) return s_wk + i;
  }
  return NULL;
}

static worker_t* worker_find_host(const char* session_path, const char* host_id) {
  int32_t i;
  if (session_path == NULL) return NULL;
  for (i = 0; i < s_wk_n; i++) {
    /* 已经退出的进程不能算“这个会话已经有进程”，否则点它会接到一个死管道上 */
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) &&
        host_same_id(s_wk[i].host_id, host_id) &&
        path_same(s_wk[i].session_path, session_path))
      return s_wk + i;
  }
  return NULL;
}

static worker_t* worker_find(const char* session_path) {
  int32_t i;
  if (session_path == NULL) return NULL;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) &&
        path_same(s_wk[i].session_path, session_path))
      return s_wk + i;
  }
  return NULL;
}

/* 这个目录下有没有还活着的进程（前台后台都算）——「在这个文件夹下新建会话」要用 */
static worker_t* worker_for_cwd_host(const char* dir, const char* host_id) {
  int32_t i;
  if (dir == NULL) return NULL;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) && host_same_id(s_wk[i].host_id, host_id) &&
        s_wk[i].cwd != NULL && path_same(s_wk[i].cwd, dir)) {
      return s_wk + i;
    }
  }
  return NULL;
}

static worker_t* worker_for_cwd(const char* dir) {
  return worker_for_cwd_host(dir, NULL);
}

/* 侧栏/状态栏用：后台里有几个还在跑 */
static int32_t bg_running(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_wk_n; i++) {
    if (!s_wk[i].fg && s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) && s_wk[i].streaming) n++;
  }
  return n;
}

/* 这个会话在后台跑着呢（点它不该打断） */
static bool_t worker_busy_session(const char* path) {
  worker_t* w = worker_find(path);
  return (w != NULL && pi_is_alive(w->pi) && w->streaming) ? TRUE : FALSE;
}

/* 会话的三种状态（枚举在 session_route.h，纯逻辑有单元测试）。
   以前到处拿 pi_is_alive() 当“在跑”，于是“只是点开过”也被说成在跑
   （用户原话：“我明明只是打开过，凭什么说它还在跑”）——这是那次交互重做的根因。
   见 docs/ixd/phase1-context.md + phase9-implementation-map.md §9.1。 */
/* 前台这一轮真的有事：除了 agent_start 之后的 streaming，还包括刚发出去、
   agent_start 还没回来的等待期（run_started_ms / chat.waiting）。 */
static bool_t fg_turn_active(void) {
  return session_turn_active(a.streaming, a.chat.waiting, a.run_started_ms > 0);
}

/* 注意前台那个 pi 不在后台 worker 数组里，得单独查 a.pi，否则“当前打开的会话”会被读成没开。 */
static session_state_t session_state_host(const char* path, const char* host_id) {
  worker_t* w = NULL;
  if (path == NULL) return SS_IDLE;
  if (a.pi != NULL && host_same_id(a.session_host, host_id) && a.session_path != NULL &&
      a.session_path[0] != '\0' && path_same(a.session_path, path))
    return session_state_classify(pi_is_alive(a.pi), fg_turn_active());
  w = worker_find_host(path, host_id);
  if (w == NULL) return SS_IDLE;
  return session_state_classify(TRUE, w->streaming);
}

static session_state_t session_state(const char* path) {
  return session_state_host(path, NULL);
}

static const char* session_state_word(session_state_t st) {
  switch (st) {
    case SS_BUSY:
      return TR("running");
    case SS_OPEN:
      return TR("opened");
    default:
      return TR("not open");
  }
}

/* 状态点：实心=进程在，空心圈=没进程。颜色只当加强，形状本身已经分得开（红绿色觉弱者读得出）。 */
static const char* session_dot_mark(session_state_t st) {
  static int32_t has = -1;
  if (has < 0) has = fonts_text_covers("\xe2\x97\x8f") ? 1 : 0; /* ● */
  if (!has) return st == SS_IDLE ? "o" : "*";
  return st == SS_IDLE ? "\xe2\x97\x8b" /* ○ */ : "\xe2\x97\x8f"; /* ● */
}

static const char* session_dot_style(session_state_t st) {
  switch (st) {
    case SS_BUSY:
      return "dot_busy"; /* 绿 #5FB27A：设各指示灯——绿=在跑 */
    case SS_OPEN:
      return "dot_open"; /* 黄 #D9A05B：开着待命 */
    default:
      return "dot_idle"; /* 灰空心 #6E6E6E：没进程（不用红，红归破坏性专用） */
  }
}

/* 几个会话里：真在跑的几个 / 进程还活着的几个 */
static int32_t busy_count_all(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi) && s_wk[i].streaming) n++;
  }
  return n;
}

/* 直接改某个进程的绑定会话（复用进程 switch_session 之后要用） */
static void worker_set_session_here(worker_t* w, const char* path) {
  if (w == NULL) return;
  TKMEM_FREE(w->session_path);
  w->session_path = path == NULL ? NULL : xstrdup(path);
  a.sidebar_dirty = TRUE;
}

/* 目录里有没有这个会话文件；found 带出条目（标题可能为空：刚建的会话
   第一条消息还没落盘，要等下一次扫描才有标题） */
static bool_t catalog_find_session_host(const char* path, const char* host_id,
                                        session_info_t** found) {
  int32_t i, j;
  if (path == NULL) return FALSE;
  if (found != NULL) *found = NULL;
  for (i = 0; i < a.catalog.n; i++) {
    project_t* pr = a.catalog.v[i];
    for (j = 0; j < pr->n; j++) {
      if (pr->items[j] != NULL && path_same(pr->items[j]->path, path) &&
          host_same_id(pr->items[j]->host_id, host_id)) {
        if (found != NULL) *found = pr->items[j];
        return TRUE;
      }
    }
  }
  return FALSE;
}

static bool_t catalog_find_session(const char* path, session_info_t** found) {
  int32_t i, j;
  if (path == NULL) return FALSE;
  if (found != NULL) *found = NULL;
  for (i = 0; i < a.catalog.n; i++) {
    project_t* pr = a.catalog.v[i];
    for (j = 0; j < pr->n; j++) {
      if (pr->items[j] != NULL && path_same(pr->items[j]->path, path)) {
        if (found != NULL) *found = pr->items[j];
        return TRUE;
      }
    }
  }
  return FALSE;
}

/* 会话路径对应的远端主机名（NULL/空 = 本机）。先看正在运行的进程，再查 catalog。 */
static const char* session_host_of_path(const char* path) {
  int32_t i;
  session_info_t* s = NULL;
  if (path == NULL || path[0] == '\0') return NULL;
  if (a.session_path != NULL && a.session_host != NULL && a.session_host[0] != '\0' &&
      path_same(a.session_path, path))
    return a.session_host;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].session_path != NULL && path_same(s_wk[i].session_path, path))
      return (s_wk[i].host_id != NULL && s_wk[i].host_id[0] != '\0') ? s_wk[i].host_id : NULL;
  }
  if (catalog_find_session(path, &s) && s != NULL && s->host_id != NULL && s->host_id[0] != '\0')
    return s->host_id;
  return NULL;
}

static session_state_t session_state_auto(const char* path) {
  return session_state_host(path, session_host_of_path(path));
}

/* ==================== 远程会话目录异步刷新 ====================
 * 拉取远端 list_sessions 是网络操作，绝不能放在界面线程里同步做；
 * 后台线程拉取完只产生一份远端 catalog 缓存，主线程定时合并并刷新侧栏。 */
typedef struct _remote_cat_job_t {
  remote_host_t* hosts;
  int32_t n;
} remote_cat_job_t;

static tk_thread_t* s_rcat_thread = NULL;
static tk_mutex_t* s_rcat_lock = NULL;
static bool_t s_rcat_scanning = FALSE;
static bool_t s_rcat_pending = FALSE;
static bool_t s_rcat_new_ready = FALSE;
static catalog_t s_rcat_new;
static catalog_t s_rcat_cache;
static bool_t s_rcat_cache_valid = FALSE;

static void catalog_copy_project_into(catalog_t* dst, const project_t* sp) {
  project_t* dp;
  bool_t existed;
  int32_t j;
  if (dst == NULL || sp == NULL) return;
  existed = catalog_find_project_host(dst, sp->dir, sp->host_id) != NULL ? TRUE : FALSE;
  dp = catalog_add_project_host(dst, sp->dir, sp->host_id);
  if (dp == NULL) return;
  if (!existed) dp->added = FALSE; /* 远端缓存带回来的项目不算用户手动添加（除非本来就在） */
  for (j = 0; j < sp->n; j++) {
    const session_info_t* ss = sp->items[j];
    if (ss == NULL) continue;
    catalog_add_remote_session(dp, ss->path, ss->id, ss->cwd, ss->title, ss->mtime_ms);
  }
}

static void catalog_merge_remote_cache(catalog_t* c) {
  int32_t i, j, total = 0;
  if (c == NULL) return;
  if (s_rcat_cache_valid) {
    for (i = 0; i < s_rcat_cache.n; i++) {
      catalog_copy_project_into(c, s_rcat_cache.v[i]);
    }
  }
  for (i = 0; i < c->n; i++) {
    for (j = 0; j < c->v[i]->n; j++) total++;
  }
  c->total = total;
}

static void remote_catalog_cache_drop_host(const char* host_name) {
  catalog_t nc;
  int32_t i;
  if (host_name == NULL || host_name[0] == '\0' || !s_rcat_cache_valid) return;
  catalog_init(&nc);
  for (i = 0; i < s_rcat_cache.n; i++) {
    project_t* p = s_rcat_cache.v[i];
    if (p != NULL && p->host_id != NULL && tk_str_eq(p->host_id, host_name)) continue;
    catalog_copy_project_into(&nc, p);
  }
  catalog_free(&s_rcat_cache);
  s_rcat_cache = nc;
}

/* 远端删除/撤销后先同步更新本地远端缓存，侧栏立刻变化；随后再异步拉服务端真值。 */
static void remote_catalog_cache_forget_session(const char* path) {
  catalog_t nc;
  int32_t i, j;
  if (path == NULL || !s_rcat_cache_valid) return;
  catalog_init(&nc);
  for (i = 0; i < s_rcat_cache.n; i++) {
    project_t* sp = s_rcat_cache.v[i];
    project_t* dp = NULL;
    if (sp == NULL) continue;
    for (j = 0; j < sp->n; j++) {
      session_info_t* ss = sp->items[j];
      if (ss == NULL || ss->path == NULL || path_same(ss->path, path)) continue;
      if (dp == NULL) {
        dp = catalog_add_project_host(&nc, sp->dir, sp->host_id);
        if (dp == NULL) break;
        dp->added = FALSE;
      }
      catalog_add_remote_session(dp, ss->path, ss->id, ss->cwd, ss->title, ss->mtime_ms);
    }
  }
  catalog_free(&s_rcat_cache);
  s_rcat_cache = nc;
  s_rcat_cache_valid = TRUE;
}

static void remote_cat_job_free(remote_cat_job_t* job) {
  int32_t i;
  if (job == NULL) return;
  for (i = 0; i < job->n; i++) {
    TKMEM_FREE(job->hosts[i].name);
    TKMEM_FREE(job->hosts[i].host);
    TKMEM_FREE(job->hosts[i].token);
  }
  TKMEM_FREE(job->hosts);
  TKMEM_FREE(job);
}

static void* remote_cat_worker(void* args) {
  remote_cat_job_t* job = (remote_cat_job_t*)args;
  catalog_t tmp;
  int32_t i;
  catalog_init(&tmp);
  for (i = 0; i < job->n; i++) {
    remote_merge_catalog_host(&tmp, &job->hosts[i]);
  }
  if (s_rcat_lock != NULL) tk_mutex_lock(s_rcat_lock);
  catalog_free(&s_rcat_new);
  s_rcat_new = tmp;
  s_rcat_new_ready = TRUE;
  if (s_rcat_lock != NULL) tk_mutex_unlock(s_rcat_lock);
  remote_cat_job_free(job);
  return NULL;
}

static void remote_catalog_refresh_async(void) {
  int32_t i, n;
  remote_cat_job_t* job;
  if (s_rcat_lock == NULL) s_rcat_lock = tk_mutex_create();
  if (s_rcat_scanning) {
    s_rcat_pending = TRUE;
    return;
  }
  if (s_rcat_thread != NULL) {
    tk_thread_join(s_rcat_thread);
    tk_thread_destroy(s_rcat_thread);
    s_rcat_thread = NULL;
  }
  n = remote_hosts_count();
  if (n <= 0) {
    bool_t had = s_rcat_cache_valid && s_rcat_cache.n > 0;
    catalog_free(&s_rcat_cache);
    catalog_init(&s_rcat_cache);
    s_rcat_cache_valid = TRUE;
    s_rcat_pending = FALSE;
    if (had) catalog_rescan();
    return;
  }
  job = (remote_cat_job_t*)TKMEM_ZALLOC(remote_cat_job_t);
  if (job == NULL) return;
  job->n = n;
  job->hosts = (remote_host_t*)TKMEM_ZALLOCN(remote_host_t, n);
  if (job->hosts == NULL) {
    TKMEM_FREE(job);
    return;
  }
  for (i = 0; i < n; i++) {
    const remote_host_t* h = remote_host_at(i);
    if (h == NULL) continue;
    job->hosts[i].name = xstrdup(h->name == NULL ? "" : h->name);
    job->hosts[i].host = xstrdup(h->host == NULL ? "" : h->host);
    job->hosts[i].port = h->port;
    job->hosts[i].token = xstrdup(h->token == NULL ? "" : h->token);
  }
  s_rcat_scanning = TRUE;
  s_rcat_pending = FALSE;
  s_rcat_thread = tk_thread_create(remote_cat_worker, job);
  if (s_rcat_thread == NULL || tk_thread_start(s_rcat_thread) != RET_OK) {
    if (s_rcat_thread != NULL) tk_thread_destroy(s_rcat_thread);
    s_rcat_thread = NULL;
    s_rcat_scanning = FALSE;
    remote_cat_job_free(job);
  }
}

static uint64_t s_rcat_soon_at = 0;
static bool_t s_rcat_soon_want = FALSE;
/* 远端新建/发现会话后稍后刷一次远端目录（限流 1.5s，避免 get_state/消息事件高频回包反复连；
   限流窗口内的请求不丢，标记待办，由 remote_catalog_tick 在窗口结束后补刷一次）。 */
static void remote_catalog_refresh_soon(void) {
  uint64_t now = get_time_ms64();
  s_rcat_soon_want = TRUE;
  if (now < s_rcat_soon_at) return;
  s_rcat_soon_at = now + 1500;
  s_rcat_soon_want = FALSE;
  remote_catalog_refresh_async();
}

static ret_t remote_catalog_tick(const timer_info_t* timer) {
  bool_t got = FALSE;
  (void)timer;
  if (s_rcat_new_ready) {
    catalog_t tmp;
    if (s_rcat_lock != NULL) tk_mutex_lock(s_rcat_lock);
    tmp = s_rcat_new;
    catalog_init(&s_rcat_new);
    s_rcat_new_ready = FALSE;
    if (s_rcat_lock != NULL) tk_mutex_unlock(s_rcat_lock);
    if (s_rcat_thread != NULL) {
      tk_thread_join(s_rcat_thread);
      tk_thread_destroy(s_rcat_thread);
      s_rcat_thread = NULL;
    }
    s_rcat_scanning = FALSE;
    catalog_free(&s_rcat_cache);
    s_rcat_cache = tmp;
    s_rcat_cache_valid = TRUE;
    got = TRUE;
  }
  if (got) catalog_rescan();
  if (s_rcat_pending && !s_rcat_scanning) {
    s_rcat_pending = FALSE;
    remote_catalog_refresh_async();
  }
  if (s_rcat_soon_want && !s_rcat_scanning) {
    uint64_t now = get_time_ms64();
    if (now >= s_rcat_soon_at) {
      s_rcat_soon_want = FALSE;
      s_rcat_soon_at = now + 1500;
      remote_catalog_refresh_async();
    }
  }
  return RET_REPEAT;
}

static void remote_catalog_shutdown(void) {
  if (s_rcat_thread != NULL) {
    tk_thread_join(s_rcat_thread);
    tk_thread_destroy(s_rcat_thread);
    s_rcat_thread = NULL;
  }
  s_rcat_scanning = FALSE;
  s_rcat_pending = FALSE;
  catalog_free(&s_rcat_new);
  catalog_free(&s_rcat_cache);
  s_rcat_cache_valid = FALSE;
  s_rcat_new_ready = FALSE;
  if (s_rcat_lock != NULL) {
    tk_mutex_destroy(s_rcat_lock);
    s_rcat_lock = NULL;
  }
}

/* ==================== 项目文件夹折叠状态 ====================
 * 折叠状态单独记录在 app 级表里（按 host + 目录，持久化到 sidebar-collapsed.json），
 * 不再依赖每次 catalog_rescan/catalog_scan 重建出来的临时 project_t.collapsed；
 * 这样任何刷新（远端目录刷新、删除/停止/撤销后的重扫、重启）都不会把所有文件夹展开。 */
#define MAX_PROJ_COLLAPSE 512
typedef struct _proj_collapse_t {
  char* dir;
  char* host;
} proj_collapse_t;
static proj_collapse_t s_proj_collapse[MAX_PROJ_COLLAPSE];
static int32_t s_proj_collapse_n = 0;
static bool_t s_proj_collapse_loaded = FALSE;

static int32_t proj_collapse_find(const char* dir, const char* host) {
  int32_t i;
  if (dir == NULL) return -1;
  for (i = 0; i < s_proj_collapse_n; i++) {
    if (s_proj_collapse[i].dir != NULL && host_same_id(s_proj_collapse[i].host, host) &&
        path_same(s_proj_collapse[i].dir, dir))
      return i;
  }
  return -1;
}

static void proj_collapse_save(void) {
  char* base = app_state_dir();
  char* path = NULL;
  cJSON* arr;
  char* text;
  int32_t i;
  if (base == NULL) return;
  path = path_join(base, "sidebar-collapsed.json");
  TKMEM_FREE(base);
  if (path == NULL) return;
  arr = cJSON_CreateArray();
  if (arr == NULL) {
    TKMEM_FREE(path);
    return;
  }
  for (i = 0; i < s_proj_collapse_n; i++) {
    cJSON* it = cJSON_CreateObject();
    if (it == NULL) continue;
    cJSON_AddStringToObject(it, "dir", s_proj_collapse[i].dir == NULL ? "" : s_proj_collapse[i].dir);
    cJSON_AddStringToObject(it, "host",
                            s_proj_collapse[i].host == NULL ? "" : s_proj_collapse[i].host);
    cJSON_AddItemToArray(arr, it);
  }
  text = cJSON_PrintUnformatted(arr);
  cJSON_Delete(arr);
  if (text != NULL) {
    char* parent = path_parent(path);
    if (parent != NULL) {
      path_ensure_dir(parent);
      TKMEM_FREE(parent);
    }
    write_file_all(path, text, strlen(text));
    cJSON_free(text);
  }
  TKMEM_FREE(path);
}

static void proj_collapse_load(void) {
  char* base;
  char* path;
  char* text;
  cJSON* root;
  if (s_proj_collapse_loaded) return;
  s_proj_collapse_loaded = TRUE;
  base = app_state_dir();
  if (base == NULL) return;
  path = path_join(base, "sidebar-collapsed.json");
  TKMEM_FREE(base);
  if (path == NULL) return;
  text = read_file_all(path, NULL);
  TKMEM_FREE(path);
  if (text == NULL) return;
  root = cJSON_Parse(text);
  TKMEM_FREE(text);
  if (root == NULL) return;
  {
    cJSON* arr = cJSON_IsArray(root) ? root : cJSON_GetObjectItemCaseSensitive(root, "projects");
    if (cJSON_IsArray(arr)) {
      cJSON* it = NULL;
      cJSON_ArrayForEach(it, arr) {
        cJSON* dv;
        cJSON* hv;
        const char* dir;
        const char* host;
        if (s_proj_collapse_n >= MAX_PROJ_COLLAPSE || !cJSON_IsObject(it)) continue;
        dv = cJSON_GetObjectItemCaseSensitive(it, "dir");
        hv = cJSON_GetObjectItemCaseSensitive(it, "host");
        dir = cJSON_IsString(dv) ? dv->valuestring : NULL;
        host = cJSON_IsString(hv) ? hv->valuestring : NULL;
        if (dir == NULL || dir[0] == '\0') continue;
        if (proj_collapse_find(dir, host) >= 0) continue;
        s_proj_collapse[s_proj_collapse_n].dir = xstrdup(dir);
        s_proj_collapse[s_proj_collapse_n].host =
            (host != NULL && host[0] != '\0') ? xstrdup(host) : NULL;
        s_proj_collapse_n++;
      }
    }
  }
  cJSON_Delete(root);
}

static bool_t project_is_collapsed(const project_t* p) {
  if (p == NULL || p->dir == NULL) return FALSE;
  if (!s_proj_collapse_loaded) proj_collapse_load();
  return proj_collapse_find(p->dir, p->host_id) >= 0 ? TRUE : FALSE;
}

static void project_toggle_collapsed(project_t* p) {
  bool_t next;
  int32_t idx;
  if (p == NULL || p->dir == NULL) return;
  if (!s_proj_collapse_loaded) proj_collapse_load();
  next = project_is_collapsed(p) ? FALSE : TRUE;
  idx = proj_collapse_find(p->dir, p->host_id);
  if (next) {
    if (idx < 0 && s_proj_collapse_n < MAX_PROJ_COLLAPSE) {
      s_proj_collapse[s_proj_collapse_n].dir = xstrdup(p->dir);
      s_proj_collapse[s_proj_collapse_n].host =
          (p->host_id != NULL && p->host_id[0] != '\0') ? xstrdup(p->host_id) : NULL;
      s_proj_collapse_n++;
    }
  } else if (idx >= 0) {
    int32_t i;
    TKMEM_FREE(s_proj_collapse[idx].dir);
    TKMEM_FREE(s_proj_collapse[idx].host);
    for (i = idx; i + 1 < s_proj_collapse_n; i++) s_proj_collapse[i] = s_proj_collapse[i + 1];
    s_proj_collapse_n--;
    memset(&s_proj_collapse[s_proj_collapse_n], 0, sizeof(s_proj_collapse[0]));
  }
  p->collapsed = next;
  proj_collapse_save();
}

/* pi 刚新建的会话文件在磁盘扫描里还没有 → 侧栏里看不到也就点不回去，补扫一次 */
static uint64_t s_enscan_at = 0;
static uint64_t s_encheck_at = 0;

/* 这个路径是不是某个远端会话（前台或后台进程）的会话文件：
 * 远端新会话的文件要等第一条消息才落盘，没落盘前本地 catalog 永远查不到，
 * 不能每 3 秒全量 catalog_rescan（会把用户刚点的折叠状态/滚动位置冲掉），等远端缓存刷新即可。 */
static bool_t session_path_is_remote(const char* path) {
  int32_t i;
  if (path == NULL) return FALSE;
  if (a.session_host != NULL && a.session_host[0] != '\0' && a.session_path != NULL &&
      path_same(a.session_path, path))
    return TRUE;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].host_id != NULL && s_wk[i].host_id[0] != '\0' && s_wk[i].session_path != NULL &&
        path_same(s_wk[i].session_path, path))
      return TRUE;
  }
  return FALSE;
}

static void catalog_ensure_session(const char* path) {
  uint64_t now = get_time_ms64();
  session_info_t* got = NULL;
  bool_t have = catalog_find_session(path, &got);
  bool_t need_title = have && (got == NULL || got->title == NULL || got->title[0] == '\0');
  if (path == NULL || (have && !need_title)) return;
  if (!have && session_path_is_remote(path)) return; /* 远端会话等 list_sessions 缓存合并 */
  if (need_title && !a.streaming && bg_running() == 0) return; /* 没在跑就别一直扫盘 */
  if (now < s_encheck_at) return; /* 检查也限流：一秒最多一次 */
  s_encheck_at = now + 1000;
  if (now < s_enscan_at) return; /* 全量扫描不便宜，最多 3 秒补一次 */
  s_enscan_at = now + 3000;
  log_debug("piGui: 侧栏里这个会话还不对（没有行/没标题），重新扫描目录\n");
  catalog_rescan();
}

/* 界面状态变了就同步回前台进程（会话文件、跑没跑） */
static void worker_fg_sync(void) {
  worker_t* w = fg_worker();
  bool_t active;
  if (w == NULL) return;
  /* 刚发出消息、agent_start 还没回来时 fg_turn_active() 也是真：
     这样降后台后不会被当成空闲进程回收掉，也不会显示成“已打开” */
  active = fg_turn_active();
  if (w->streaming != active) {
    /* 跑没跑变了就得重画侧栏：状态点（运行中/已打开）不能等到下次有别的原因才更新 */
    w->streaming = active;
    a.sidebar_dirty = TRUE;
  } else {
    w->streaming = active;
  }
  if ((a.session_path == NULL && w->session_path != NULL) ||
      (a.session_path != NULL && w->session_path == NULL) ||
      (a.session_path != NULL && w->session_path != NULL && !tk_str_eq(a.session_path, w->session_path))) {
    TKMEM_FREE(w->session_path);
    w->session_path = a.session_path == NULL ? NULL : xstrdup(a.session_path);
    a.sidebar_dirty = TRUE; /* 侧栏「当前/运行中」标记要重画 */
  }
  w->queue_count = a.queue_count;
  if (!host_same_id(a.session_host, w->host_id)) {
    TKMEM_FREE(w->host_id);
    w->host_id = (a.session_host != NULL && a.session_host[0] != '\0') ? xstrdup(a.session_host) : NULL;
    a.sidebar_dirty = TRUE;
  }
}

/* 关掉一个进程。槽位就地清空（不搬动）：pi_start 里存的回调 ctx 是指向本数组的指针，
 * 搬动会让那个指针悬空。 */
static void worker_close(worker_t* w) {
  if (w == NULL) return;
  if (w->fg) {
    w->fg = FALSE;
    if (a.pi == w->pi) a.pi = NULL;
  }
  if (w->pi != NULL) {
    if (s_q_owner == w->pi) queue_undo_clear();
    /* 这个进程名下的待答提问先标成已取消：否则槽位里留着悬空 pi 指针，
       之后点卡片会把应答发给已释放的进程 */
    q_cancel_for_pi(w->pi);
    pi_stop(w->pi);
    pi_destroy(w->pi);
    w->pi = NULL;
  }
  TKMEM_FREE(w->cwd);
  TKMEM_FREE(w->session_path);
  TKMEM_FREE(w->host_id);
  w->cwd = NULL;
  w->session_path = NULL;
  w->host_id = NULL;
  w->streaming = FALSE;
}

static int32_t worker_alive_count(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi != NULL && pi_is_alive(s_wk[i].pi)) n++;
  }
  return n;
}

/* 腾一个槽出来：先捡空槽；没有就收掉一个空闲的后台进程（正在跑的不收），再没有就失败 */
static worker_t* worker_slot(const char* cwd, const char* session_path, const char* host_id) {
  int32_t i;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi == NULL) break;
    /* 死掉的后台进程直接回收，别占着槽位 */
    if (!s_wk[i].fg && !pi_is_alive(s_wk[i].pi)) {
      worker_close(s_wk + i);
      break;
    }
  }
  if (i >= s_wk_n && s_wk_n < WORKER_MAX) i = s_wk_n++;
  if (i >= s_wk_n) {
    /* 满了：回收一个后台进程。正在跑的一个都不能关（那就是打断用户说的"别打断"），
       空闲的（哪怕进程还活着）关掉不丢任何东西 */
    int32_t j;
    for (j = 0; j < s_wk_n; j++) {
      if (s_wk[j].fg || s_wk[j].pi == NULL) continue;
      if (s_wk[j].streaming) continue;
      log_debug("piGui: 进程位满了，回收空闲的后台会话 %s\n",
                s_wk[j].session_path == NULL ? "?" : dir_basename(s_wk[j].session_path));
      worker_close(s_wk + j);
      break;
    }
    for (i = 0; i < s_wk_n; i++) {
      if (s_wk[i].pi == NULL) break;
    }
  }
  if (i >= s_wk_n) return NULL;
  {
    worker_t* w = s_wk + i;
    w->pi = pi_create();
    w->cwd = cwd == NULL ? NULL : xstrdup(cwd);
    w->session_path = session_path == NULL ? NULL : xstrdup(session_path);
    w->host_id = (host_id != NULL && host_id[0] != '\0') ? xstrdup(host_id) : NULL;
    w->fg = FALSE;
    w->streaming = FALSE;
    w->queue_count = 0;
    return w;
  }
}

/* 起进程：绑会话文件用 --session，这样不用发 switch_session（也就不会打断别的会话） */
static bool_t worker_launch(worker_t* w, char** err) {
  char* args = NULL;
  bool_t ok;
  if (w == NULL || w->pi == NULL) return FALSE;
  if (w->host_id != NULL) {
    ok = pi_start_remote(w->pi, w->host_id, w->cwd, w->session_path, on_record, w, err);
  } else {
    if (w->session_path != NULL) args = xstrdupf("--session \"%s\"", w->session_path);
    ok = pi_start(w->pi, w->cwd, args, on_record, w, err);
    TKMEM_FREE(args);
  }
  if (ok) {
    TKMEM_FREE(a.cwd);
    a.cwd = w->cwd == NULL ? NULL : xstrdup(w->cwd);
  }
  return ok;
}

/* 后台会话的显示名：优先用侧栏目录里的标题，没有就用会话文件名 */
static const char* bg_session_label(worker_t* w) {
  session_info_t* got = NULL;
  static char buf[160];
  if (w == NULL) return "?";
  if (catalog_find_session_host(w->session_path, w->host_id, &got) && got != NULL &&
      got->title != NULL &&
      got->title[0] != '\0') {
    one_line(buf, sizeof(buf), got->title);
    return buf;
  }
  if (w->session_path == NULL) return TR("New session");
  tk_strncpy(buf, dir_basename(w->session_path), sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';
  return buf;
}

/* 后台进程的记录：只更新它自己的运行状态，界面（转录是前台的）一概不动 */
static void on_record_bg(worker_t* w, cJSON* rec) {
  const char* type = jstr(rec, "type");
  bool_t dirty = FALSE;
  bool_t was_streaming = w->streaming;
  if (type == NULL) return;
  log_debug("piGui: 后台记录 %s 会话=%s\n", type,
            w->session_path == NULL ? "?" : dir_basename(w->session_path));
  /* 排队消息属于具体进程：后台会话收到队列变化/回执时也要维护这份状态，
     但界面上的排队条只在它重新回到前台时才显示（见 queue_bar_update）。 */
  if (tk_str_eq(type, "queue_update")) {
    cJSON* steering = JGET(rec, "steering");
    cJSON* follow = JGET(rec, "followUp");
    w->queue_count = (cJSON_IsArray(steering) ? cJSON_GetArraySize(steering) : 0) +
                     (cJSON_IsArray(follow) ? cJSON_GetArraySize(follow) : 0);
    if (w->pi == s_q_owner) queue_undo_on_queue_update(rec);
    return;
  }
  if (tk_str_eq(type, "extension_ui_request")) {
    cJSON* t = cJSON_GetObjectItemCaseSensitive(rec, "title");
    char buf[320];
    tk_snprintf(buf, sizeof(buf), TR("(background session %s) %s"), w->session_path == NULL ? "?" : dir_basename(w->session_path),
                (t != NULL && cJSON_IsString(t)) ? t->valuestring : TR("Extension request"));
    if (t != NULL) cJSON_DeleteItemFromObjectCaseSensitive(rec, "title");
    cJSON_AddStringToObject(rec, "title", buf);
    show_ext_ui(w->pi, rec);
    return;
  }
  if (tk_str_eq(type, "agent_start")) {
    if (w->pi == s_q_owner && s_q_armed && !s_q_clear_pending) queue_undo_clear();
    w->streaming = TRUE;
    if (w->host_id != NULL && w->host_id[0] != '\0') remote_catalog_refresh_soon();
  } else if (tk_str_eq(type, "agent_settled")) {
    if (w->pi == s_q_owner && s_q_armed && !s_q_clear_pending) queue_undo_clear();
    if (w->host_id != NULL && w->host_id[0] != '\0') remote_catalog_refresh_soon();
    if (w->streaming) {
      char tip[300];
      tk_snprintf(tip, sizeof(tip), TR("Background session finished: %s"), bg_session_label(w));
      /* 不用 dialog_toast：后台完成很频繁，弹窗会触发整套窗口动画/离屏快照，
         前台正在长流式输出时可能把主线程拖进昂贵的整窗重绘；用状态栏闪一下。 */
      state_flash(tip);
    }
    w->streaming = FALSE;
  } else if (tk_str_eq(type, "__process_exit")) {
    if (w->pi == s_q_owner &&
        (s_q_armed || s_q_sent_pending || s_q_clear_pending || s_q_promote_pending ||
         s_q_interrupt_pending))
      queue_undo_clear();
    if (w->streaming) {
      char tip[300];
      tk_snprintf(tip, sizeof(tip), TR("Background session process exited: %s"), bg_session_label(w));
      state_flash(tip);
    }
    w->streaming = FALSE;
    dirty = TRUE; /* 退出了状态点要从“已打开”变回“未打开” */
    q_cancel_for_pi(w->pi);
    log_debug("piGui: 后台 pi 退出 会话=%s\n", w->session_path == NULL ? "?" : w->session_path);
  } else if (tk_str_eq(type, "response")) {
    const char* command = jstr(rec, "command");
    if (command != NULL && tk_str_eq(command, "get_state")) {
      cJSON* data = JGET(rec, "data");
      if (data != NULL) {
        const char* file = jstr(data, "sessionFile");
        if (file != NULL && w->session_path == NULL) {
          w->session_path = xstrdup(file);
          dirty = TRUE;
        }
        if (file != NULL && w->host_id != NULL && w->host_id[0] != '\0')
          remote_catalog_refresh_soon();
        /* 新建的会话文件刚出生时磁盘上还没有，侧栏就看不到这一行（也就点不回去）；
           这里反复检查，函数自己限流（3 秒最多一次全量重扫） */
        catalog_ensure_session(w->session_path);
        w->streaming = jbool(data, "isStreaming");
      }
    } else if (command != NULL && w->pi == s_q_owner) {
      if (tk_str_eq(command, "abort")) {
        if (s_q_interrupt_pending) queue_undo_finish_interrupt();
      } else if (tk_str_eq(command, "prompt") || tk_str_eq(command, "follow_up") ||
                 tk_str_eq(command, "steer")) {
        cJSON* data = JGET(rec, "data");
        queue_undo_on_disposition(data == NULL ? NULL : jstr(data, "disposition"));
      } else if (tk_str_eq(command, "clear_queue")) {
        if (s_q_promote_pending) queue_undo_finish_promote();
        else if (s_q_clear_pending) queue_undo_restore_then_clear();
        else queue_undo_clear();
      }
    }
  }
  /* 流式过程中每条 message_update 都会走到这里：只有状态/会话真变了才重建侧栏，
     否则后台一说话侧栏就每 30ms 重建一次，正好在点击时把行销毁 → 点击丢失 */
  if (w->streaming != was_streaming) dirty = TRUE;
  if (dirty) a.sidebar_dirty = TRUE;
}

/* 后台进程也要读管道，不然它的输出堆在管道里、事件全卡住 */
static void pump_bg_processes(void) {
  int32_t i;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].fg || s_wk[i].pi == NULL) continue;
    pi_pump(s_wk[i].pi, 60);
  }
}

/* 前台降后台（不打断它）。降之前把界面上的会话文件/运行状态记到它身上，
   否则之后再点这个会话认不出是这个进程，会再起一个绑同一份会话文件的进程 */
static void worker_demote(void) {
  worker_t* w = fg_worker();
  if (w == NULL) return;
  worker_fg_sync();
  w->fg = FALSE;
}

/* 某个后台进程升前台：界面换成显示它，转录按它的历史重建 */
static void worker_promote(worker_t* w) {
  worker_t* old = fg_worker();
  if (w == NULL || w->pi == NULL || !pi_is_alive(w->pi) || old == w) return;
  worker_fg_sync(); /* 降之前把旧前台的会话/运行状态记到它自己身上 */
  if (old != NULL) old->fg = FALSE;
  w->fg = TRUE;
  a.pi = w->pi;
  TKMEM_FREE(a.cwd);
  a.cwd = w->cwd == NULL ? NULL : xstrdup(w->cwd);
  TKMEM_FREE(a.session_path);
  a.session_path = w->session_path == NULL ? NULL : xstrdup(w->session_path);
  TKMEM_FREE(a.session_host);
  a.session_host = w->host_id == NULL ? NULL : xstrdup(w->host_id);
  a.streaming = w->streaming;
  a.queue_count = w->queue_count;
  a.hint_new_session = FALSE; /* 切到一个已有的会话，不该带“新会话”提示 */
  /* 头部会话名跟着接回的目标走；否则从后台接回时会继续显示上一个会话的标题（
     后续 get_state 的 file_changed 又因为 session_path 已对齐而不会纠正它）。 */
  TKMEM_FREE(a.session_name);
  a.session_name = NULL;
  {
    session_info_t* info = NULL;
    if (catalog_find_session_host(w->session_path, w->host_id, &info) && info != NULL &&
        info->title != NULL && info->title[0] != '\0')
      a.session_name = xstrdup(info->title);
  }
  tr_clear(&(a.tr));
  a.cur_assistant = NULL;
  chat_rebuild(&(a.chat));
  set_state(w->streaming ? TR("· working") : TR("· ready"));
  update_header();
  queue_undo_foreground_changed();
  log_debug("piGui: 切到后台进程 会话=%s 还在跑=%d\n", a.session_path == NULL ? "?" : a.session_path,
            (int)a.streaming);
  cmd_get_messages();
  cmd_get_state();
  cmd_get_models();
  cmd_get_stats();
  cmd_get_commands();
  mark_sidebar_dirty(); /* 别在侧栏行的点击事件里当场重建行 */
}


/* ------------------------------------------------------------ 回复末尾 Fork
 * 每条已完成的 LLM 回复末尾有 Fork 按钮：以该轮用户提问为分叉点，让 pi 新建一个
 * 分叉会话（原会话不动），返回被分叉的那句提问并放进输入框，改完/直接发送就能走
 * 另一条对话方向。RPC 的 fork 只接受“可 fork 的用户消息 entryId”，所以先
 * get_fork_messages 取列表，再按“从末尾数第几个用户消息”对上这一轮。 */
static bool_t s_fork_wait_msgs = FALSE;
static bool_t s_fork_note_pending = FALSE;
static char* s_fork_user_text = NULL;
static char* s_fork_name_pending = NULL;
static int32_t s_fork_users_after = 0;

static bool_t fork_text_eq(const char* a, const char* b) {
  size_t la, lb;
  if (a == NULL || b == NULL) return a == b;
  while (*a == ' ' || *a == '\t' || *a == '\r' || *a == '\n') a++;
  while (*b == ' ' || *b == '\t' || *b == '\r' || *b == '\n') b++;
  la = strlen(a);
  lb = strlen(b);
  while (la > 0 && (a[la - 1] == ' ' || a[la - 1] == '\t' || a[la - 1] == '\r' || a[la - 1] == '\n')) la--;
  while (lb > 0 && (b[lb - 1] == ' ' || b[lb - 1] == '\t' || b[lb - 1] == '\r' || b[lb - 1] == '\n')) lb--;
  return la == lb && (la == 0 || memcmp(a, b, la) == 0);
}

static void on_chat_fork(item_t* assistant_it) {
  int32_t i;
  int32_t idx = -1;
  int32_t ui = -1;
  int32_t users_after = 0;
  item_t* user = NULL;
  if (assistant_it == NULL) return;
  if (s_fork_wait_msgs) return; /* 上一次点 Fork 还在等 pi 回话，别连着发 */
  if (a.pi == NULL || !pi_is_alive(a.pi)) {
    add_system_item(TR("pi is not running; cannot fork"));
    return;
  }
  if (a.streaming) {
    add_system_item(TR("Wait until the current turn finishes before forking"));
    return;
  }
  for (i = 0; i < a.tr.n; i++) {
    if (a.tr.v[i] == assistant_it) {
      idx = i;
      break;
    }
  }
  if (idx < 0) return;
  /* 点在回复 R 末尾的 Fork = 从 R 之后分叉（新会话要保留到 R 为止）。
   * pi 的 fork 只能“在某条用户消息之前”分叉，所以取 R 之后的那条用户消息 U：
   * fork before U 正好留下到 R 为止的历史。R 已经是最后一条回复（后面没有用户消息）时
   * 用 clone（复制当前活动分支）。 */
  for (i = idx + 1; i < a.tr.n; i++) {
    if (a.tr.v[i] != NULL && a.tr.v[i]->type == IT_USER) {
      ui = i;
      user = a.tr.v[i];
      break;
    }
  }
  if (user == NULL) {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd == NULL) return;
    cJSON_AddStringToObject(cmd, "type", "clone");
    log_debug("piGui: 请求分叉（最后一条回复 → clone）\n");
    pi_send(a.pi, cmd, "clone");
    return;
  }
  for (i = ui + 1; i < a.tr.n; i++) {
    if (a.tr.v[i] != NULL && a.tr.v[i]->type == IT_USER) users_after++;
  }
  TKMEM_FREE(s_fork_user_text);
  s_fork_user_text = xstrdup(sb_str(&user->text));
  s_fork_users_after = users_after;
  s_fork_wait_msgs = TRUE;
  log_debug("piGui: 请求分叉（下一条用户消息之后还有 %d 条用户消息）\n", (int)users_after);
  pi_send_simple(a.pi, "get_fork_messages");
}

static void fork_handle_messages(cJSON* data) {
  cJSON* msgs = data == NULL ? NULL : JGET(data, "messages");
  int32_t n = cJSON_IsArray(msgs) ? cJSON_GetArraySize(msgs) : 0;
  int32_t want = n - 1 - s_fork_users_after;
  int32_t chosen = -1;
  int32_t i;
  const char* entry_id = NULL;
  if (!s_fork_wait_msgs) return;
  s_fork_wait_msgs = FALSE;
  if (n <= 0) {
    add_system_item(TR("Cannot fork here"));
    return;
  }
  if (want >= 0 && want < n) {
    cJSON* m = cJSON_GetArrayItem(msgs, want);
    if (fork_text_eq(jstr(m, "text"), s_fork_user_text)) chosen = want;
  }
  if (chosen < 0) {
    /* 文本对不上（换行/附件拼法不同）：从预期位置往两边找同样的文字 */
    int32_t from = (want >= 0 && want < n) ? want : n - 1;
    for (i = from; i >= 0; i--) {
      cJSON* m = cJSON_GetArrayItem(msgs, i);
      if (fork_text_eq(jstr(m, "text"), s_fork_user_text)) {
        chosen = i;
        break;
      }
    }
    for (i = from + 1; chosen < 0 && i < n; i++) {
      cJSON* m = cJSON_GetArrayItem(msgs, i);
      if (fork_text_eq(jstr(m, "text"), s_fork_user_text)) {
        chosen = i;
        break;
      }
    }
  }
  if (chosen < 0 && want >= 0 && want < n) chosen = want; /* 至少按位置兜底 */
  if (chosen < 0) {
    add_system_item(TR("Cannot fork here"));
    return;
  }
  entry_id = jstr(cJSON_GetArrayItem(msgs, chosen), "entryId");
  if (entry_id == NULL || *entry_id == '\0') {
    add_system_item(TR("Cannot fork here"));
    return;
  }
  {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd == NULL) return;
    cJSON_AddStringToObject(cmd, "type", "fork");
    cJSON_AddStringToObject(cmd, "entryId", entry_id);
    pi_send(a.pi, cmd, "fork");
  }
}

static void fork_handle_response(cJSON* data) {
  bool_t cancelled = data != NULL && jbool(data, "cancelled");
  const char* text = data == NULL ? NULL : jstr(data, "text");
  if (cancelled) {
    add_system_item(TR("Fork cancelled by an extension"));
    return;
  }
  /* 分叉出来的新会话命名成 fork_<原会话名>（原会话名优先取显示名/本地标题） */
  {
    const char* base = a.session_name;
    session_info_t* s = NULL;
    if ((base == NULL || *base == '\0') && a.session_path != NULL &&
        catalog_find_session_host(a.session_path, a.session_host, &s) && s != NULL)
      base = s->title;
    if (base == NULL || *base == '\0') base = "session";
    {
      char* fname = xstrdupf("fork_%s", base);
      if (fname != NULL) {
        cJSON* cmd = cJSON_CreateObject();
        if (cmd != NULL) {
          cJSON_AddStringToObject(cmd, "type", "set_session_name");
          cJSON_AddStringToObject(cmd, "name", fname);
          pi_send(a.pi, cmd, "rename");
        }
        TKMEM_FREE(a.session_name);
        a.session_name = xstrdup(fname);
        TKMEM_FREE(s_fork_name_pending);
        s_fork_name_pending = xstrdup(fname);
        update_header();
        TKMEM_FREE(fname);
      }
    }
  }
  /* pi 已经把活动会话切成新的分叉文件了：旧转录先清掉，再重新拉历史和状态 */
  queue_undo_clear();
  a.hint_new_session = FALSE;
  TKMEM_FREE(a.session_path);
  a.session_path = NULL;
  tr_clear(&(a.tr));
  a.cur_assistant = NULL;
  chat_rebuild(&(a.chat));
  (void)text; /* RPC fork 返回的是“被分叉那条用户消息”的文本；这里是从回复之后分叉，不往输入框塞 */
  if (a.input != NULL) widget_set_focused(a.input, TRUE);
  s_fork_note_pending = TRUE;
  cmd_get_messages();
  cmd_get_state();
  cmd_get_models();
  cmd_get_stats();
  cmd_get_commands();
  a.sidebar_dirty = TRUE;
}

static void on_record(void* ctx, cJSON* rec) {
  worker_t* w = (worker_t*)ctx;
  const char* type = jstr(rec, "type");
  if (type == NULL) return;
  /* 后台进程的记录：不碰界面，只更新它自己的状态 */
  if (w != NULL && !w->fg) {
    on_record_bg(w, rec);
    return;
  }
  log_debug("piGui: +%lldms 记录 %s %s\n", (long long)(now_ms() - s_app_started_ms), type,
            (type != NULL && tk_str_eq(type, "extension_ui_request"))
                ? (jstr(rec, "method") == NULL ? "?" : jstr(rec, "method"))
                : "");

  if (tk_str_eq(type, "response")) {
    const char* command = jstr(rec, "command");

    bool_t ok = jbool(rec, "success");
    cJSON* data = JGET(rec, "data");
    if (!ok) {
      const char* err = jstr(rec, "error");
      if (command != NULL && tk_str_eq(command, "clear_queue") && s_q_promote_pending) {
        queue_undo_finish_promote(); /* 清队列失败也照样中断当前任务并重发 */
      }
      if (command != NULL && tk_str_eq(command, "abort") && s_q_interrupt_pending) {
        queue_undo_finish_interrupt();
      }
      if (command != NULL && tk_str_eq(command, "get_entries")) {
        /* 老版本 pi / 远程旧 agent 不认识 get_entries：静默退回 get_messages */
        cmd_get_messages_legacy();
        return;
      }
      if (err != NULL) add_system_item(err);
      if (command != NULL) {
        if (tk_str_eq(command, "set_model")) {
          cmd_get_state();
        } else if (tk_str_eq(command, "switch_session") || tk_str_eq(command, "new_session")) {
          /* 切换失败时 open_session 已经乐观地改过当前会话；必须按 pi 的真实状态拉回来，
             否则界面以为自己已经在这个会话上，再点同一行会被“本来就在看”直接忽略 */
          if (err == NULL) add_system_item(TR("Failed to start the session process"));
          cmd_get_state();
          cmd_get_messages();
        }
      }
      return;
    }
    if (command == NULL) return;

    if (tk_str_eq(command, "get_state")) {
      cJSON* model = JGET(data, "model");

      const char* level = jstr(data, "thinkingLevel");
      const char* file = jstr(data, "sessionFile");
      const char* name = jstr(data, "sessionName");
      bool_t streaming = jbool(data, "isStreaming");
      if (model != NULL) apply_model(model);
      if (level != NULL) {
        TKMEM_FREE(a.thinking_level);
        a.thinking_level = xstrdup(level);
        update_thinking_button();
      }
      {
        bool_t file_changed =
            (file != NULL && (a.session_path == NULL || !path_same(a.session_path, file))) ? TRUE : FALSE;
        if (file != NULL) {
          TKMEM_FREE(a.session_path);
          a.session_path = xstrdup(file);
          if (a.session_host != NULL && a.session_host[0] != '\0')
            remote_catalog_refresh_soon();
          catalog_ensure_session(a.session_path);
          if (s_fork_name_pending != NULL) {
            session_info_t* fs = NULL;
            if (catalog_find_session_host(a.session_path, a.session_host, &fs) && fs != NULL) {
              TKMEM_FREE(fs->title);
              fs->title = xstrdup(s_fork_name_pending);
            }
            TKMEM_FREE(s_fork_name_pending);
            a.sidebar_dirty = TRUE;
          }
        }
        if (name != NULL) {
          TKMEM_FREE(a.session_name);
          a.session_name = xstrdup(name);
        } else if (file_changed) {
          /* pi 没给 sessionName（普通旧会话）：按真实会话文件重新对齐标题，
             避免切换失败回滚后头部还显示着刚才那个没切过去的会话名 */
          session_info_t* fs = NULL;
          TKMEM_FREE(a.session_name);
          a.session_name = NULL;
          if (catalog_find_session_host(a.session_path, a.session_host, &fs) && fs != NULL &&
              fs->title != NULL && fs->title[0] != '\0')
            a.session_name = xstrdup(fs->title);
        }
      }
      a.streaming = streaming;
      if (!streaming) {
        a.run_started_ms = 0;
        chat_tick_live(&(a.chat), FALSE, 0, 0);
      }
      worker_fg_sync();
      a.state_ready = TRUE;
      set_state(streaming ? TR("· working") : TR("· ready"));
      update_header();
    } else if (tk_str_eq(command, "get_available_models")) {
      cJSON* models = JGET(data, "models");
      cJSON* m = NULL;
      models_free();
      if (cJSON_IsArray(models)) {
        cJSON_ArrayForEach(m, models) {
          if (a.n_models >= MAX_MODELS) break;
          {
            const char* provider = jstr(m, "provider");
            const char* id = jstr(m, "id");
            model_entry_t* e = &(a.models[a.n_models++]);
            e->provider = xstrdup(provider == NULL ? "?" : provider);
            e->id = xstrdup(id == NULL ? "?" : id);
            e->label = xstrdupf("%s/%s", e->provider, e->id);
            e->reasoning = jbool(m, "reasoning");
          }
        }
      }
      update_model_button();
      if (a.n_models == 0) prompt_no_models_dialog();
      cmd_get_state();
    } else if (tk_str_eq(command, "get_available_thinking_levels")) {
      cJSON* levels = JGET(data, "levels");
      cJSON* v = NULL;
      levels_free();
      if (cJSON_IsArray(levels)) {
        cJSON_ArrayForEach(v, levels) {
          if (a.n_levels >= MAX_LEVELS) break;
          if (cJSON_IsString(v)) a.levels[a.n_levels++] = xstrdup(v->valuestring);
        }
      }
      update_thinking_button();
    } else if (tk_str_eq(command, "get_session_stats")) {
      cJSON* ctx = JGET(data, "contextUsage");
      cJSON* tokens = JGET(data, "tokens");
      sb_t s;
      sb_init(&s);
      if (cJSON_IsObject(ctx)) {
        double used = jnum(ctx, "tokens", 0);
        double win = jnum(ctx, "contextWindow", 0);
        double pct = jnum(ctx, "percent", 0);
        if (win > 0) sb_appendf(&s, TR("context %.0f%% (%.0fk/%.0fk)"), pct, used / 1000.0, win / 1000.0);
      }
      if (cJSON_IsObject(tokens)) {
        double total = jnum(tokens, "total", 0);
        if (s.len > 0) sb_append(&s, "  ");
        sb_appendf(&s, TR("total %.0fk"), total / 1000.0);
      }
      TKMEM_FREE(a.usage_text);
      a.usage_text = xstrdup(sb_str(&s));
      sb_free(&s);
      update_header();
    } else if (tk_str_eq(command, "get_commands")) {
      cJSON* cmds = JGET(data, "commands");
      a.n_commands = cJSON_IsArray(cmds) ? cJSON_GetArraySize(cmds) : 0;
      update_header();
    } else if (tk_str_eq(command, "get_entries")) {
      cJSON* entries = data == NULL ? NULL : JGET(data, "entries");
      cJSON* msgs = NULL;
      if (cJSON_IsArray(entries)) {
        msgs = messages_from_entries(entries, data == NULL ? NULL : jstr(data, "leafId"));
      }
      if (msgs != NULL) {
        log_debug("piGui: get_entries 还原完整历史 %d 条\n", cJSON_GetArraySize(msgs));
        load_messages(msgs);
        cJSON_Delete(msgs);
        if (s_fork_note_pending) {
          s_fork_note_pending = FALSE;
          add_system_item(TR("Forked into a new session."));
        }
      } else {
        cmd_get_messages_legacy();
      }
    } else if (tk_str_eq(command, "get_messages")) {
      load_messages(JGET(data, "messages"));
      if (s_fork_note_pending) {
        s_fork_note_pending = FALSE;
        add_system_item(TR("Forked into a new session."));
      }
    } else if (tk_str_eq(command, "get_fork_messages")) {
      fork_handle_messages(data);
    } else if (tk_str_eq(command, "fork") || tk_str_eq(command, "clone")) {
      fork_handle_response(data);
    } else if (tk_str_eq(command, "clear_queue")) {
      if (s_q_promote_pending) queue_undo_finish_promote();
      else if (s_q_clear_pending) queue_undo_restore_then_clear();
      else queue_undo_clear();
    } else if (tk_str_eq(command, "switch_session") || tk_str_eq(command, "new_session")) {
      queue_undo_clear();
      if (data != NULL && jbool(data, "cancelled")) add_system_item(TR("Session switch cancelled by an extension"));
      cmd_get_messages();
      cmd_get_state();
      cmd_get_models();
      cmd_get_stats();
      cmd_get_commands();
    } else if (tk_str_eq(command, "set_model")) {
      cJSON* m = data == NULL ? NULL : JGET(data, "model");
      if (m != NULL) {
        apply_model(m);
      } else if (data != NULL && (jstr(data, "id") != NULL || jstr(data, "provider") != NULL)) {
        apply_model(data);
      }
      cmd_get_state();
      cmd_get_thinking_levels();
    } else if (tk_str_eq(command, "prompt") || tk_str_eq(command, "follow_up")) {
      /* 消息正文由事件流负责显示。disposition 是 pi 自己说的：started=已经开跑，
         queued=确实在跑、排着队，handled=被扩展命令/输入处理器直接吃掉了（不起新轮）。
         只在 pi 说 queued 时提醒一句（这句文案是真的“当前这轮结束后自动开始”，不是本地猜的）。 */
      const char* disp = data == NULL ? NULL : jstr(data, "disposition");
      bool_t was_steer = s_q_steer;
      if (a.session_host != NULL && a.session_host[0] != '\0') remote_catalog_refresh_soon();
      queue_undo_on_disposition(disp);
      if (disp != NULL && tk_str_eq(disp, "queued")) {
        add_system_item(was_steer ? TR("Steering: starts before the next model call")
                                  : TR("Queued: starts after the current turn"));
      } else if (disp != NULL && tk_str_eq(disp, "handled")) {
        /* 扩展命令（如 /pick）当场处理完，不会来 agent_start/agent_settled：
           把发送时亮起的“等回复”行收掉，否则会一直转下去 */
        a.streaming = FALSE;
        a.run_started_ms = 0;
        chat_tick_live(&(a.chat), FALSE, 0, 0);
        worker_fg_sync();
        set_state(TR("· ready"));
      }
    } else if (tk_str_eq(command, "abort")) {
      a.streaming = FALSE;
      a.run_started_ms = 0;
      chat_tick_live(&(a.chat), FALSE, 0, 0);
      worker_fg_sync();
      set_state(TR("· ready"));
      if (s_q_interrupt_pending && s_q_owner == a.pi) queue_undo_finish_interrupt();
    }
    return;
  }

  if (tk_str_eq(type, "extension_ui_request")) {
    show_ext_ui(a.pi, rec);
    return;
  }

  if (tk_str_eq(type, "__process_exit")) {
    char buf[128];
    if (s_q_armed && !s_q_clear_pending) queue_undo_clear();
    tk_snprintf(buf, sizeof(buf), TR("pi exited (code %d)"), (int)jnum(rec, "exitCode", 0));
    add_system_item(buf);
    q_cancel_for_pi(a.pi);
    a.streaming = FALSE;
    a.run_started_ms = 0;
    chat_tick_live(&(a.chat), FALSE, 0, 0);
    worker_fg_sync();
    set_state(TR("· disconnected"));
    return;
  }

  /* 会话事件 */
  if (tk_str_eq(type, "agent_start")) {
    /* 新一轮开始：之前排队的那条要么已开始执行、要么已经不在队列里，撤回机会作废 */
    if (a.session_host != NULL && a.session_host[0] != '\0') remote_catalog_refresh_soon();
    queue_undo_clear();
    a.streaming = TRUE;
    worker_fg_sync();
    if (a.run_started_ms <= 0) a.run_started_ms = now_ms();
    set_state(TR("· working"));
    chat_tick_live(&(a.chat), TRUE, a.run_started_ms, 0);
  } else if (tk_str_eq(type, "agent_settled")) {
    item_t* th = tr_last(&(a.tr), IT_THINKING);
    if (a.session_host != NULL && a.session_host[0] != '\0') remote_catalog_refresh_soon();
    if (s_q_armed && !s_q_clear_pending) queue_undo_clear();
    a.streaming = FALSE;
    a.run_started_ms = 0;
    worker_fg_sync();
    if (a.cur_assistant != NULL) {
      a.cur_assistant->settled = TRUE;
      a.cur_assistant->status = ST_DONE;
      a.cur_assistant->dirty = TRUE;
      a.cur_assistant = NULL;
    }
    if (th != NULL && !th->settled) {
      th->settled = TRUE;
      th->status = ST_DONE;
      th->end_ms = now_ms();
      th->dirty = TRUE;
    }
    chat_tick_live(&(a.chat), FALSE, 0, 0);
    set_state(jbool(rec, "aborted") ? TR("· stopped") : TR("· ready"));
    cmd_get_stats();
  } else if (tk_str_eq(type, "message_start")) {
    if (a.session_host != NULL && a.session_host[0] != '\0') remote_catalog_refresh_soon();
    {
      char* raw = cJSON_PrintUnformatted(rec);
      log_debug("piGui: message_start 原始 %.400s\n", NZ(raw));
      TKMEM_FREE(raw);
    }
    on_message_start(rec);
  } else if (tk_str_eq(type, "message_update")) {
    on_message_update(rec);
  } else if (tk_str_eq(type, "message_end")) {
    on_message_end(rec);
  } else if (tk_str_eq(type, "tool_execution_start")) {
    const char* id = jstr(rec, "toolCallId");
    const char* name = jstr(rec, "toolName");
    item_t* tool = ensure_tool_item(id, name);
    if (tool != NULL) on_tool_start(tool, name, JGET(rec, "args"), now_ms());
  } else if (tk_str_eq(type, "tool_execution_update")) {
    cJSON* partial = JGET(rec, "partialResult");
    item_t* tool = tr_find(&(a.tr), jstr(rec, "toolCallId"));
    if (tool != NULL && partial != NULL) {
      sb_t txt;
      sb_init(&txt);
      content_to_text(JGET(partial, "content"), &txt);
      if (txt.len > 0) sb_set(&(tool->result), sb_str(&txt));
      sb_free(&txt);
      tool->dirty = TRUE;
      mark_chat_dirty();
    }
  } else if (tk_str_eq(type, "tool_execution_end")) {
    item_t* tool = tr_find(&(a.tr), jstr(rec, "toolCallId"));
    if (tool != NULL)
      on_tool_end(tool, JGET(rec, "result"), jbool(rec, "isError"), jnum(rec, "durationMs", 0));
  } else if (tk_str_eq(type, "queue_update")) {
    cJSON* steering = JGET(rec, "steering");
    cJSON* follow = JGET(rec, "followUp");
    a.queue_count = (cJSON_IsArray(steering) ? cJSON_GetArraySize(steering) : 0) +
                    (cJSON_IsArray(follow) ? cJSON_GetArraySize(follow) : 0);
    queue_undo_on_queue_update(rec);
    update_header();
  } else if (tk_str_eq(type, "compaction_start")) {
    add_system_item(TR("Compacting context…"));
  } else if (tk_str_eq(type, "compaction_end")) {
    cJSON* result = JGET(rec, "result");
    char buf[160];
    if (jbool(rec, "aborted")) {
      tk_snprintf(buf, sizeof(buf), "%s", TR("Compaction cancelled"));
    } else if (result != NULL) {
      tk_snprintf(buf, sizeof(buf), TR("Compacted context: %dk -> about %dk"),
                  (int)(jnum(result, "tokensBefore", 0) / 1000.0),
                  (int)(jnum(result, "estimatedTokensAfter", 0) / 1000.0));
    } else {
      const char* err = jstr(rec, "errorMessage");
      tk_snprintf(buf, sizeof(buf), TR("Compaction failed: %s"), err == NULL ? TR("unknown error") : err);
    }
    add_system_item(buf);
    cmd_get_stats();
  } else if (tk_str_eq(type, "auto_retry_start")) {
    char buf[200];
    tk_snprintf(buf, sizeof(buf), TR("Auto retry %d/%d: %s"), (int)jnum(rec, "attempt", 0),
                (int)jnum(rec, "maxAttempts", 0), jstr(rec, "errorMessage"));
    add_system_item(buf);
  } else if (tk_str_eq(type, "auto_retry_end")) {
    add_system_item(jbool(rec, "success") ? TR("Retry succeeded") : TR("Retry failed"));
  } else if (tk_str_eq(type, "session_info_changed")) {
    const char* name = jstr(rec, "name");
    TKMEM_FREE(a.session_name);
    a.session_name = (name == NULL) ? NULL : xstrdup(name);
    update_header();
  } else if (tk_str_eq(type, "thinking_level_changed")) {
    const char* level = jstr(rec, "level");
    if (level != NULL) {
      TKMEM_FREE(a.thinking_level);
      a.thinking_level = xstrdup(level);
      update_thinking_button();
    }
  } else if (tk_str_eq(type, "extension_error")) {
    char buf[300];
    tk_snprintf(buf, sizeof(buf), TR("Extension error: %s"), jstr(rec, "error"));
    add_system_item(buf);
  } else if (tk_str_eq(type, "turn_start") || tk_str_eq(type, "turn_end") ||
             tk_str_eq(type, "agent_end") || tk_str_eq(type, "entry_appended")) {
    /* 暂不单独显示 */
  }
}

/* ------------------------------------------------------------ 扩展 UI */

static widget_t* top_dialog(const char* name) {
  return widget_lookup(window_manager(), name, FALSE);
}

static ret_t on_close_dialog(void* ctx, event_t* e) {
  widget_t* btn = WIDGET(e->target);
  widget_t* dlg = widget_get_window(btn);
  (void)ctx;
  if (dlg != NULL) window_close(dlg);
  return RET_OK;
}

static void set_dialog_text(widget_t* dlg, const char* name, const char* text) {
  widget_t* w = widget_lookup(dlg, name, TRUE);
  if (w != NULL) widget_set_text_utf8(w, text == NULL ? "" : text);
}

#define MAX_STATUS 8
typedef struct _status_entry {
  char key[64];
  char text[220];
} status_entry_t;
static status_entry_t s_status[MAX_STATUS];

static void update_side_foot(void) {
  sb_t s;
  int32_t i;

  if (a.lb_side_foot == NULL) return;
  sb_init(&s);
  for (i = 0; i < MAX_STATUS; i++) {
    if (s_status[i].key[0] == '\0') continue;
    if (s.len > 0) sb_append(&s, "  ·  ");
    sb_append(&s, s_status[i].text);
  }
  {
    /* 有会话在跑就一直带上这个提示（扩展的 setStatus 会占脚注，不能把它挤掉）。
       用 busy_count_all() 而不是 bg_running()：前台在跑的也算，否则脚注会说“没人在跑”。 */
    int32_t n_bg = busy_count_all();
    char bg[128] = "";
    if (n_bg > 0) {
      tk_snprintf(bg, sizeof(bg), "  ·  ");
      tk_snprintf(bg + strlen(bg), sizeof(bg) - strlen(bg), TR("%d sessions running"), n_bg);
    }
    if (s.len > 0) {
      sb_append(&s, bg);
      widget_set_text_utf8(a.lb_side_foot, sb_str(&s));
    } else {
      char foot[200];
      tk_snprintf(foot, sizeof(foot), TR("%d projects · %d sessions%s"), (int)a.catalog.n,
                  (int)a.catalog.total, bg);
      widget_set_text_utf8(a.lb_side_foot, foot);
    }
  }
  sb_free(&s);
}

static void status_set(const char* key, const char* text) {
  int32_t i;

  if (key == NULL) key = "ext";
  for (i = 0; i < MAX_STATUS; i++) {
    if (s_status[i].key[0] != '\0' && tk_str_eq(s_status[i].key, key)) {
      if (text == NULL || *text == '\0') {
        s_status[i].key[0] = '\0';
        s_status[i].text[0] = '\0';
      } else {
        tk_strncpy(s_status[i].text, text, sizeof(s_status[i].text) - 1);
      }
      update_side_foot();
      return;
    }
  }
  if (text != NULL && *text != '\0') {
    for (i = 0; i < MAX_STATUS; i++) {
      if (s_status[i].key[0] == '\0') {
        tk_strncpy(s_status[i].key, key, sizeof(s_status[i].key) - 1);
        tk_strncpy(s_status[i].text, text, sizeof(s_status[i].text) - 1);
        break;
      }
    }
  }
  update_side_foot();
}

static void show_ext_ui(pi_t* pi, cJSON* rec) {
  const char* method = jstr(rec, "method");
  const char* id = jstr(rec, "id");
  const char* title = jstr(rec, "title");
  const char* message;

  if (method == NULL) return;

  if (tk_str_eq(method, "notify")) {
    const char* kind = jstr(rec, "notifyType");
    const char* msg = jstr(rec, "message");
    if (msg != NULL) {
      if (kind != NULL && tk_str_eq(kind, "error"))
        add_system_item(msg);
      else if (kind != NULL && tk_str_eq(kind, "warning"))
        add_system_item(msg);
      else
        add_system_item(msg);
    }
    return;
  }
  if (tk_str_eq(method, "setStatus")) {
    const char* key = jstr(rec, "statusKey");
    const char* text = jstr(rec, "statusText");
    status_set(key == NULL ? "ext" : key, text);
    return;
  }
  if (tk_str_eq(method, "set_editor_text") || tk_str_eq(method, "setEditorText")) {
    const char* text = jstr(rec, "text");
    if (a.input != NULL) {
      widget_set_text_utf8(a.input, text == NULL ? "" : text);
      widget_set_focused(a.input, TRUE);
    }
    return;
  }
  if (tk_str_eq(method, "setTitle")) {
    const char* text = jstr(rec, "title");
    if (a.win != NULL && text != NULL) widget_set_text_utf8(a.win, text);
    return;
  }
  if (tk_str_eq(method, "setWidget")) {
    cJSON* lines = JGET(rec, "widgetLines");
    if (cJSON_IsArray(lines)) {
      sb_t s;
      cJSON* line = NULL;
      sb_init(&s);
      cJSON_ArrayForEach(line, lines) {
        if (cJSON_IsString(line)) {
          if (s.len > 0) sb_append_char(&s, '\n');
          sb_append(&s, line->valuestring);
        }
      }
      if (s.len > 0) {
        item_t* it = add_item(IT_SYSTEM, NULL);
        if (it != NULL) {
          sb_set(&(it->text), sb_str(&s));
          it->settled = TRUE;
        }
      }
      sb_free(&s);
    }
    return;
  }

  /* 需要应答的（select/confirm/input/editor）：不弹窗，往聊天区发一张提问卡片。
     选项点 chip；自由输入走底部输入框的回车（见 send_current_text / q_try_answer_text）。 */
  if (id == NULL) return;

  if (tk_str_eq(method, "confirm")) {
    message = jstr(rec, "message");
    q_ask(pi, id, "confirm", title == NULL ? TR("Confirm") : title, message, NULL);
    return;
  }

  if (tk_str_eq(method, "input") || tk_str_eq(method, "editor")) {
    bool_t is_editor = tk_str_eq(method, "editor");
    const char* prefill = jstr(rec, is_editor ? "prefill" : "placeholder");
    q_ask(pi, id, is_editor ? "editor" : "input",
          title == NULL ? TR("Question") : title, prefill, NULL);
    return;
  }

  if (tk_str_eq(method, "select")) {
    cJSON* options = JGET(rec, "options");
    char* json = NULL;
    int32_t n = cJSON_IsArray(options) ? cJSON_GetArraySize(options) : 0;
    if (n > 0) json = cJSON_PrintUnformatted(options);
    if (n == 0 || json == NULL) {
      TKMEM_FREE(json);
      respond_value_to(pi, id, NULL);
      return;
    }
    q_ask(pi, id, "select", title == NULL ? TR("Choose") : title, NULL, json);
    TKMEM_FREE(json);
  }
}

/* ------------------------------------------------------------ 会话与进程 */

static void refresh_sidebar_now(void);

static bool_t start_process_host(const char* dir, const char* host_id) {
  char* err = NULL;
  worker_t* w;
  worker_t* old = fg_worker();
  if (dir == NULL) return FALSE;
  /* 前台正在跑就别杀，转后台继续；闲着才收掉，免得攒一堆进程 */
  if (old != NULL) {
    if (old->streaming || a.streaming)
      worker_demote();
    else
      worker_close(old);
  }
  w = worker_slot(dir, NULL, host_id);
  if (w == NULL) {
    app_logf("步骤：启动 pi 失败：进程位已满（%d 个）", (int)worker_alive_count());
    add_system_item_f(TR("Already %d sessions running; stop one before starting another"), (int)worker_alive_count());
    return FALSE;
  }
  if (worker_launch(w, &err)) {
    install_bar_hide();
    w->fg = TRUE;
    a.pi = w->pi;
    queue_bar_update();
    if (host_id == NULL || host_id[0] == '\0') {
      TKMEM_FREE(a.last_dir);
      a.last_dir = xstrdup(dir);
    }
    TKMEM_FREE(a.session_path);
    a.session_path = NULL;
    TKMEM_FREE(a.session_host);
    a.session_host = (host_id != NULL && host_id[0] != '\0') ? xstrdup(host_id) : NULL;
    tr_clear(&(a.tr));
    a.cur_assistant = NULL;
    a.streaming = FALSE;
    a.queue_count = 0;
    chat_rebuild(&(a.chat));
    add_system_item_f(TR("Started pi in %s"), dir_basename(dir));
    set_state(TR("· starting"));
    update_header();
    composer_take_over();
    cmd_get_state();
    cmd_get_models();
    cmd_get_commands();
    cmd_get_stats();
    cmd_get_messages();
    return TRUE;
  }
  worker_close(w);
  set_state(TR("· start failed"));
  app_logf("步骤：在 %s 启动 pi 失败：%s", dir, err == NULL ? "未知原因" : err);
  add_system_item(err == NULL ? TR("Failed to start pi") : err);
  if (!installer_pi_installed()) {
    install_bar_show(dir);
  }
  TKMEM_FREE(err);
  return FALSE;
}

static bool_t start_process(const char* dir) {
  return start_process_host(dir, NULL);
}

/* 点会话：**绝不打断正在跑的**。
 * 已有该会话的进程 → 切过去看（那边继续跑）；前台进程闲着 → 复用它的进程 switch_session；
 * 前台正忙 → 前台转后台，另起一个进程绑到这个会话文件。 */
static void open_session(session_info_t* s) {
  worker_t* w;
  worker_t* fg;
  session_route_input_t ri;
  session_route_t route;
  if (s == NULL || s->path == NULL) return;
  a.side_focus_row = TRUE; /* 人主动切会话才滚到那一行（刷新时别老自动滚，见 refresh_sidebar_now） */
  a.hint_new_session = FALSE; /* 这是打开已有会话，不该带“新会话”提示 */
  log_debug("piGui: 打开会话 path=%s cwd=%s host=%s\n", s->path, s->cwd == NULL ? "?" : s->cwd,
            s->host_id == NULL ? "local" : s->host_id);
  worker_fg_sync();

  w = worker_find_host(s->path, s->host_id);
  fg = fg_worker();
  memset(&ri, 0, sizeof(ri));
  ri.has_target = TRUE;
  ri.target_is_fg = (w != NULL && w->fg) ? TRUE : FALSE;
  ri.target_has_bg_alive = (w != NULL && !w->fg) ? TRUE : FALSE;
  ri.fg_exists = fg != NULL ? TRUE : FALSE;
  ri.fg_alive = (fg != NULL && pi_is_alive(fg->pi)) ? TRUE : FALSE;
  ri.fg_busy = (fg_turn_active() || (fg != NULL && fg->streaming)) ? TRUE : FALSE;
  ri.fg_same_project = (host_same_id(s->host_id, a.session_host) && s->cwd != NULL &&
                        a.cwd != NULL && path_same(a.cwd, s->cwd))
                           ? TRUE
                           : FALSE;
  route = session_route_decide(&ri);
  if (route == SESSION_ROUTE_IGNORE || route == SESSION_ROUTE_NOOP) return;
  if (route == SESSION_ROUTE_PROMOTE) {
    if (w != NULL) worker_promote(w);
    return;
  }

  if (route == SESSION_ROUTE_REUSE_SWITCH && fg != NULL) {
    /* 前台空闲、同一个项目：复用它的进程（没有东西在跑，不会打断什么） */
    queue_undo_clear(); /* 同一个进程换成另一个会话，旧会话的排队撤回状态不能带过去 */
    cJSON* cmd = cJSON_CreateObject();
    if (cmd == NULL) return;
    char* id = NULL;
    cJSON_AddStringToObject(cmd, "type", "switch_session");
    cJSON_AddStringToObject(cmd, "sessionPath", s->path);
    id = pi_send(a.pi, cmd, "switch");
    if (id == NULL) {
      add_system_item(TR("Failed to start the session process"));
      return;
    }
    TKMEM_FREE(id);
    TKMEM_FREE(a.session_path);
    a.session_path = xstrdup(s->path);
    TKMEM_FREE(a.session_host);
    a.session_host = (s->host_id != NULL && s->host_id[0] != '\0') ? xstrdup(s->host_id) : NULL;
    worker_set_session_here(fg, s->path);
    TKMEM_FREE(a.session_name);
    a.session_name = s->title == NULL ? NULL : xstrdup(s->title);
    update_header();
    set_state(TR("· opening session…"));
    mark_sidebar_dirty();
    return;
  }

  if (route == SESSION_ROUTE_START_SWITCH && s->host_id != NULL && s->host_id[0] != '\0') {
    /* 远程会话没有活着的本地进程：直接起远程进程绑定会话，不走本地 start_process */
    route = SESSION_ROUTE_SPAWN_BOUND;
  }

  if (route == SESSION_ROUTE_SPAWN_BOUND) {
    /* 前台正在跑（或跨项目）：转后台继续，另起进程绑目标会话 */
    char* err = NULL;
    worker_t* nw;
    log_debug("piGui: 前台还在跑/跨项目 → 转后台（不打断），另起进程绑 %s\n", s->path);
    worker_demote();
    w = worker_find_host(s->path, s->host_id);
    if (w != NULL && pi_is_alive(w->pi)) {
      /* 降下来之后才发现这个会话本来就有一个进程在跑：直接接回它，不再起第二个 */
      worker_promote(w);
      return;
    }
    nw = worker_slot(s->cwd == NULL ? a.cwd : s->cwd, s->path, s->host_id);
    if (nw != NULL && worker_launch(nw, &err)) {
      nw->fg = TRUE;
      a.pi = nw->pi;
      queue_bar_update();
      log_debug("piGui: 新进程已起（会话 %s），前台进程数=%d\n", s->path, (int)worker_alive_count());
      TKMEM_FREE(a.session_path);
      a.session_path = xstrdup(s->path);
      TKMEM_FREE(a.session_host);
      a.session_host = (s->host_id != NULL && s->host_id[0] != '\0') ? xstrdup(s->host_id) : NULL;
      TKMEM_FREE(a.session_name);
      a.session_name = s->title == NULL ? NULL : xstrdup(s->title);
      a.streaming = FALSE;
      a.queue_count = 0;
      tr_clear(&(a.tr));
      a.cur_assistant = NULL;
      chat_rebuild(&(a.chat));
      set_state(TR("· ready"));
      update_header();
      cmd_get_state();
      cmd_get_models();
      cmd_get_commands();
      cmd_get_stats();
      cmd_get_messages();
      mark_sidebar_dirty();
      TKMEM_FREE(err);
      return;
    }
    if (nw == NULL && err == NULL) {
      add_system_item(TR("Too many sessions running at once (max 10): stop one first"));
    } else {
      add_system_item(err == NULL ? TR("Failed to start the session process") : err);
    }
    TKMEM_FREE(err);
    if (nw != NULL) worker_close(nw);
    if (fg != NULL) worker_promote(fg); /* 起不来就把前台还回去 */
    return;
  }

  /* 没有活着的进程：不管是不是同一个项目，都要先起进程再切过去 */
  if (!pi_is_alive(a.pi) || (s->cwd != NULL && (a.cwd == NULL || !path_same(a.cwd, s->cwd)))) {
    const char* dir = (s->cwd != NULL && s->cwd[0] != '\0') ? s->cwd : a.cwd;
    if (dir == NULL || !start_process(dir)) return;
  }
  if (!pi_is_alive(a.pi)) return;
  {
    cJSON* cmd = cJSON_CreateObject();
    char* id = NULL;
    if (cmd == NULL) return;
    cJSON_AddStringToObject(cmd, "type", "switch_session");
    cJSON_AddStringToObject(cmd, "sessionPath", s->path);
    id = pi_send(a.pi, cmd, "switch");
    if (id == NULL) {
      add_system_item(TR("Failed to start the session process"));
      return;
    }
    TKMEM_FREE(id);
  }
  TKMEM_FREE(a.session_path);
  a.session_path = xstrdup(s->path);
  TKMEM_FREE(a.session_host);
  a.session_host = NULL;
  worker_fg_sync();
  TKMEM_FREE(a.session_name);
  a.session_name = s->title == NULL ? NULL : xstrdup(s->title);
  update_header();
  set_state(TR("· opening session…"));
  mark_sidebar_dirty();
}

/* 新建：前台正在跑时不打断它（转后台），另起一个进程开新会话 */
static void new_chat(void) {
  worker_t* fg = fg_worker();
  if (!pi_is_alive(a.pi)) {
    if (a.cwd == NULL) {
      add_system_item(TR("Pick a project folder first"));
      return;
    }
    if (!start_process_host(a.cwd, a.session_host)) return;
    return;
  }
  if (fg_turn_active() && fg != NULL) {
    char* err = NULL;
    worker_t* nw = worker_slot(fg->cwd, NULL, fg->host_id); /* pi 自己新建会话文件 */
    worker_demote();
    if (nw != NULL && worker_launch(nw, &err)) {
      nw->fg = TRUE;
      a.pi = nw->pi;
      queue_bar_update();
      a.streaming = FALSE;
      a.queue_count = 0;
      TKMEM_FREE(a.session_path);
      a.session_path = NULL;
      TKMEM_FREE(a.session_host);
      a.session_host = fg->host_id == NULL ? NULL : xstrdup(fg->host_id);
      TKMEM_FREE(a.session_name);
      a.session_name = NULL;
      tr_clear(&(a.tr));
      a.cur_assistant = NULL;
      chat_rebuild(&(a.chat));
      set_state(TR("· starting"));
      update_header();
      cmd_get_state();
      cmd_get_models();
      cmd_get_commands();
      cmd_get_stats();
      mark_sidebar_dirty();
      composer_take_over();
      TKMEM_FREE(err);
      return;
    }
    add_system_item(err == NULL ? TR("Failed to start the session process") : err);
    TKMEM_FREE(err);
    if (nw != NULL) worker_close(nw);
    worker_promote(fg);
    return;
  }
  queue_undo_clear(); /* 同一进程开新会话：旧会话的排队消息状态不能沿用 */
  if (!pi_send_simple(a.pi, "new_session")) {
    add_system_item(TR("Failed to start the session process"));
    return;
  }
  TKMEM_FREE(a.session_path);
  a.session_path = NULL;
  TKMEM_FREE(a.session_name);
  a.session_name = NULL;
  /* 上面发的是 new_session：pi 那边转录已经清空了，这边不跟着清就会把旧会话的内容
     接着显示在新会话里（看着像“点了没反应”）。 */
  tr_clear(&(a.tr));
  a.cur_assistant = NULL;
  chat_rebuild(&(a.chat));
  worker_fg_sync();
  cmd_get_state();
  update_header();
  composer_take_over();
}

/* 在指定文件夹下新建一个会话（侧栏项目行右边的「+」）。
 * 规则和别处一样：正在跑的那个进程不能被打断。
 * 1) 就是当前项目 → 在当前进程上发 new_session；
 * 2) 这个文件夹已经有活着的进程 → 先升前台，再在它上面 new_session；
 * 3) 还没有 → 起一个不绑会话文件的进程（pi 自己新建会话文件），前台照旧转后台继续跑。 */
static void new_chat_in_folder(const char* dir, const char* host_id) {
  worker_t* w;
  if (dir == NULL) return;
  catalog_add_project_host(&(a.catalog), dir, host_id); /* 手动添加的项目/刚打开的项目都要保证侧栏里有这一组 */
  a.sidebar_dirty = TRUE;
  if (a.cwd != NULL && host_same_id(a.session_host, host_id) && path_same(a.cwd, dir) &&
      pi_is_alive(a.pi)) {
    new_chat();
    return;
  }
  w = worker_for_cwd_host(dir, host_id);
  if (w != NULL) {
    worker_promote(w);
    new_chat();
    return;
  }
  start_process_host(dir, host_id);
}

/* 「打开」：弹一个系统“选文件夹”对话框，选了就在里面起 pi + 开新会话。
 * 左边竖栏只有这一个“开”的按钮（以前还有个「新建」，干的是一样的事，多了反而让人迷）。
 * 以前用 AWTK 的 file_chooser，但本项目没带 folder_chooser 这套界面资源：
 * window_open 失败，file_chooser_choose_folder 却仍然返 RET_OK + 空路径，
 * 于是点按钮什么反应都没（“新建”按下去不会报错也不会弹框）。现在走原生对话框。 */
static void pick_folder_and_open(void) {
  char* dir;
  log_debug("piGui: 弹系统「选文件夹」框（初始=%s）\n", a.last_dir == NULL ? "(无)" : a.last_dir);
  dir = platform_pick_folder(a.last_dir);
  if (dir == NULL) {
    log_debug("piGui: 没选文件夹（用户取消，或系统弹框失败）\n");
    return;
  }
  log_debug("piGui: 选了项目文件夹 %s\n", dir);
  catalog_add_project(&(a.catalog), dir);
  start_process(dir);
  refresh_sidebar_now();
  TKMEM_FREE(dir);
}

/* ------------------------------------------------------------ 侧栏 */

/* 行上的身份记在控件属性里（会话行 spath、项目行 pdir），点击时现查 catalog。
 * 不能再拿当初挂上去的 ctx（session_info_t* / project_t*）用：catalog_scan 是整表
 * free 再重扫的（sessions.c:371），删会话、停进程、撤销删除、每 3 秒的补扫都会触发它，
 * 之后老指针就是废的 —— 一点就崩（用户实测：删掉某个目录里 29 条之后列表还挂着那些行，
 * 再点其中一条直接崩）。 */
static const char* row_prop_path(widget_t* w, const char* prop) {
  widget_t* p = w;
  while (p != NULL) {
    const char* v = widget_get_prop_str(p, prop, NULL);
    if (v != NULL && *v != '\0') return v;
    p = p->parent;
  }
  return NULL;
}

static session_info_t* ev_session(event_t* e) {
  session_info_t* s = NULL;
  widget_t* w = e == NULL ? NULL : WIDGET(e->target);
  const char* host = row_prop_path(w, "shost");
  catalog_find_session_host(row_prop_path(w, "spath"), host, &s);
  return s;
}
static project_t* ev_project(event_t* e) {
  widget_t* w = e == NULL ? NULL : WIDGET(e->target);
  return catalog_find_project_host(&(a.catalog), row_prop_path(w, "pdir"),
                                   row_prop_path(w, "phost"));
}

static ret_t on_project_row_click(void* ctx, event_t* e) {
  project_t* p = ev_project(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (p == NULL) return RET_OK;
  project_toggle_collapsed(p);
  log_debug("piGui: 点了项目名 %s：折叠=%d\n", p->name, (int)p->collapsed);
  mark_sidebar_dirty(); /* 下一拍再重建，别在行点击事件里销毁正在派发的控件 */
  return RET_OK;
}

/* 项目行右边的「+」：在这个文件夹下新建一个会话。
 * 返回 RET_STOP 很关键：按下/抬起都落在子按钮身上，不挡住的话 list_item
 * 自己还会补发一次 EVT_CLICK，项目会顺手被折叠/展开。 */
static ret_t on_project_row_new(void* ctx, event_t* e) {
  project_t* p = ev_project(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (p == NULL) return RET_OK;
  log_debug("piGui: 项目行「+」：%s 下新建会话\n", p->dir == NULL ? "?" : p->dir);
  new_chat_in_folder(p->dir, p->host_id);
  return RET_STOP;
}

/* ==================== 右键删会话（可多选批量删） ====================
 * 这份 AWTK 里 SDL 的右键不是 pointer 事件，而是 EVT_CONTEXT_MENU
 * （main_loop_sdl.c 里右键抬起时发；widget_on_context_menu_children 会往下找到
 * 最里面那个控件，所以挂在行上的处理函数会收到，行自己返 RET_STOP 就不会再往上冒）。
 * 于是「右键会话行 → 小菜单」不用改 AWTK。
 *
 * 删不是真删：会话文件挪到
 *     %LOCALAPPDATA%\piGui\trash\<年月日-时分秒>\<项目名>\<文件名>
 * （见 sessions_delete_file），确认框里写着去哪儿找回；想真删只有 PIGUI_PURGE=1。
 * 正在跑的会话先停掉它那个 pi 进程再删（确认框里也说清楚）。
 */
#define MAX_SEL 128
#define MAX_ROW_ACT 32 /* 菜单项 + 分区线（远程主机可能较多） */
#define MAX_UNDO 64

/* 上一次删掉的那批（撤销用）：from = 原来在会话目录里的路径，to = 回收里现在的路径。
 * 只存最近一批；重启就忘（回收目录本身还在，手动拷回去也认）。 */
typedef struct _undo_pair {
  char* from;
  char* to;
  char* host; /* NULL/空 = 本机；否则远端主机名 */
} undo_pair_t;
static undo_pair_t s_undo[MAX_UNDO];
static int32_t s_undo_n = 0;

static void undo_clear(void) {
  int32_t i = 0;
  for (i = 0; i < s_undo_n; i++) {
    TKMEM_FREE(s_undo[i].from);
    TKMEM_FREE(s_undo[i].to);
    TKMEM_FREE(s_undo[i].host);
    s_undo[i].from = NULL;
    s_undo[i].to = NULL;
    s_undo[i].host = NULL;
  }
  s_undo_n = 0;
}

static void undo_add_host(const char* from, const char* to, const char* host) {
  if (from == NULL || to == NULL || s_undo_n >= MAX_UNDO) return;
  s_undo[s_undo_n].from = xstrdup(from);
  s_undo[s_undo_n].to = xstrdup(to);
  s_undo[s_undo_n].host = (host != NULL && host[0] != '\0') ? xstrdup(host) : NULL;
  if (s_undo[s_undo_n].from != NULL && s_undo[s_undo_n].to != NULL) s_undo_n++;
}

static bool_t s_sel_mode = FALSE;
static char* s_sel[MAX_SEL]; /* 存路径不存 session_info_t*：catalog 一重扫指针就废了 */
static int32_t s_sel_n = 0;
/* Shift+点 的锚点、键盘↑↓的焦点行：都存路径（重扫后指针会废） */
static char s_sel_anchor[1024] = "";
static char s_focus_path[1024] = "";
/* AWTK 给 pointer 事件不填 ctrl/shift（main_loop_sdl.c 只填坐标和按钮），
   但 key 事件里有（main_loop_sdl2_set_key_event_mod）→ 自己在按键里镜像一份。 */
static bool_t s_mod_ctrl = FALSE;
static bool_t s_mod_shift = FALSE;

static ret_t on_sel_bar_done(void* ctx, event_t* e);
static ret_t on_sel_bar_del(void* ctx, event_t* e);
static ret_t on_sel_bar_stop(void* ctx, event_t* e);
static void ask_delete(char** paths, int32_t n);

/* 菜单每一项带的动作。picker 的 ctx 只装得下一个短 id，所以数据搁这儿，id 就是编号。 */
typedef struct _row_act {
  char id[8]; /* d1=删这个 s1=多选这个 sm=进多选 sp=选这个项目的项目 dp=这个项目全删
                 dd=删选中的 fn=退出多选 -（一个连字符）=分区线 */
  char* path;
  char* dir;
  char kbd[16]; /* 项右边那小一栁快捷键提示（Del / Ctrl+Z）。不是 i18n 文案，按原样画 */
  bool_t dis;   /* 灰掉不能点（原因放 tips） */
} row_act_t;
static row_act_t s_row_act[MAX_ROW_ACT];
static int32_t s_row_act_n = 0;
static char* s_menu_items[MAX_ROW_ACT]; /* 给菜单显示的文案（自己 alloc，下次建菜单前放） */
static widget_t* s_menu_w[MAX_ROW_ACT]; /* 建出来的菜单项控件：键盘 ↑↓ 要碰它们 */
static bool_t s_menu_danger[MAX_ROW_ACT];
static bool_t s_menu_dis[MAX_ROW_ACT]; /* 灰掉的那项（↑↓ 跳过它） */
static pick_ctx_t* s_menu_ctx[MAX_ROW_ACT];
static int32_t s_menu_n = 0;   /* 上一栁建了几行（= s_menu_w 里几个） */
static int32_t s_menu_focus = -1; /* 键盘选中的那行，-1 = 没有 */

static void relayout_window(void);

static void row_acts_free(void) {
  int32_t i;
  for (i = 0; i < s_row_act_n; i++) {
    TKMEM_FREE(s_row_act[i].path);
    TKMEM_FREE(s_row_act[i].dir);
  }
  s_row_act_n = 0;
}

static row_act_t* row_act_add(const char* id, const char* path, const char* dir) {
  row_act_t* a = NULL;
  if (s_row_act_n >= MAX_ROW_ACT) return NULL;
  a = &(s_row_act[s_row_act_n]);
  memset(a, 0, sizeof(*a));
  tk_snprintf(a->id, sizeof(a->id), "%s", id);
  a->path = path == NULL ? NULL : xstrdup(path);
  a->dir = dir == NULL ? NULL : xstrdup(dir);
  s_row_act_n++;
  return a;
}

static row_act_t* row_act_find(const char* id) {
  int32_t i;
  if (id == NULL) return NULL;
  for (i = 0; i < s_row_act_n; i++) {
    if (tk_str_eq(s_row_act[i].id, id)) return &(s_row_act[i]);
  }
  return NULL;
}

static void menu_add(const char* id, const char* label, const char* path, const char* dir) {
  row_act_t* a = row_act_add(id, path, dir);
  if (a == NULL) return;
  s_menu_items[s_row_act_n - 1] = xstrdup(label);
}

/* 带快捷键提示的菜单项。提示本身不是文案（Del 在哪都叫 Del），不走 i18n。 */
static void menu_add_kbd(const char* id, const char* label, const char* path, const char* dir,
                         const char* kbd) {
  row_act_t* a = row_act_add(id, path, dir);
  if (a == NULL) return;
  tk_snprintf(a->kbd, sizeof(a->kbd), "%s", kbd == NULL ? "" : kbd);
  s_menu_items[s_row_act_n - 1] = xstrdup(label);
}

/* 灰掉的那项：状态不对（文件没了、没东西可停）。不画成“不能点所以没反应”：
   点它会给个原因（和 M01 走查里说的一样）。 */
static void menu_add_dis(const char* id, const char* label, const char* path, const char* dir,
                        const char* kbd, const char* why) {
  row_act_t* a = row_act_add(id, path, dir);
  if (a == NULL) return;
  a->dis = TRUE;
  tk_snprintf(a->kbd, sizeof(a->kbd), "%s", kbd == NULL ? "" : kbd);
  s_menu_items[s_row_act_n - 1] = xstrdup(label);
  if (why != NULL) a->path = xstrdup(why); /* 没路径可用，拿它装“为什么” */
}

/* 分区线（打开 / 停止 / 删除 / 多选 之间一条 1px hairline）。 */
static void menu_sep(void) {
  if (s_row_act_n == 0 || s_row_act_n >= MAX_ROW_ACT) return;
  if (tk_str_eq(s_row_act[s_row_act_n - 1].id, "-")) return; /* 不连着来两条 */
  row_act_add("-", NULL, NULL);
  s_menu_items[s_row_act_n - 1] = NULL;
}

/* ---------- 选中的会话 ---------- */
static bool_t sel_has(const char* path) {
  int32_t i;
  if (path == NULL) return FALSE;
  for (i = 0; i < s_sel_n; i++) {
    if (s_sel[i] != NULL && path_same(s_sel[i], path)) return TRUE;
  }
  return FALSE;
}

static void sel_add(const char* path) {
  if (path == NULL || s_sel_n >= MAX_SEL || sel_has(path)) return;
  s_sel[s_sel_n++] = xstrdup(path);
}

static void sel_remove_at(int32_t i) {
  if (i < 0 || i >= s_sel_n) return;
  TKMEM_FREE(s_sel[i]);
  s_sel[i] = s_sel[s_sel_n - 1];
  s_sel_n--;
  s_sel[s_sel_n] = NULL;
}

static void sel_drop(const char* path) {
  int32_t i;
  for (i = 0; i < s_sel_n; i++) {
    if (s_sel[i] != NULL && path_same(s_sel[i], path)) {
      sel_remove_at(i);
      return;
    }
  }
}

static void sel_clear(void) {
  while (s_sel_n > 0) sel_remove_at(s_sel_n - 1);
  s_sel_anchor[0] = '\0';
}

static bool_t sel_session_visible(const session_info_t* s) {
  if (s == NULL || s->path == NULL) return FALSE;
  if (a.filter_text != NULL && *a.filter_text != '\0' &&
      (s->title == NULL || !str_contains_ci(s->title, a.filter_text)))
    return FALSE;
  return TRUE;
}

static void sel_ordered_add_project(project_t* p, char** list, int32_t* n, int32_t max) {
  int32_t j;
  if (p == NULL || p->collapsed) return;
  for (j = 0; j < p->n && *n < max; j++) {
    session_info_t* s = p->items[j];
    if (sel_session_visible(s)) list[(*n)++] = s->path;
  }
}

/* 按侧栏真正显示的顺序把可见会话路径列出来（Shift 连选、Ctrl+A、↑↓ 都要这个顺序）：
 * 本机项目在前，远端按主机分组；跳过折叠的项目/远端主机，也跳过被过滤框隐藏的会话。 */
static int32_t sel_ordered_paths(char*** out_paths, int32_t max) {
  int32_t i, k, n = 0;
  char** list = NULL;
  if (out_paths == NULL) return 0;
  list = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)(max > 0 ? max : 1));
  if (list == NULL) return 0;
  for (i = 0; i < a.catalog.n && n < max; i++) {
    project_t* p = a.catalog.v[i];
    if (p == NULL || (p->host_id != NULL && p->host_id[0] != '\0')) continue;
    sel_ordered_add_project(p, list, &n, max);
  }
  for (i = 0; i < a.catalog.n && n < max; i++) {
    project_t* p = a.catalog.v[i];
    bool_t seen = FALSE;
    if (p == NULL || p->host_id == NULL || p->host_id[0] == '\0') continue;
    if (remote_host_is_collapsed(p->host_id)) continue;
    for (k = 0; k < i; k++) {
      project_t* prev = a.catalog.v[k];
      if (prev != NULL && prev->host_id != NULL && tk_str_eq(prev->host_id, p->host_id)) {
        seen = TRUE;
        break;
      }
    }
    if (seen) continue;
    for (k = 0; k < a.catalog.n && n < max; k++) {
      project_t* q = a.catalog.v[k];
      if (q != NULL && q->host_id != NULL && tk_str_eq(q->host_id, p->host_id))
        sel_ordered_add_project(q, list, &n, max);
    }
  }
  *out_paths = list;
  return n;
}

/* Shift+点：从上次锚点到这一行全勾上（锚点丢了就当单勾） */
static void sel_range_to(const char* path) {
  char** list = NULL;
  int32_t n = sel_ordered_paths(&list, MAX_SEL * 4), i, a = -1, b = -1;
  if (path == NULL) return;
  for (i = 0; i < n; i++) {
    if (list[i] != NULL && path_same(list[i], path)) b = i;
    if (s_sel_anchor[0] != '\0' && list[i] != NULL && path_same(list[i], s_sel_anchor)) a = i;
  }
  if (a < 0) a = b;
  if (b < 0) {
    TKMEM_FREE(list);
    sel_add(path);
    s_sel_mode = TRUE;
    return;
  }
  s_sel_mode = TRUE;
  for (i = tk_min(a, b); i <= tk_max(a, b); i++) sel_add(list[i]);
  tk_snprintf(s_sel_anchor, sizeof(s_sel_anchor), "%s", path);
  TKMEM_FREE(list);
}

/* 文件已经不在了（外面删的、或者刚才删过）就别留在选中里 */
static void sel_prune(void) {
  int32_t i;
  for (i = s_sel_n - 1; i >= 0; i--) {
    bool_t exists = FALSE;
    if (s_sel[i] != NULL) {
      exists = path_exists(s_sel[i]);
      if (!exists) {
        const char* host = session_host_of_path(s_sel[i]);
        if (host != NULL && host[0] != '\0') exists = TRUE; /* 远端文件不在本机磁盘 */
      }
    }
    if (!exists) sel_remove_at(i);
  }
}

/* 所勾选里：真在跑的几个（要确认）/ 进程活着的几个（「停止」按钮可不可用） */
static int32_t sel_busy(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_sel_n; i++) {
    if (session_state_auto(s_sel[i]) == SS_BUSY) n++;
  }
  return n;
}

static int32_t sel_open(void) {
  int32_t i, n = 0;
  for (i = 0; i < s_sel_n; i++) {
    if (session_state_auto(s_sel[i]) != SS_IDLE) n++;
  }
  return n;
}

static const char* sel_mark(bool_t on) {
  static int32_t cached = -1;
  if (cached < 0) cached = fonts_text_covers("\xe2\x98\x91") ? 1 : 0; /* ☑ */
  if (!cached) return on ? "[x]" : "[ ]";
  return on ? "\xe2\x98\x91" : "\xe2\x98\x90"; /* ☑ / ☐ */
}

/* ==================== 侧栏会话标题悬停跑马灯滚动 ====================
 * 标题超出可视宽时，鼠标移入会话行后文字从右往左平滑滚动，方便看全长标题；
 * 鼠标移出或侧栏重建时立即复位并恢复省略号。 */
static widget_t* s_mq_lb = NULL;
static uint32_t s_mq_timer = TK_INVALID_ID;
static int32_t s_mq_off = 0;
static int32_t s_mq_max = 0;
static int32_t s_mq_wait = 0;
static int32_t s_mq_base_w = 0;

static void marquee_stop(void) {
  if (s_mq_timer != TK_INVALID_ID) {
    timer_remove(s_mq_timer);
    s_mq_timer = TK_INVALID_ID;
  }
  if (s_mq_lb != NULL) {
    widget_t* lb = s_mq_lb;
    s_mq_lb = NULL;
    widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
    widget_move_resize(lb, 0, 0, s_mq_base_w > 0 ? s_mq_base_w : lb->w, lb->h);
    if (lb->parent != NULL) widget_invalidate_force(lb->parent, NULL);
  }
  s_mq_off = 0;
  s_mq_max = 0;
  s_mq_wait = 0;
  s_mq_base_w = 0;
}

static ret_t on_marquee_lb_destroy(void* ctx, event_t* e) {
  (void)ctx;
  if (e != NULL && WIDGET(e->target) == s_mq_lb) {
    if (s_mq_timer != TK_INVALID_ID) {
      timer_remove(s_mq_timer);
      s_mq_timer = TK_INVALID_ID;
    }
    s_mq_lb = NULL;
    s_mq_off = 0;
    s_mq_max = 0;
    s_mq_wait = 0;
    s_mq_base_w = 0;
  }
  return RET_OK;
}

static ret_t marquee_tick(const timer_info_t* timer) {
  int32_t step;
  (void)timer;
  if (s_mq_lb == NULL || s_mq_max <= 0) {
    s_mq_timer = TK_INVALID_ID;
    return RET_REMOVE;
  }
  if (s_mq_wait > 0) {
    s_mq_wait--;
    if (s_mq_wait == 0 && s_mq_off >= s_mq_max) {
      /* 滚到末尾停顿完毕：回到开头，停一会儿再滚下一轮 */
      s_mq_off = 0;
      s_mq_wait = 16;
      widget_move(s_mq_lb, 0, 0);
      if (s_mq_lb->parent != NULL) widget_invalidate_force(s_mq_lb->parent, NULL);
    }
    return RET_REPEAT;
  }
  step = tk_max(1, SC(2));
  s_mq_off += step;
  if (s_mq_off >= s_mq_max) {
    s_mq_off = s_mq_max;
    s_mq_wait = 32; /* 末尾停顿 ~960ms，方便看清结尾 */
  }
  widget_move(s_mq_lb, -s_mq_off, 0);
  if (s_mq_lb->parent != NULL) widget_invalidate_force(s_mq_lb->parent, NULL);
  return RET_REPEAT;
}

static void marquee_start(widget_t* row) {
  widget_t* clip;
  widget_t* lb;
  int32_t vis_w;
  int32_t full_w;
  marquee_stop();
  if (row == NULL) return;
  clip = widget_lookup(row, "tclip", TRUE);
  lb = widget_lookup(row, "title", TRUE);
  if (clip == NULL || lb == NULL || clip->w <= 0) return;
  vis_w = clip->w;
  widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, FALSE);
  if (label_resize_to_content(lb, 0, 0xffff, 0, SIDEBAR_ROW_H) != RET_OK) {
    widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
    widget_move_resize(lb, 0, 0, vis_w, SIDEBAR_ROW_H);
    return;
  }
  full_w = lb->w;
  if (full_w <= vis_w + 2) {
    /* 本身就显示全了，不滚 */
    widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
    widget_move_resize(lb, 0, 0, vis_w, SIDEBAR_ROW_H);
    return;
  }
  widget_move_resize(lb, 0, 0, full_w + SC(6), SIDEBAR_ROW_H);
  s_mq_lb = lb;
  s_mq_base_w = vis_w;
  s_mq_max = (full_w + SC(6)) - vis_w;
  s_mq_off = 0;
  s_mq_wait = 12; /* 移入后先停 ~360ms 再开始左滚 */
  s_mq_timer = timer_add(marquee_tick, NULL, 30);
}

/* 鼠标进到会话行：时间那一列换成状态词（已打开/未打开），行首那个槽画出空框，
   长标题启动从右向左跑马灯滚动。 */
static ret_t on_row_enter(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  widget_t* row = e == NULL ? NULL : WIDGET(e->target);
  (void)ctx;
  widget_t* lb2 = row == NULL ? NULL : widget_lookup(row, "time", TRUE);
  widget_t* cbx = row == NULL ? NULL : widget_lookup(row, "cbx", TRUE);
  if (s == NULL || lb2 == NULL) return RET_OK;
  set_text_safe(lb2, session_state_word(session_state_host(s->path, s->host_id)));
  widget_invalidate_force(lb2, NULL);
  if (cbx != NULL && !s_sel_mode) {
    set_text_safe(cbx, sel_mark(FALSE));
    widget_invalidate_force(cbx, NULL);
  }
  marquee_start(row);
  return RET_OK;
}

static ret_t on_row_leave(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  widget_t* row = e == NULL ? NULL : WIDGET(e->target);
  (void)ctx;
  widget_t* lb2 = row == NULL ? NULL : widget_lookup(row, "time", TRUE);
  widget_t* cbx = row == NULL ? NULL : widget_lookup(row, "cbx", TRUE);
  char when[64];
  marquee_stop();
  if (s == NULL || lb2 == NULL) return RET_OK;
  if (session_state_host(s->path, s->host_id) == SS_BUSY)
    tk_snprintf(when, sizeof(when), "%s", TR("running"));
  else format_relative_time(s->mtime_ms, when, sizeof(when));
  set_text_safe(lb2, when);
  widget_invalidate_force(lb2, NULL);
  if (cbx != NULL && !s_sel_mode) {
    widget_set_text_utf8(cbx, "");
    widget_invalidate_force(cbx, NULL);
  }
  return RET_OK;
}

/* 勾/去勾一条会话（复选框、Ctrl+点、Space 三条路都走这儿） */
static void sel_toggle(session_info_t* s, const char* how) {
  if (s == NULL || s->path == NULL) return;
  if (sel_has(s->path))
    sel_drop(s->path);
  else
    sel_add(s->path);
  s_sel_mode = TRUE;
  tk_snprintf(s_sel_anchor, sizeof(s_sel_anchor), "%s", s->path);
  log_debug("piGui: 勾选切换 %s（现在 %d 个，方式=%s）\n", s->path, (int)s_sel_n, how);
  sel_refresh();
}

/* 行首那个复选框。为什么不靠“坐标落在行左边多少像素”判断：AWTK 里 label 也是敏感控件，
   冒泡到行的点击事件带的是**那个 label 自己坐标系**的坐标，算下来会误判（实测把行中间
   点成了勾选）。一人一个控件、各接各的点击，比猜坐标靠谱。 */
static ret_t on_cbox_click(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  sel_toggle(s, "复选框");
  return RET_STOP; /* 别让这一发再冒泡到行上去（不然顺手把会话也打开了） */
}

static ret_t on_session_row_click(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (s == NULL) return RET_OK;
  /* Ctrl+点 / Shift+点：EVT_CLICK 是 list_item 自己造的，不带修饰键；
     直接读 AWTK 输入设备状态里的真实按键状态。 */
  {
    /* 用 AWTK 记着的真实按键状态，别用窗口事件里镜像的那份：
       对话框/原生窗口丢一次 keyup，镜像就会一直停在 Ctrl/Shift 上，之后点谁都变成勾选 */
    bool_t ctrl = s_mod_ctrl;
    bool_t shift = s_mod_shift;
    widget_t* wm = window_manager();
    input_device_status_t* ids =
        wm != NULL ? window_manager_get_input_device_status(wm) : NULL;
    if (ids != NULL) {
      ctrl = ids->ctrl ? TRUE : FALSE;
      shift = ids->shift ? TRUE : FALSE;
    }
    if (ctrl) {
      sel_toggle(s, "Ctrl+点");
      return RET_OK;
    }
    if (shift) {
      sel_range_to(s->path);
      s_sel_mode = TRUE;
      log_debug("piGui: Shift 连选到 %s（现在 %d 个）\n", s->path, (int)s_sel_n);
      sel_refresh();
      return RET_OK;
    }
  }
  if (s_sel_mode) {
    /* 多选模式里点行 = 勾/去勾，不是打开会话 */
    sel_toggle(s, "点行");
    return RET_OK;
  }
  tk_snprintf(s_focus_path, sizeof(s_focus_path), "%s", s->path);
  open_session(s);
  return RET_OK;
}

/* 标题/列表里的文本可能含当前字体画不出的字符 → 先洗一遍再显示 */
static void set_text_safe(widget_t* w, const char* text) {
  sb_t clean;
  if (w == NULL) return;
  if (text == NULL) {
    widget_set_text_utf8(w, "");
    return;
  }
  sb_init(&clean);
  fonts_sanitize(text, &clean);
  widget_set_text_utf8(w, sb_str(&clean));
  sb_free(&clean);
}

/* 折叠标记：画得出三角就用三角（“+”现在只表示“新建会话”），画不出就退回以前的 +/-。
   结果缓存：侧栏每次刷新都要用，不要每次都去查 cmap。 */
static const char* project_mark(bool_t collapsed) {
  static int32_t cached = -1;
  if (cached < 0) cached = fonts_text_covers("\xe2\x96\xb8") ? 1 : 0; /* U+25B8 */
  if (!cached) return collapsed ? "+" : "-";
  return collapsed ? "\xe2\x96\xb8" : "\xe2\x96\xbe"; /* U+25B8 / U+25BE */
}

#define REMOTE_HOST_COLLAPSE_MAX 32
typedef struct _remote_host_collapse_t {
  char name[128];
  bool_t collapsed;
} remote_host_collapse_t;
static remote_host_collapse_t s_host_collapse[REMOTE_HOST_COLLAPSE_MAX];

static bool_t remote_host_is_collapsed(const char* host_id) {
  int32_t i, free_i = -1;
  if (host_id == NULL || host_id[0] == '\0') return FALSE;
  for (i = 0; i < REMOTE_HOST_COLLAPSE_MAX; i++) {
    if (s_host_collapse[i].name[0] != '\0' && tk_str_eq(s_host_collapse[i].name, host_id)) {
      return s_host_collapse[i].collapsed;
    }
    if (free_i < 0 && s_host_collapse[i].name[0] == '\0') free_i = i;
  }
  return FALSE;
}

static void remote_host_toggle_collapse(const char* host_id) {
  int32_t i, free_i = -1;
  if (host_id == NULL || host_id[0] == '\0') return;
  for (i = 0; i < REMOTE_HOST_COLLAPSE_MAX; i++) {
    if (s_host_collapse[i].name[0] != '\0' && tk_str_eq(s_host_collapse[i].name, host_id)) {
      s_host_collapse[i].collapsed = s_host_collapse[i].collapsed ? FALSE : TRUE;
      return;
    }
    if (free_i < 0 && s_host_collapse[i].name[0] == '\0') free_i = i;
  }
  if (free_i >= 0) {
    tk_strncpy(s_host_collapse[free_i].name, host_id, sizeof(s_host_collapse[free_i].name) - 1);
    s_host_collapse[free_i].collapsed = TRUE;
  }
}

static ret_t on_remote_host_row_click(void* ctx, event_t* e) {
  widget_t* w = e == NULL ? NULL : WIDGET(e->target);
  const char* host = w == NULL ? NULL : row_prop_path(w, "phost");
  (void)ctx;
  if (host == NULL || host[0] == '\0') return RET_OK;
  remote_host_toggle_collapse(host);
  mark_sidebar_dirty();
  return RET_OK;
}

static void sidebar_add_section_label_style(widget_t* sv, int32_t* y, const char* text,
                                              const char* style) {
  int32_t h = SC(22);
  widget_t* lb = label_create(sv, SC(12), *y, sv->w - SC(24), h);
  if (lb != NULL) {
    widget_use_style(lb, style);
    set_text_safe(lb, text);
  }
  *y += h + SC(2);
}

static void sidebar_add_section_label(widget_t* sv, int32_t* y, const char* text) {
  sidebar_add_section_label_style(sv, y, text, "side_section");
}

static widget_t* sidebar_add_remote_panel(widget_t* sv, int32_t y) {
  int32_t x = SC(8);
  int32_t w = sv->w - SC(16);
  widget_t* panel = view_create(sv, x, y, w, SC(44));
  widget_t* bar;
  if (panel == NULL) return NULL;
  widget_set_name(panel, "phost_panel");
  widget_use_style(panel, "side_remote_panel");
  widget_set_sensitive(panel, FALSE); /* 纯背景，不要挡住上面行的点击 */
  bar = view_create(panel, 0, SC(6), SC(3), SC(20));
  if (bar != NULL) {
    widget_set_name(bar, "phost_bar");
    widget_use_style(bar, "side_remote_panel_bar");
  }
  return panel;
}

static void sidebar_finish_remote_panel(widget_t* panel, int32_t y, int32_t h) {
  widget_t* bar;
  if (panel == NULL) return;
  if (h < SC(36)) h = SC(36);
  widget_move_resize(panel, SC(8), y, panel->parent == NULL ? panel->w : panel->parent->w - SC(16), h);
  bar = widget_lookup(panel, "phost_bar", TRUE);
  if (bar != NULL) widget_move_resize(bar, 0, SC(6), SC(3), tk_max(SC(8), h - SC(12)));
}

static void sidebar_add_project_row(widget_t* sv, int32_t* y, project_t* p, bool_t remote) {
  int32_t row_x = remote ? SC(20) : SC(10);
  int32_t row_w = sv->w - row_x - SC(remote ? 14 : 10);
  int32_t btn = SC(24);
  widget_t* row = list_item_create(sv, row_x, *y, row_w, SIDEBAR_HEAD_H);
  widget_t* chev;
  widget_t* lb;
  widget_t* plus;
  char head[256];

  if (row == NULL) return;
  chev = label_create(row, SC(5), 0, SC(16), SIDEBAR_HEAD_H);
  if (chev != NULL) {
    widget_use_style(chev, remote ? "side_remote_chev" : "side_project_chev");
    set_text_safe(chev, project_mark(p->collapsed));
  }
  tk_snprintf(head, sizeof(head), "%s%s", p->name == NULL ? "?" : p->name,
              p->n == 0 ? TR("(no sessions)") : "");
  lb = label_create(row, SC(22), 0, row_w - btn - SC(30), SIDEBAR_HEAD_H);
  widget_set_name(row, "prow");
  if (p->dir != NULL) widget_set_prop_str(row, "pdir", p->dir);
  if (p->host_id != NULL && p->host_id[0] != '\0') widget_set_prop_str(row, "phost", p->host_id);
  widget_use_style(row, remote ? "side_project_row_remote" : "side_project_row");
  if (lb != NULL) {
    widget_use_style(lb, remote ? "side_remote_project" : "side_project");
    widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
    set_text_safe(lb, head);
  }
  widget_on(row, EVT_CLICK, on_project_row_click, p);
  widget_on(row, EVT_CONTEXT_MENU, on_project_context, p);

  plus = button_create(row, row_w - btn - SC(2), (SIDEBAR_HEAD_H - btn) / 2, btn, btn);
  if (plus != NULL) {
    widget_set_name(plus, "pnew");
    widget_use_style(plus, remote ? "side_remote_plus" : "side_plus");
    widget_set_prop_bool(plus, WIDGET_PROP_FOCUSABLE, FALSE);
    widget_set_text_utf8(plus, "+");
    widget_on(plus, EVT_CLICK, on_project_row_new, p);
  }
  *y += SIDEBAR_HEAD_H;
}

/* 远程主机分组标题：放在远程工作区容器内，可点击折叠 */
static void sidebar_add_remote_host_header(widget_t* sv, int32_t* y, const char* host_id) {
  int32_t row_x = SC(14);
  int32_t row_w = sv->w - row_x - SC(14);
  int32_t h = SC(36);
  bool_t collapsed = remote_host_is_collapsed(host_id);
  widget_t* row = list_item_create(sv, row_x, *y, row_w, h);
  widget_t* chev;
  widget_t* name;
  widget_t* badge;
  if (row == NULL || host_id == NULL) return;
  widget_set_name(row, "phost_row");
  widget_set_prop_str(row, "phost", host_id);
  widget_use_style(row, "side_remote_head");
  widget_on(row, EVT_CLICK, on_remote_host_row_click, NULL);
  chev = label_create(row, SC(9), 0, SC(16), h);
  if (chev != NULL) {
    widget_use_style(chev, "side_remote_chev");
    set_text_safe(chev, project_mark(collapsed));
  }
  name = label_create(row, SC(28), 0, row_w - SC(28) - SC(64), h);
  if (name != NULL) {
    widget_set_name(name, "phost_name");
    widget_use_style(name, "side_remote_host_name");
    widget_set_prop_bool(name, WIDGET_PROP_ELLIPSES, TRUE);
    set_text_safe(name, host_id);
  }
  badge = label_create(row, row_w - SC(60), (h - SC(20)) / 2, SC(54), SC(20));
  if (badge != NULL) {
    widget_set_name(badge, "phost_badge");
    widget_use_style(badge, "side_remote_badge");
    set_text_safe(badge, TR("Remote"));
  }
  *y += h + SC(4);
}

static void sidebar_add_project_entries(widget_t* sv, int32_t* y, int32_t* row_no, project_t* p,
                                        widget_t** cur_row, bool_t remote) {
  int32_t j;
  if (p != NULL) p->collapsed = project_is_collapsed(p);
  sidebar_add_project_row(sv, y, p, remote);
  if (platform_env_get_bool("PIGUI_ROWS"))
    log_debug("piGui: 侧栏行 %d = 项目 %s%s 会话数=%d 目录=%s%s\n", (*row_no)++, p->name,
              remote ? TR(" (remote)") : "", p->n, p->dir == NULL ? "?" : p->dir,
              p->added ? TR("(added)") : "");
  if (p->collapsed) {
    *y += SC(4);
    return;
  }
  for (j = 0; j < p->n; j++) {
    session_info_t* s = p->items[j];
    char label[512];
    char when[64];
    const char* title;
    session_state_t st;
    bool_t is_cur;
    int32_t rx, rw, h, tw, bar, dot_x, dot_w, xt, title_w, left_w;
    bool_t show_sel, show_focus;
    widget_t* row;
    widget_t* lbcb = NULL;
    widget_t* lbdot;
    widget_t* tclip;
    widget_t* lb;
    widget_t* lb2;
    if (a.filter_text != NULL && *a.filter_text != '\0' &&
        (s->title == NULL || !str_contains_ci(s->title, a.filter_text)))
      continue;
    title = (s->title != NULL && *s->title != '\0') ? s->title : TR("(untitled session)");
    st = session_state_host(s->path, s->host_id);
    if (st == SS_BUSY) {
      tk_snprintf(when, sizeof(when), "%s", TR("running"));
    } else {
      format_relative_time(s->mtime_ms, when, sizeof(when));
    }
    tk_snprintf(label, sizeof(label), "%s", title);
    is_cur = (a.session_path != NULL && path_same(a.session_path, s->path) &&
              host_same_id(a.session_host, s->host_id))
                 ? TRUE
                 : FALSE;
    rx = remote ? SC(32) : SC(24);
    rw = sv->w - rx - SC(remote ? 14 : 10);
    h = SIDEBAR_ROW_H;
    show_sel = s_sel_mode ? TRUE : FALSE;
    show_focus = (!show_sel && s_focus_path[0] != '\0' && path_same(s_focus_path, s->path))
                     ? TRUE
                     : FALSE;
    left_w = (show_sel || show_focus) ? SC(16) : 0;
    dot_x = SC(8) + left_w;
    dot_w = SC(14);
    xt = dot_x + dot_w;
    tw = SC(76);
    bar = SC(8);
    title_w = tk_max(SC(30), rw - xt - tw - bar);

    row = list_item_create(sv, rx, *y, rw, h);
    if (row == NULL) return;
    widget_set_name(row, "srow");
    if (show_sel) {
      lbcb = label_create(row, SC(5), 0, SC(16), h);
      widget_set_name(lbcb, "cbx");
      widget_use_style(lbcb, "side_cbox");
      widget_on(lbcb, EVT_CLICK, on_cbox_click, s);
    } else if (show_focus) {
      lbcb = label_create(row, SC(4), 0, SC(14), h);
      widget_set_name(lbcb, "focusmark");
      widget_use_style(lbcb, "side_cbox");
      set_text_safe(lbcb, project_mark(TRUE));
    }
    lbdot = label_create(row, dot_x, 0, dot_w, h);
    tclip = clip_view_create(row, xt, 0, title_w, h);
    lb = label_create(tclip != NULL ? tclip : row, tclip != NULL ? 0 : xt, 0, title_w, h);
    lb2 = label_create(row, rw - tw - bar, 0, tw, h);
    if (tclip != NULL) {
      widget_set_name(tclip, "tclip");
      widget_set_sensitive(tclip, FALSE);
    }
    if (lb != NULL) widget_set_name(lb, "title");
    if (s->path != NULL) widget_set_prop_str(row, "spath", s->path);
    if (s->host_id != NULL && s->host_id[0] != '\0') widget_set_prop_str(row, "shost", s->host_id);
    if (is_cur) {
      widget_t* cur = view_create(row, 0, SC(6), SC(3), h - SC(12));
      if (cur != NULL) {
        widget_set_name(cur, "curmark");
        widget_use_style(cur, "side_active_bar");
      }
    }
    widget_use_style(row, remote ? (is_cur ? "side_remote_item_active" : "side_remote_item")
                                 : (is_cur ? "side_item_active" : "side_item"));
    if (lbdot != NULL) {
      widget_set_name(lbdot, "dot");
      widget_use_style(lbdot, session_dot_style(st));
      set_text_safe(lbdot, session_dot_mark(st));
    }
    if (lb != NULL) {
      widget_use_style(lb, remote ? (is_cur ? "side_remote_session_active" : "side_remote_session")
                                  : (is_cur ? "side_session_active" : "side_session"));
      widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
      set_text_safe(lb, label);
      widget_on(lb, EVT_DESTROY, on_marquee_lb_destroy, NULL);
    }
    if (lb2 != NULL) {
      widget_set_name(lb2, "time");
      widget_use_style(lb2, remote ? (is_cur ? "side_remote_time_active" : "side_remote_time")
                                   : (is_cur ? "side_time_active" : "side_time"));
      widget_set_prop_bool(lb2, WIDGET_PROP_ELLIPSES, TRUE);
      widget_set_text_utf8(lb2, when);
    }
    if (is_cur) *cur_row = row;
    if (show_sel && lbcb != NULL) set_text_safe(lbcb, sel_mark(sel_has(s->path)));
    widget_on(row, EVT_CLICK, on_session_row_click, s);
    widget_on(row, EVT_CONTEXT_MENU, on_session_context, s);
    widget_on(row, EVT_POINTER_ENTER, on_row_enter, s);
    widget_on(row, EVT_POINTER_LEAVE, on_row_leave, s);
    if (platform_env_get_bool("PIGUI_ROWS"))
      log_debug("piGui: 侧栏行 %d = 会话 %s%s 状态=%s 时间=%s\n", (*row_no)++, title,
                remote ? TR(" (remote)") : "", session_state_word(st), when);
    *y += h;
  }
  *y += SC(4);
}

/* ---------- 那条多选工具条 ---------- */
/* 按钮该多宽：拿文案实测（widget_measure_text 走控件自己的样式字体，已经是按 DPI 换算过的像素）。
 * 以前这里写死 SC(70)/SC(52)/SC(52)：200% 或者德语那种长文案时，整排宽度比侧栅行还宽，
 * 就会从左边顶出去、“已选 N 项”被压在按钮底下 —— 看上去就是“按钮没跟左右边对齐”。 */
static int32_t btn_pref_w(widget_t* b, int32_t min_w) {
  const wchar_t* ws = NULL;
  float_t w = 0.0f;
  if (b == NULL) return min_w;
  ws = widget_get_text(b);
  if (ws == NULL || ws[0] == 0) return min_w;
  w = widget_measure_text(b, ws);
  /* chip 样式左右内边距 8+6，再留 4 像素余地 */
  return tk_max(min_w, (int32_t)(w + SC(18)));
}

static void sel_bar_ensure(void) {
  if (s_wSelBar != NULL || s_wSidebar == NULL) return;
  s_wSelBar = view_create(s_wSidebar, SC(14), SC(86), SC(260), SC(34));
  if (s_wSelBar == NULL) return;
  widget_set_name(s_wSelBar, "selbar");
  s_lbSelCount = label_create(s_wSelBar, 0, 0, 80, 30);
  if (s_lbSelCount != NULL) {
    widget_set_name(s_lbSelCount, "lb_sel_count"); /* 起了名才进得了 PIGUI_POS 日志，测试能查它有没有被按钮压住 */
    widget_use_style(s_lbSelCount, "side_action");
    widget_set_prop_bool(s_lbSelCount, WIDGET_PROP_ELLIPSES, TRUE);
  }
  s_btnSelDone = button_create(s_wSelBar, 0, 0, 60, 30);
  if (s_btnSelDone != NULL) {
    widget_set_name(s_btnSelDone, "btn_sel_done");
    widget_use_style(s_btnSelDone, "chip");
    widget_set_prop_bool(s_btnSelDone, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_text_utf8(s_btnSelDone, TR("Done"));
    widget_on(s_btnSelDone, EVT_CLICK, on_sel_bar_done, NULL);
  }
  s_btnSelDel = button_create(s_wSelBar, 0, 0, 60, 30);
  if (s_btnSelDel != NULL) {
    widget_set_name(s_btnSelDel, "btn_sel_del");
    widget_use_style(s_btnSelDel, "chip");
    widget_set_prop_bool(s_btnSelDel, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_text_utf8(s_btnSelDel, TR("Delete"));
    widget_on(s_btnSelDel, EVT_CLICK, on_sel_bar_del, NULL);
  }
  /* 「停止」：停进程不删会话（和删除是两件事）。所勾选里没进程时置灰。 */
  s_btnSelStop = button_create(s_wSelBar, 0, 0, 60, 30);
  if (s_btnSelStop != NULL) {
    widget_set_name(s_btnSelStop, "btn_sel_stop");
    widget_use_style(s_btnSelStop, "chip");
    widget_set_prop_bool(s_btnSelStop, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_text_utf8(s_btnSelStop, TR("Stop"));
    widget_on(s_btnSelStop, EVT_CLICK, on_sel_bar_stop, NULL);
  }
  widget_set_visible(s_wSelBar, FALSE);
  style_scale_apply_tree(s_wSelBar); /* 动态建的控件得自己补一遍字号缩放 */
}

/* 条里给“已选 N 项”留的那段到底放得下吗（relayout 里算，放不下就撑到「Sessions」标题上） */
static bool_t s_sel_lab_fit = TRUE;
/* 我们接过的那些「Sessions」标题文案（只自己还原，不抓别人的修改） */
static char s_title_override[160] = {0};

static void sel_bar_text(void) {
  char buf[160];
  widget_t* title = a.win == NULL ? NULL : widget_lookup(a.win, "lb_side_title", TRUE);

  if (s_lbSelCount != NULL && s_sel_lab_fit) {
    tk_snprintf(buf, sizeof(buf), TR("%d selected"), (int)s_sel_n);
    set_text_safe(s_lbSelCount, buf);
  }
  /* 200% 或德语那种长文案下，三颗按钮就把一行占满了，计数会被挤掉。
   * 不能干脆不说——搬到侧栅顶部「Sessions」那颗标题上，信息不丢。 */
  if (title == NULL) return;
  if (s_sel_mode && !s_sel_lab_fit) {
    tk_snprintf(buf, sizeof(buf), TR("Sessions (%d selected)"), (int)s_sel_n);
    set_text_safe(title, buf);
    tk_strncpy(s_title_override, buf, sizeof(s_title_override) - 1);
  } else if (s_title_override[0] != '\0') {
    char cur[190] = {0};
    widget_get_text_utf8(title, cur, sizeof(cur));
    if (tk_str_eq(cur, s_title_override)) set_text_safe(title, TR("Sessions"));
    s_title_override[0] = '\0';
  }
}

/* 只把每行行首那个勾重画一遍（不重建整列）。长列表里点一次勾就重建几百行控件，既卡，
 * 又会把滚动位置弄没（见 refresh_sidebar_now 里 keep_off 那段），实测就是「在中间勾一条，
 * 列表跳回开头」。行的会话路径记在控件身上的 spath 属性，所以能按行还原该显示什么。 */
static ret_t sel_mark_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  widget_t* cbx = NULL;
  const char* path = NULL;
  (void)ctx;
  if (w == NULL || w->name == NULL || !tk_str_eq(w->name, "srow")) return RET_OK;
  cbx = widget_lookup(w, "cbx", FALSE);
  if (cbx == NULL) return RET_OK;
  path = widget_get_prop_str(w, "spath", NULL);
  if (path == NULL) return RET_OK;
  if (s_sel_mode) {
    set_text_safe(cbx, sel_mark(sel_has(path)));
  } else if (s_focus_path[0] != '\0' && path_same(s_focus_path, path)) {
    set_text_safe(cbx, project_mark(TRUE));
  } else {
    set_text_safe(cbx, "");
  }
  return RET_OK;
}

static void sel_paint_marks(void) {
  if (a.sv_sessions == NULL) return;
  widget_foreach(a.sv_sessions, sel_mark_visit, NULL);
}

static void sel_refresh(void) {
  bool_t bar_was = (s_wSelBar != NULL) ? s_wSelBar->visible : FALSE;
  log_debug("piGui: 多选模式=%d 已选=%d\n", s_sel_mode ? 1 : 0, (int)s_sel_n);
  sel_prune();
  /* 一个都没选中就自动退出多选：否则再点会话行仍然是“勾选”而不是“打开”，
     看起来就是怎么点都切不过去 */
  s_sel_mode = session_sel_mode_keep(s_sel_mode, s_sel_n);
  sel_bar_ensure();
  if (s_wSelBar != NULL) widget_set_visible(s_wSelBar, s_sel_mode);
  sel_bar_text();
  if (s_btnSelStop != NULL) widget_set_enable(s_btnSelStop, sel_open() > 0);
  /* 进入/退出多选：工具条要重排（占 34 像素，会话列表 y 要挪），并且侧栏行要重建一次：
     正常模式的行没有新建 cbx（勾选槽）控件，只重画 cbx 根本找不到控件，界面看起来就
     跟普通模式一样、没有勾选框。用 mark_sidebar_dirty 延后一拍重建，避免正在派发
     点击的行被当场销毁；单纯在某一行勾/取消勾不用重建，sel_paint_marks 改字即可。 */
  if (bar_was != s_sel_mode) {
    relayout_window();
    mark_sidebar_dirty();
  }
  sel_paint_marks();
}

static ret_t on_sel_bar_done(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  log_debug("piGui: 按了多选的「好了」（退出多选）\n");
  s_sel_mode = FALSE;
  sel_clear();
  sel_refresh();
  return RET_STOP;
}

static ret_t on_sel_bar_del(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_sel_n <= 0) return RET_STOP;
  log_debug("piGui: 按了多选的「删除」（%d 个）\n", (int)s_sel_n);
  delete_or_ask(s_sel, s_sel_n);
  return RET_STOP;
}

static ret_t on_sel_bar_stop(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_sel_n <= 0) return RET_STOP;
  log_debug("piGui: 按了多选的「停止」（%d 个，在跑的 %d 个）\n", (int)s_sel_n, (int)sel_busy());
  if (sel_busy() > 0)
    ask_stop(s_sel, s_sel_n); /* 含正在跑的 → M03 确认 */
  else
    do_stop(s_sel, s_sel_n, TRUE);
  return RET_STOP;
}

/* ---------- F02：删完飘在输入框上方那条「撤销」 ----------
   可逆的动作不弹确认框，代价是必须给得回：删完行直接没，这里飘一条告诉你能拿回来。
   10 秒；鼠标在条上/输入框有焦点时不倒计时；新删除重置。 */
#define UNDO_MS 10000
static widget_t* s_wUndo = NULL;
static widget_t* s_lbUndo = NULL;
static widget_t* s_btnUndo = NULL;
static widget_t* s_wInstallBar = NULL;
static widget_t* s_lbInstall = NULL;
static widget_t* s_btnInstall = NULL;
static installer_task_t* s_pi_inst = NULL;
static int32_t s_install_mode = 0; /* 1=正在装 Node.js, 2=正在装 pi(npm), 3=正在装 pi(官方脚本兜底) */
static int64_t s_install_uid = 0;
static char s_install_dir[1024] = "";
static char s_node_install_dir[256] = "";
static bool_t s_no_model_prompted = FALSE;
static int32_t s_undo_left = 0;
static bool_t s_undo_paused = FALSE;

static ret_t on_btn_undo(void* ctx, event_t* e);
static ret_t on_undo_hover_in(void* ctx, event_t* e);
static ret_t on_undo_hover_out(void* ctx, event_t* e);

static void undo_bar_ensure(void) {
  widget_t* content = a.win == NULL ? NULL : widget_lookup(a.win, "content", TRUE);
  if (s_wUndo != NULL || content == NULL) return;
  s_wUndo = view_create(content, SC(12), SC(12), SC(420), SC(38));
  if (s_wUndo == NULL) return;
  widget_set_name(s_wUndo, "undo_bar");
  widget_use_style(s_wUndo, "undo");
  s_lbUndo = label_create(s_wUndo, SC(12), 0, SC(240), SC(38));
  if (s_lbUndo != NULL) {
    widget_set_name(s_lbUndo, "lb_undo");
    widget_use_style(s_lbUndo, "side_action");
    widget_set_prop_bool(s_lbUndo, WIDGET_PROP_ELLIPSES, TRUE);
  }
  s_btnUndo = button_create(s_wUndo, 0, SC(3), SC(76), SC(32));
  if (s_btnUndo != NULL) {
    widget_set_name(s_btnUndo, "btn_undo");
    widget_use_style(s_btnUndo, "chip");
    widget_set_prop_bool(s_btnUndo, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_text_utf8(s_btnUndo, TR("Undo"));
    widget_on(s_btnUndo, EVT_CLICK, on_btn_undo, NULL);
  }
  /* 鼠标在条上就别倒计时：不然人读到一半、“撤销”自己过期了 */
  widget_on(s_wUndo, EVT_POINTER_ENTER, on_undo_hover_in, NULL);
  widget_on(s_wUndo, EVT_POINTER_LEAVE, on_undo_hover_out, NULL);
  widget_set_visible(s_wUndo, FALSE);
  style_scale_apply_tree(s_wUndo);
  widget_invalidate_force(s_wUndo, NULL);
}

static void undo_bar_show(const char* msg) {
  undo_bar_ensure();
  if (s_wUndo == NULL) return;
  set_text_safe(s_lbUndo, msg == NULL ? "" : msg);
  s_undo_left = UNDO_MS;
  s_undo_paused = FALSE;
  widget_set_visible(s_wUndo, TRUE);
  relayout_window();
  widget_invalidate_force(s_wUndo, NULL);
}

static void undo_bar_hide(void) {
  if (s_wUndo != NULL) widget_set_visible(s_wUndo, FALSE);
}

/* ==================== 未安装 pi：一键安装横条与实时进度日志 ==================== */

static item_t* find_item_by_uid(int64_t uid) {
  int32_t i;
  if (uid <= 0) return NULL;
  for (i = a.tr.n - 1; i >= 0; i--) {
    if (a.tr.v[i] != NULL && a.tr.v[i]->uid == uid) return a.tr.v[i];
  }
  return NULL;
}

static ret_t on_install_pi_click(void* ctx, event_t* e) {
  char* err = NULL;
  bool_t need_node = !installer_has_node();
  installer_plan_t plan;
  (void)ctx;
  (void)e;
  if (s_pi_inst != NULL) return RET_OK;
  installer_plan_init(&plan);
  if (need_node) {
    s_pi_inst = installer_node_start(&plan, &err);
    s_install_mode = 1;
    tk_snprintf(s_node_install_dir, sizeof(s_node_install_dir), "%s", plan.dir);
  } else {
    s_pi_inst = installer_pi_start(&err);
    s_install_mode = 2;
  }
  if (s_pi_inst == NULL) {
    const char* msg = (err != NULL && err[0] != '\0') ? err : TR("Failed to start the installer process.");
    s_install_mode = 0;
    add_system_item(msg);
    state_flash(msg);
    TKMEM_FREE(err);
    installer_plan_clear(&plan);
    return RET_OK;
  }
  if (need_node && plan.dir[0] != '\0') {
    char note[512];
    if (plan.drive_low) {
      tk_snprintf(note, sizeof(note),
                  TR("C: drive has less than 4 GB free (%.1f GB available). Because Node.js and npm cache require substantial space, installing to %s instead."),
                  plan.drive_free_gb, plan.dir);
    } else {
      tk_snprintf(note, sizeof(note), TR("Installing Node.js to %s (C: drive has %.1f GB free)."),
                  plan.dir, plan.drive_free_gb);
    }
    add_system_item(note);
  }
  {
    /* 在聊天区建一条默认展开的工具行，实时流式输出安装过程（支持滚屏与选字复制） */
    item_t* it = tr_append(&(a.tr), IT_TOOL, need_node ? "node-install" : "pi-install");
    if (it != NULL) {
      if (need_node) {
        it->tool = xstrdup((plan.tool != NULL && plan.tool[0] != '\0') ? plan.tool : "node");
        if (plan.meta != NULL) sb_append(&(it->meta), plan.meta);
        if (plan.dir[0] != '\0') {
          if (plan.drive_low) {
            sb_appendf(&(it->result),
                       TR("C: drive has less than 4 GB free (%.1f GB available). Because Node.js and npm cache require substantial space, installing to %s instead."),
                       plan.drive_free_gb, plan.dir);
          } else {
            sb_appendf(&(it->result), TR("Installing Node.js to %s (C: drive has %.1f GB free)."),
                       plan.dir, plan.drive_free_gb);
          }
          sb_append(&(it->result), "\n\n");
        }
      } else {
        char* custom = platform_get_env("PIGUI_PI_INSTALL_CMD");
        it->tool = xstrdup("npm");
        sb_append(&(it->meta), (custom != NULL && custom[0] != '\0')
                                   ? custom
                                   : "install -g @earendil-works/pi-coding-agent");
        TKMEM_FREE(custom);
      }
      it->status = ST_RUNNING;
      it->expanded = TRUE;
      it->start_ms = now_ms();
      it->dirty = TRUE;
      s_install_uid = it->uid;
      a.chat.follow = TRUE;
      a.chat_dirty = TRUE;
    }
  }
  installer_plan_clear(&plan);
  if (s_lbInstall != NULL) {
    set_text_safe(s_lbInstall, need_node ? TR("Installing Node.js… (see progress log above)")
                                         : TR("Installing pi… (see progress log above)"));
  }
  if (s_btnInstall != NULL) {
    set_text_safe(s_btnInstall, TR("Installing…"));
    widget_set_enable(s_btnInstall, FALSE);
  }
  relayout_window();
  set_state(need_node ? TR("· installing Node.js…") : TR("· installing pi…"));
  return RET_OK;
}

static void install_bar_ensure(void) {
  widget_t* content = a.win == NULL ? NULL : widget_lookup(a.win, "content", TRUE);
  if (s_wInstallBar != NULL || content == NULL) return;
  s_wInstallBar = view_create(content, SC(12), SC(12), SC(420), SC(44));
  if (s_wInstallBar == NULL) return;
  widget_set_name(s_wInstallBar, "install_bar");
  widget_use_style(s_wInstallBar, "undo");
  s_lbInstall = label_create(s_wInstallBar, SC(12), 0, SC(240), SC(44));
  if (s_lbInstall != NULL) {
    widget_use_style(s_lbInstall, "side_action");
    widget_set_prop_bool(s_lbInstall, WIDGET_PROP_ELLIPSES, TRUE);
  }
  s_btnInstall = button_create(s_wInstallBar, 0, SC(5), SC(104), SC(34));
  if (s_btnInstall != NULL) {
    widget_set_name(s_btnInstall, "btn_install_pi");
    widget_use_style(s_btnInstall, "send");
    set_text_safe(s_btnInstall, TR("Install pi"));
    widget_on(s_btnInstall, EVT_CLICK, on_install_pi_click, NULL);
  }
  style_scale_apply_tree(s_wInstallBar);
  widget_set_visible(s_wInstallBar, FALSE);
}

static void install_bar_show(const char* dir) {
  install_bar_ensure();
  if (s_wInstallBar == NULL) return;
  if (dir != NULL && dir[0] != '\0') tk_snprintf(s_install_dir, sizeof(s_install_dir), "%s", dir);
  if (s_pi_inst == NULL) {
    bool_t need_node = !installer_has_node();
    if (s_lbInstall != NULL) {
      set_text_safe(s_lbInstall,
                    need_node
                        ? TR("Node.js is not installed (required by pi). Click Install Node.js first.")
                        : TR("pi is not installed. Click Install to install it via npm."));
    }
    if (s_btnInstall != NULL) {
      set_text_safe(s_btnInstall, need_node ? TR("Install Node.js") : TR("Install pi"));
      widget_set_enable(s_btnInstall, TRUE);
    }
  }
  widget_set_visible(s_wInstallBar, TRUE);
  relayout_window();
  widget_invalidate_force(s_wInstallBar, NULL);
}

static void install_bar_hide(void) {
  if (s_wInstallBar != NULL) widget_set_visible(s_wInstallBar, FALSE);
}

static void install_poll_step(void) {
  sb_t chunk;
  bool_t done = FALSE;
  int32_t code = 0;
  if (s_pi_inst == NULL) return;
  sb_init(&chunk);
  if (installer_poll(s_pi_inst, &chunk, &done, &code)) {
    item_t* it = find_item_by_uid(s_install_uid);
    if (chunk.len > 0 && it != NULL) {
      sb_append_n(&(it->result), sb_str(&chunk), chunk.len);
      it->dirty = TRUE;
      a.chat_dirty = TRUE;
    }
    if (done) {
      int32_t finished_mode = s_install_mode;
      installer_close(s_pi_inst);
      s_pi_inst = NULL;
      s_install_mode = 0;
      if (code != 0 && finished_mode == 2) {
        /* npm 安装 pi 失败时，自动切换为 pi 官方安装脚本兜底 */
        char* fb_err = NULL;
        installer_task_t* fb = installer_pi_script_start(&fb_err);
        if (fb != NULL) {
          s_pi_inst = fb;
          s_install_mode = 3;
          if (it != NULL) {
            sb_appendf(&(it->result), "\n[exit code %d]\n%s\n\n", (int)code,
                       TR("npm install failed. Falling back to the official pi installer (https://pi.dev/install.ps1)…"));
            it->status = ST_RUNNING;
            it->dirty = TRUE;
            a.chat_dirty = TRUE;
          }
          add_system_item(TR("npm install failed. Falling back to the official pi installer (https://pi.dev/install.ps1)…"));
          if (s_lbInstall != NULL) {
            set_text_safe(s_lbInstall, TR("npm failed — trying official pi installer…"));
          }
          set_state(TR("· installing pi…"));
          relayout_window();
          sb_free(&chunk);
          return;
        }
        if (fb_err != NULL) {
          if (it != NULL) sb_appendf(&(it->result), "\n%s\n", fb_err);
          TKMEM_FREE(fb_err);
        }
      }
      if (it != NULL) {
        it->end_ms = now_ms();
        it->status = (code == 0) ? ST_DONE : ST_ERROR;
        if (code != 0) sb_appendf(&(it->result), "\n[exit code %d]\n", (int)code);
        it->dirty = TRUE;
        a.chat_dirty = TRUE;
      }
      if (code == 0) {
        char done_msg[512];
        if (finished_mode == 1) {
          if (s_node_install_dir[0] != '\0') {
            tk_snprintf(done_msg, sizeof(done_msg),
                        TR("Node.js installed to %s! Now click Install pi."), s_node_install_dir);
          } else {
            tk_snprintf(done_msg, sizeof(done_msg), "%s",
                        TR("Node.js installed! Now click Install pi."));
          }
        } else {
          tk_snprintf(done_msg, sizeof(done_msg), "%s", TR("pi installed successfully!"));
        }
        if (it != NULL) {
          sb_appendf(&(it->result), "\n✓ %s\n", done_msg);
          it->dirty = TRUE;
          a.chat_dirty = TRUE;
        }
        if (finished_mode == 1) {
          /* Node.js 刚装完：立刻切到「安装 pi」步骤 */
          set_state(TR("· ready"));
          state_flash(done_msg);
          add_system_item(done_msg);
          install_bar_show(s_install_dir);
        } else {
          install_bar_hide();
          if (s_install_dir[0] != '\0') {
            add_system_item(TR("pi installed successfully! Starting pi…"));
            state_flash(TR("pi installed! Starting…"));
            start_process(s_install_dir);
          } else if (a.cwd != NULL) {
            add_system_item(TR("pi installed successfully! Starting pi…"));
            state_flash(TR("pi installed! Starting…"));
            start_process(a.cwd);
          } else {
            set_state(TR("· ready"));
            state_flash(TR("pi installed successfully!"));
            add_system_item(TR("pi installed successfully! Click the folder button (top-left) to open a project and start chatting."));
          }
        }
      } else {
        set_state(TR("· install failed"));
        if (s_lbInstall != NULL) {
          set_text_safe(s_lbInstall, TR("Installation failed. Check the log above and retry."));
        }
        if (s_btnInstall != NULL) {
          set_text_safe(s_btnInstall, TR("Retry install"));
          widget_set_enable(s_btnInstall, TRUE);
        }
        relayout_window();
      }
    }
  }
  sb_free(&chunk);
}

/* ==================== 未检测到模型配置：引导使用 Strata 或打开 pi 配置控制台 ==================== */

static ret_t on_no_model_strata_yes(void* ctx, event_t* e) {
  (void)ctx;
  platform_open_url("https://stratallm.org");
  add_system_item(TR("Opened Strata official website: https://stratallm.org (GitHub: https://github.com/Niko1221/Strata)"));
  state_flash(TR("Opened https://stratallm.org"));
  return on_close_dialog(NULL, e);
}

static ret_t on_no_model_strata_no(void* ctx, event_t* e) {
  char* err = NULL;
  (void)ctx;
  if (installer_open_config_console(a.cwd, &err)) {
    add_system_item(TR("Opened pi configuration console. After configuring your model / API key (e.g. /login), click Refresh or reopen your project."));
    state_flash(TR("Opened pi configuration console"));
  } else {
    const char* msg = (err != NULL && err[0] != '\0') ? err : TR("Failed to open the pi configuration console.");
    add_system_item(msg);
    state_flash(msg);
  }
  TKMEM_FREE(err);
  return on_close_dialog(NULL, e);
}

static void prompt_no_models_dialog(void) {
  widget_t* dlg;
  widget_t* b_ok;
  widget_t* b_cancel;
  if (s_no_model_prompted) return;
  s_no_model_prompted = TRUE;
  add_system_item(TR("No AI models configured in pi. Local inference engine Strata: https://stratallm.org"));
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return;
  set_dialog_text(dlg, "lb_title", TR("No AI models configured"));
  set_dialog_text(dlg, "lb_msg",
                  TR("No model configuration was found in pi.\nWould you like to use the local inference engine Strata?\nOfficial website: https://stratallm.org\n\nChoose \"Use Strata\" to open Strata's website, or \"Configure pi\" to launch the pi console for model setup."));
  widget_set_text_utf8(dlg, TR("No AI models configured"));
  b_ok = widget_lookup(dlg, "btn_ok", TRUE);
  b_cancel = widget_lookup(dlg, "btn_cancel", TRUE);
  if (b_ok != NULL) {
    widget_set_text_utf8(b_ok, TR("Use Strata"));
    widget_on(b_ok, EVT_CLICK, on_no_model_strata_yes, NULL);
  }
  if (b_cancel != NULL) {
    widget_set_text_utf8(b_cancel, TR("Configure pi"));
    widget_on(b_cancel, EVT_CLICK, on_no_model_strata_no, NULL);
  }
}

static ret_t undo_tick(const timer_info_t* timer) {
  if (s_wUndo != NULL && s_wUndo->visible && !s_undo_paused) {
    s_undo_left -= (int32_t)timer->duration;
    if (s_undo_left <= 0) {
      /* 过期只收起这条：撤销栈不过期，右键菜单里还有「撤销刚才的删除」，
         回收路径也已经写到会话记录里了 */
      undo_bar_hide();
      log_debug("piGui: 撤销条过期（回收文件还在，菜单里还能撤）\n");
    }
  }
  return RET_REPEAT;
}

static ret_t on_undo_hover_in(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_undo_paused = TRUE;
  return RET_OK;
}

static ret_t on_undo_hover_out(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_undo_paused = FALSE;
  return RET_OK;
}

/* 把最近一批删的会话从回收目录放回原位（不覆盖同名）。菜单和撤销条都用这个。 */
static int32_t undo_last_delete(void) {
  int32_t i = 0, back = 0, fail = 0;
  bool_t remote_touched = FALSE;
  char dst[1024];
  for (i = 0; i < s_undo_n; i++) {
    dst[0] = '\0';
    if (s_undo[i].to == NULL || s_undo[i].from == NULL) continue;
    if (s_undo[i].host != NULL && s_undo[i].host[0] != '\0') {
      const remote_host_t* rh = remote_host_find(s_undo[i].host);
      char* restored = NULL;
      char* err = NULL;
      if (rh != NULL &&
          remote_undelete_session(rh, s_undo[i].to, s_undo[i].from, &restored, &err)) {
        back++;
        remote_touched = TRUE;
      } else {
        fail++;
        log_warn("piGui: 还原远程会话失败 %s: %s\n", s_undo[i].from == NULL ? "?" : s_undo[i].from,
                 err == NULL ? "?" : err);
      }
      TKMEM_FREE(restored);
      TKMEM_FREE(err);
    } else if (sessions_undelete(s_undo[i].to, s_undo[i].from, dst, sizeof(dst))) {
      back++;
    } else {
      fail++;
    }
  }
  undo_clear();
  undo_bar_hide();
  if (remote_touched) remote_catalog_refresh_async();
  catalog_rescan(); /* 保留手动添加项目/文件夹折叠状态；内部会 refresh_sidebar_now */
  sel_refresh();    /* 同步多选条：剪掉已不存在的选中、刷计数/按钮状态 */
  update_side_foot();
  log_debug("piGui: 撤销删除 回=%d 败=%d\n", (int)back, (int)fail);
  if (back > 0) add_system_item_f(TR("Restored %d session(s)."), (int)back);
  else if (fail > 0) add_system_item(TR("Could not restore the session file."));
  return back;
}

static ret_t on_btn_undo(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  log_debug("piGui: 按了撤销条的「撤销」\n");
  undo_last_delete();
  return RET_STOP;
}

/* ---------- 确认框（M02 删 / M03 停）---------- */
typedef struct _del_ctx {
  char** paths;
  int32_t n;
} del_ctx_t;

static del_ctx_t* s_del_ctx = NULL;  /* 同一时间只有一个确认框 */
static del_ctx_t* s_stop_ctx = NULL; /* M03（停止）那份 */

static void del_ctx_free(del_ctx_t* d) {
  int32_t i;
  if (d == NULL) return;
  for (i = 0; i < d->n; i++) TKMEM_FREE(d->paths[i]);
  TKMEM_FREE(d->paths);
  TKMEM_FREE(d);
}

/* 确认框里列标题用：从 catalog 里找标题，找不到就用文件名 */
static const char* session_title_of(const char* path, char* buf, size_t n) {
  session_info_t* s = NULL;
  if (path != NULL && catalog_find_session(path, &s) && s != NULL && s->title != NULL &&
      *s->title != '\0') {
    tk_snprintf(buf, n, "%s", s->title);
  } else {
    tk_snprintf(buf, n, "%s", dir_basename(path == NULL ? (char*)"?" : path));
  }
  return buf;
}

static void do_delete(char** paths, int32_t n);
static ret_t on_del_stop(void* ctx, event_t* e);

/* 一份路径数组拷进确认框的 ctx（确认框生命周期里可能重描目录，不能拿原数组） */
static del_ctx_t* del_ctx_new(char** paths, int32_t n) {
  del_ctx_t* d = NULL;
  int32_t i;
  if (paths == NULL || n <= 0) return NULL;
  d = (del_ctx_t*)TKMEM_ALLOC(sizeof(del_ctx_t));
  if (d == NULL) return NULL;
  d->paths = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)n);
  if (d->paths == NULL) {
    TKMEM_FREE(d);
    return NULL;
  }
  for (i = 0; i < n; i++) d->paths[i] = xstrdup(paths[i] == NULL ? (char*)"" : paths[i]);
  d->n = n;
  return d;
}

/* 名单文本（M02/M03 共用）：每行「标题  状态词」，超 8 行只计数 */
static void session_list_text(sb_t* s, char** paths, int32_t n) {
  int32_t i;
  for (i = 0; i < n && i < 8; i++) {
    char t[256];
    sb_appendf(s, "%s%s  %s", i > 0 ? "\n" : "", (char*)session_title_of(paths[i], t, sizeof(t)),
               session_state_word(session_state_auto(paths[i])));
  }
  if (n > 8) sb_appendf(s, TR("\n…and %d more"), (int)(n - 8));
}

static ret_t on_del_ok(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  if (d == NULL) return RET_OK;
  log_debug("piGui: 删会话确认框：按了「确定」（%d 个）\n", (int)d->n);
  if (s_del_ctx == d) s_del_ctx = NULL;
  do_delete(d->paths, d->n);
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

static ret_t on_del_cancel(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  log_debug("piGui: 删会话确认框：按了「取消」\n");
  if (s_del_ctx == d) s_del_ctx = NULL;
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

/* M02 里的「只停止」：停进程不删会话。勾选不丢、不弹第二层确认（已经在确认框里了）。 */
static ret_t on_del_stop(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  if (d == NULL) return RET_OK;
  log_debug("piGui: 删会话确认框：按了「只停止」（%d 个）\n", (int)d->n);
  if (s_del_ctx == d) s_del_ctx = NULL;
  do_stop(d->paths, d->n, TRUE);
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

/* ---------- M03：停正在跑的会话要确认（用户定）---------- */
static ret_t on_stop_ok(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  if (d == NULL) return RET_OK;
  log_debug("piGui: 停止确认框：按了「停止这一轮」（%d 个）\n", (int)d->n);
  if (s_stop_ctx == d) s_stop_ctx = NULL;
  do_stop(d->paths, d->n, FALSE);
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

static ret_t on_stop_cancel(void* ctx, event_t* e) {
  del_ctx_t* d = (del_ctx_t*)ctx;
  log_debug("piGui: 停止确认框：按了「取消」\n");
  if (s_stop_ctx == d) s_stop_ctx = NULL;
  del_ctx_free(d);
  return on_close_dialog(NULL, e);
}

static void ask_stop(char** paths, int32_t n) {
  widget_t* dlg = NULL;
  del_ctx_t* d = NULL;
  sb_t s;
  char title[160];
  int32_t i, busy = 0;

  if (paths == NULL || n <= 0) return;
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return;
  d = del_ctx_new(paths, n);
  if (d == NULL) {
    window_close(dlg);
    return;
  }
  del_ctx_free(s_stop_ctx);
  s_stop_ctx = d;

  for (i = 0; i < n; i++) {
    if (session_state_auto(paths[i]) == SS_BUSY) busy++;
  }
  if (n == 1) {
    char t[256];
    tk_snprintf(title, sizeof(title), TR("Stop \"%s\"'s pi?"),
                (char*)session_title_of(paths[0], t, sizeof(t)));
  } else {
    tk_snprintf(title, sizeof(title), TR("Stop pi for %d sessions?"), (int)n);
  }
  sb_init(&s);
  session_list_text(&s, paths, n);
  sb_append(&s, "\n\n");
  if (n == 1) sb_append(&s, TR("It is running this turn. Stopping will interrupt it; what was "
                               "already generated stays, and the session file is untouched."));
  else
    sb_appendf(&s, TR("%d of them are running; stopping will interrupt them."), (int)busy);
  sb_append(&s, "\n");
  sb_append(&s, TR("After stopping you can keep sending messages, or delete it."));
  set_dialog_text(dlg, "lb_title", title);
  set_dialog_text(dlg, "lb_msg", sb_str(&s));
  set_dialog_text(dlg, "btn_ok", n == 1 ? TR("Stop this run") : TR("Stop"));
  sb_free(&s);
  {
    widget_t* btn_stop = widget_lookup(dlg, "btn_stop", TRUE);
    /* M03 只要两个按钮。不可见同旰还要“不敏感”：AWTK 做命中测试时不会跳过错掉的控件
       （实测：隐掉的那颗照样接得到点击，一点就“按了只停止”）。 */
    if (btn_stop != NULL) {
      widget_set_visible(btn_stop, FALSE);
      widget_set_sensitive(btn_stop, FALSE);
    }
  }
  dlg_fit(dlg);
  widget_on(widget_lookup(dlg, "btn_ok", TRUE), EVT_CLICK, on_stop_ok, d);
  widget_on(widget_lookup(dlg, "btn_cancel", TRUE), EVT_CLICK, on_stop_cancel, d);
}

/* 删之前先看状态：只有一条、而且不在跑 → 直接进回收（不弹确认），靠 F02 撤销；
   多条或含“真在跑” → M02。可逆的动作不该弹确认框。 */
static void delete_or_ask(char** paths, int32_t n) {
  int32_t i, busy = 0;
  if (paths == NULL || n <= 0) return;
  for (i = 0; i < n; i++) {
    if (session_state_auto(paths[i]) == SS_BUSY) busy++;
  }
  if (n == 1 && busy == 0) {
    log_debug("piGui: 单条删除不在跑 → 不弹确认，直接进回收\n");
    do_delete(paths, n);
  } else {
    ask_delete(paths, n);
  }
}

/* 停一个会话的 pi（不动文件、不进撤销栈）。keep_sel=TRUE：多选里停完勾选还在。 */
static void do_stop(char** paths, int32_t n, bool_t keep_sel) {
  int32_t i, stopped = 0, was_idle = 0;
  for (i = 0; i < n; i++) {
    const char* host = session_host_of_path(paths[i]);
    worker_t* w = worker_find_host(paths[i], host);
    if (w == NULL || !pi_is_alive(w->pi)) {
      was_idle++;
      continue;
    }
    log_debug("piGui: 停会话的进程 %s\n", paths[i]);
    worker_close(w);
    stopped++;
  }
  app_logf("步骤：停会话进程 停=%d 本来没开=%d", (int)stopped, (int)was_idle);
  if (a.pi == NULL) set_state(TR("· disconnected"));
  update_header();
  catalog_rescan(); /* 保留折叠状态；内部会 refresh_sidebar_now 重建行 */
  (void)keep_sel;
  sel_refresh(); /* 同步多选条：计数/停止按钮禁用态/工具条显隐 */
  update_side_foot();
  if (stopped > 0) {
    char msg[256];
    tk_snprintf(msg, sizeof(msg), TR("Stopped pi for %d session(s); session files are kept."),
                (int)stopped);
    if (was_idle > 0) {
      sb_t s;
      sb_init(&s);
      sb_append(&s, msg);
      sb_appendf(&s, TR(" (%d were not open)"), (int)was_idle);
      add_system_item(sb_str(&s));
      sb_free(&s);
    } else {
      add_system_item(msg);
    }
  } else {
    add_system_item(TR("The session is not open; nothing to stop."));
  }
}

static void ask_delete(char** paths, int32_t n) {
  widget_t* dlg = NULL;
  del_ctx_t* d = NULL;
  widget_t* btn_ok = NULL;
  widget_t* btn_stop = NULL;
  sb_t s;
  char title[160];
  int32_t i, busy = 0, open = 0;

  if (paths == NULL || n <= 0) return;
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return;

  d = del_ctx_new(paths, n);
  if (d == NULL) {
    window_close(dlg);
    return;
  }
  del_ctx_free(s_del_ctx);
  s_del_ctx = d;

  for (i = 0; i < n; i++) {
    session_state_t st = session_state_auto(paths[i]);
    if (st == SS_BUSY) busy++;
    else if (st != SS_IDLE) open++;
  }
  if (n == 1) {
    char t[256];
    tk_snprintf(title, sizeof(title), TR("Delete \"%s\"?"), (char*)session_title_of(paths[0], t, sizeof(t)));
  } else {
    tk_snprintf(title, sizeof(title), TR("Delete %d sessions?"), (int)n);
  }

  /* 正文就是一份名单（每行带状态词）+ 一行代价说明。回收路径写到会话记录里（那儿还能复制）。
     只有“真在跑”才说会先停：以前拿 pi_is_alive() 当“在跑”，于是只是点开过的会话也被说成在跑。 */
  sb_init(&s);
  session_list_text(&s, paths, n);
  if (busy > 0) {
    sb_append(&s, "\n\n");
    sb_appendf(&s, TR("%d of them are running; stopping will interrupt them."), (int)busy);
  } else {
    sb_append(&s, "\n\n");
    sb_append(&s, TR("They go to the trash folder, not deleted."));
  }
  set_dialog_text(dlg, "lb_title", title);
  set_dialog_text(dlg, "lb_msg", sb_str(&s));
  set_dialog_text(dlg, "btn_ok", TR("Move to trash"));
  sb_free(&s);
  btn_ok = widget_lookup(dlg, "btn_ok", TRUE);
  if (btn_ok != NULL) widget_use_style(btn_ok, "danger"); /* 红实心：破坏性主按钮 */
  btn_stop = widget_lookup(dlg, "btn_stop", TRUE);
  if (btn_stop != NULL) {
    /* 只在“有进程可停”时露出来；从这儿停不再弹第二层确认（一次操作只确认一次）。
       藏起来时还要标成不敏感，否则 AWTK 的命中测试还会把它算进去。 */
    const bool_t can_stop = (open + busy > 0);
    widget_set_visible(btn_stop, can_stop);
    widget_set_sensitive(btn_stop, can_stop);
    set_dialog_text(dlg, "btn_stop", TR("Stop only"));
  }
  dlg_fit(dlg); /* 文案换了再排一次：正文区要长要短都按窗口算 */
  if (btn_ok != NULL) widget_on(btn_ok, EVT_CLICK, on_del_ok, d);
  if (btn_stop != NULL) widget_on(btn_stop, EVT_CLICK, on_del_stop, d);
  widget_on(widget_lookup(dlg, "btn_cancel", TRUE), EVT_CLICK, on_del_cancel, d);
  /* 删除框故意不设默认按钮：Enter 不该把东西删掉（要删得 Tab 到「挪到回收」再 Space）。 */
}

/* 真干活：先停进程，再把文件挪进回收目录，最后重扫侧栏 */
static void do_delete(char** paths, int32_t n) {
  int32_t i, moved = 0, failed = 0, stopped = 0;
  bool_t remote_changed = FALSE;
  char trash[1024];
  char fail_msg[512];
  trash[0] = '\0';
  fail_msg[0] = '\0';

  undo_clear(); /* 「撤销刚才的删除」只记这一批：菜单里那条不该把上一次的也拖进来 */

  for (i = 0; i < n; i++) {
    const char* p = paths[i];
    const char* host = NULL;
    bool_t remote = FALSE;
    worker_t* w = NULL;
    char dst[1024];
    if (p == NULL || *p == '\0') continue;
    host = session_host_of_path(p);
    remote = (host != NULL && host[0] != '\0') ? TRUE : FALSE;
    if (!remote && !path_exists(p)) {
      failed++;
      continue;
    }
    w = worker_find_host(p, host);
    if (w != NULL && pi_is_alive(w->pi)) {
      log_debug("piGui: 删会话前先停它的进程 %s\n", p);
      worker_close(w);
      stopped++;
    }
    if (a.session_path != NULL && path_same(a.session_path, p) && host_same_id(a.session_host, host)) {
      /* 正打开的就是被删的这个：界面回到“没有会话”的样子 */
      TKMEM_FREE(a.session_path);
      a.session_path = NULL;
      TKMEM_FREE(a.session_host);
      a.session_host = NULL;
      TKMEM_FREE(a.session_name);
      a.session_name = NULL;
      tr_clear(&(a.tr));
      a.cur_assistant = NULL;
      a.streaming = FALSE;
      chat_rebuild(&(a.chat));
      update_header();
    }
    dst[0] = '\0';
    if (remote) {
      const remote_host_t* rh = remote_host_find(host);
      char* err = NULL;
      char* rtrash = NULL;
      if (rh != NULL && remote_delete_session(rh, p, &rtrash, &err)) {
        tk_strncpy(dst, rtrash == NULL ? "" : rtrash, sizeof(dst) - 1);
        dst[sizeof(dst) - 1] = '\0';
        moved++;
        undo_add_host(p, dst, host); /* 这一批记下来：右键菜单里有“撤销刚才的删除” */
        remote_catalog_cache_forget_session(p);
        remote_changed = TRUE;
      } else {
        failed++;
        if (fail_msg[0] == '\0') {
          tk_snprintf(fail_msg, sizeof(fail_msg), TR("Could not delete remote session: %s"),
                      err == NULL ? "?" : err);
        }
        log_warn("piGui: 删除远程会话失败 %s: %s\n", p, err == NULL ? "?" : err);
      }
      TKMEM_FREE(rtrash);
      TKMEM_FREE(err);
    } else if (sessions_delete_file(p, dst, sizeof(dst))) {
      moved++;
      undo_add_host(p, dst, NULL); /* 这一批记下来：右键菜单里有“撤销刚才的删除” */
    } else {
      failed++;
    }
    if (dst[0] != '\0' && trash[0] == '\0') {
      /* 报“这一批的目录”（trash/<时间戳>/…），说清这一批都在那儿 */
      char* up1 = path_parent(dst);
      char* up2 = up1 == NULL ? NULL : path_parent(up1);
      tk_snprintf(trash, sizeof(trash), "%s", up2 == NULL ? dst : up2);
      TKMEM_FREE(up1);
      TKMEM_FREE(up2);
    }
  }
  if (remote_changed) remote_catalog_refresh_async();
  app_logf("步骤：删会话 成=%d 败=%d 回收=%s", (int)moved, (int)failed,
           trash[0] == '\0' ? "-" : trash);
  if (moved == 0) undo_clear(); /* 一个都没挪走就别给“撤销”（菜单里那项会是空的） */
  sel_clear();
  s_sel_mode = FALSE;
  catalog_rescan(); /* 删掉的会话从列表消失；保留折叠状态并内部重建行 */
  sel_refresh();    /* 隐藏多选条、回收它占的 34px、还原「Sessions」标题 */
  if (a.pi == NULL) set_state(TR("· disconnected"));
  update_header();
  update_side_foot();

  /* 会话记录只写一句能扫读的：删了谁 / 删了几个。回收目录不写在这儿（太长，
     而且用户要用的是“撤销”不是手动拾文件）；开发日志里有完整路径。 */
  if (moved > 0) {
    sb_t b;
    char who[160];
    sb_init(&b);
    if (moved == 1) {
      /* 名字用会话标题（不是文件名）：删完磁盘上就没有了，所以从 undo 栈里的原路径查 */
      const char* orig = (s_undo_n > 0 && s_undo[0].from != NULL) ? s_undo[0].from : (char*)"?";
      const char* nm = session_title_of(orig, who, sizeof(who));
      sb_appendf(&b, TR("Deleted \"%s\""), (nm == NULL || nm[0] == '\0') ? "?" : nm);
    } else {
      sb_appendf(&b, TR("Deleted %d sessions"), (int)moved);
    }
    if (stopped > 0) sb_append(&b, TR(" · pi closed for it"));
    if (failed > 0) sb_appendf(&b, TR(" (%d could not be deleted)"), (int)failed);
    add_system_item(sb_str(&b));
    undo_bar_show(sb_str(&b)); /* 同句话飘在输入框上面（F02）：十秒、可暂停、可撤销 */
    sb_free(&b);
  } else {
    add_system_item(fail_msg[0] != '\0' ? fail_msg
                                          : TR("Could not delete the session file (is pi still writing it?)"));
  }
}

/* ---------- 右键菜单 ---------- */
static char* s_menu_ids[MAX_ROW_ACT]; /* 跟 s_menu_items 对齐的 id（picker 会带到回调里） */
static int32_t s_menu_x = -1;         /* 右键点在哪（菜单就贴着这点弹出来） */
static int32_t s_menu_y = -1;

/* 菜单项是手建的（不走 dlg_select 那套 picker）：菜单要的是满宽扁平的行 +
   1px 分区线 + 右边一栁等宽快捷键提示；picker 那套 chip 带缝带描边，摆在菜单里就像对话框。
   样式按 Linear.app 的 DESIGN.md：菜单=抬高一层的面板（surface-3 + hairline-strong），
   项只在悬停/选中时着色（rounded.xs 4px）。 */
#define MENU_PAD ((int32_t)(6 * app_scale()))    /* 面板内边距 */
/* 字号：项 17（= 本界面正文档，side_session / 按钮也是 17）、提示和标题 14（小一档）。
   Linear 表里那 13/14px 是网页 CSS 像素，本界面的正文是 17-18，照搬过来菜单就比界面小一圈，
   看着像脚注。这两个值只用来**算菜单宽度**；画出来靠 styles/default.xml 里的
   menuitem* / mhead / mkbd，改字号两边要一起改。 */
#define MENU_FS 16      /* 菜单项字号（100% 基准像素）：跟 styles/default.xml 的 menuitem 一致 */
#define MENU_FS_HINT 12 /* 快捷键提示字号（同上 mkbd） */
#define MENU_ITEM_H ((int32_t)(34 * app_scale())) /* 行高（17px 字 + 上下 8） */
#define MENU_SEP_H ((int32_t)(1 * app_scale()))
#define MENU_SEP_GAP ((int32_t)(4 * app_scale())) /* 分区线上下各留这么多 */
#define MENU_HEAD_H ((int32_t)(22 * app_scale()))

static void menu_focus_set(int32_t to);

/* 灰掉的项点一下：说为什么不能点，菜单不关。 */
static ret_t on_menu_dis(void* ctx, event_t* e) {
  pick_ctx_t* c = (pick_ctx_t*)ctx;
  (void)e;
  if (c != NULL && c->text != NULL && c->text[0] != '\0') {
    log_debug("piGui: 点了禁用的菜单项：%s\n", c->text);
    dialog_toast(c->text, 2500);
  }
  return RET_STOP;
}

/* 键盘 ↑↓ 的高亮：AWTK 的 button 不吃焦点态，只能换样式名画。 */
static void menu_focus_set(int32_t to) {
  int32_t i;
  for (i = 0; i < s_menu_n; i++) {
    widget_t* w = s_menu_w[i];
    const char* st;
    if (w == NULL) continue;
    if (s_menu_dis[i])
      st = "menuitem_dis";
    else if (s_menu_danger[i])
      st = (i == to) ? "menuitem_hd" : "menuitem_d";
    else
      st = (i == to) ? "menuitem_hl" : "menuitem";
    widget_use_style(w, st);
    widget_invalidate_force(w, NULL);
  }
  s_menu_focus = to;
  if (to >= 0 && to < s_menu_n && s_menu_w[to] != NULL && s_pick_sv != NULL) {
    widget_t* it = s_menu_w[to];
    scroll_view_t* sv = (scroll_view_t*)s_pick_sv;
    if (it->y < sv->yoffset)
      scroll_view_set_offset(s_pick_sv, 0, it->y);
    else if (it->y + it->h > sv->yoffset + sv->widget.h)
      scroll_view_set_offset(s_pick_sv, 0, it->y + it->h - sv->widget.h);
  }
}

/* 右键菜单一弹，那行的高亮就没了（看着像“右键按下去选中效果就消失”）：
   AWTK 开窗那段（window_manager_default.c）发现指针不在新窗口里，就给原来悬停的控件补发
   EVT_POINTER_LEAVE——菜单弹在光标右下角，光标本身不算在菜单里，于是侧栏那行立刻变回 normal；
   光标不动就不会再有 POINTER_ENTER，高亮要等下一次鼠标移动才回来。
   修法：菜单开、关时各按当前光标位置走一遍“鼠标进窗口”那条路（AWTK 自己的
   input_device_status_on_pointer_enter），LEAVE/ENTER 由它算。自己直接给那行发 ENTER 不行：
   AWTK 那边记的悬停控件还是空的，下次移动就不会把上一行的悬停态清掉，两行一起亮。 */
static void hover_reapply(void) {
  widget_t* wm = window_manager();
  input_device_status_t* ids = NULL;
  xy_t x = 0, y = 0;

  if (wm == NULL || a.win == NULL) return;
  x = window_manager_get_pointer_x(wm);
  y = window_manager_get_pointer_y(wm);
  ids = window_manager_get_input_device_status(wm);
  if (ids == NULL) return;
  log_debug("piGui: 补悬停：按光标 %d,%d 重算一遍\n", (int)x, (int)y);
  /* AWTK 那段 MOVE 自己有个“位置没变就丢掉”的判断（input_device_status.c 里
     if (evt->x != ids->last_x || evt->y != ids->last_y || ...)）——问题就在于光标没动，
     所以先把记录挪开一格，让它把这一下当真（进去以后它会把 last_x/last_y 写回真位置）。 */
  ids->last_x = x + 1;
  ids->last_y = y;
  input_device_status_on_pointer_enter(ids, a.win, x, y);
}

static ret_t on_menu_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  hover_reapply();
  return RET_OK;
}

static ret_t on_menu_key(void* ctx, event_t* e) {
  key_event_t* k = (key_event_t*)e;
  int32_t dir = 0, step = 0;
  (void)ctx;
  if (k == NULL) return RET_OK;
  if (k->key == TK_KEY_ESCAPE) { /* Esc 就是关掉（不影响多选条/撤销条） */
    if (s_pick_dlg != NULL) window_close(s_pick_dlg);
    s_pick_dlg = NULL;
    s_menu_n = 0;
    s_menu_focus = -1;
    return RET_STOP;
  }
  if (k->key == TK_KEY_DOWN || k->key == TK_KEY_UP) {
    if (s_menu_n <= 0) return RET_STOP;
    dir = (k->key == TK_KEY_DOWN) ? 1 : -1;
    for (step = 1; step <= s_menu_n; step++) {
      int32_t j = (s_menu_focus + dir * step + s_menu_n * 4) % s_menu_n;
      if (!s_menu_dis[j]) {
        menu_focus_set(j);
        return RET_STOP;
      }
    }
    return RET_STOP; /* 全禁用：↑↓ 没东西可选 */
  }
  if (k->key == TK_KEY_RETURN || k->key == TK_KEY_SPACE) {
    if (s_menu_focus >= 0 && s_menu_focus < s_menu_n && s_menu_ctx[s_menu_focus] != NULL) {
      /* 和鼠标那条路走同一个回调（它自己会关菜单）。控件一关就全毁了，
         所以先把索引清掉，别让后面的代码碰到野指针。 */
      pick_ctx_t* c = s_menu_ctx[s_menu_focus];
      s_menu_n = 0;
      s_menu_focus = -1;
      log_debug("piGui: 菜单回车执行 id=%s\n", c->ext_id);
      on_pick_item(c, NULL);
      return RET_STOP;
    }
    return RET_OK;
  }
  return RET_OK;
}

/* 建菜单项。w = 面板宽（算好的）；show_kbd = 要不要给右边那栁快捷键提示
   （长语言德/俄/越文案太长时省略，优先保文案完整）。 */
static void menu_rebuild(bool_t show_kbd) {
  int32_t i, y = 0;
  widget_t* sv = s_pick_sv;
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  s_menu_n = 0;
  s_menu_focus = -1;
  for (i = 0; i < s_row_act_n && s_menu_n < MAX_ROW_ACT; i++) {
    row_act_t* a = &(s_row_act[i]);
    if (tk_str_eq(a->id, "-")) {
      widget_t* sep = view_create(sv, SC(8), y + MENU_SEP_GAP, sv->w - SC(16), MENU_SEP_H);
      if (sep != NULL) {
        widget_set_name(sep, "msep");
        widget_use_style(sep, "msep");
      }
      y += MENU_SEP_H + MENU_SEP_GAP * 2;
      continue;
    }
    {
      widget_t* btn = NULL;
      pick_ctx_t* c = NULL;
      bool_t danger = (a->id[0] == 'd'); /* d1 删这个 / dp 全删 / dd 删选中的 */
      const char* label = s_menu_items[i] == NULL ? (char*)"" : s_menu_items[i];
      btn = button_create(sv, 0, y, sv->w, MENU_ITEM_H);
      if (btn == NULL) continue;
      widget_set_name(btn, "pitem"); /* 测试脚本靠这个名字 + text= 认菜单项 */
      widget_use_style(btn, a->dis ? "menuitem_dis" : (danger ? "menuitem_d" : "menuitem"));
      widget_set_text_utf8(btn, label);
      c = pick_ctx_new(PICK_ROW_MENU, a->id, a->dis ? a->path : label);
      widget_on(btn, EVT_CLICK, a->dis ? on_menu_dis : on_pick_item, c);
      if (show_kbd && a->kbd[0] != '\0') {
        widget_t* lb = label_create(btn, btn->w - SC(96), 0, SC(96) - SC(12), btn->h);
        if (lb != NULL) {
          widget_set_name(lb, "mkbd");
          widget_use_style(lb, "mkbd");
          widget_set_text_utf8(lb, a->kbd);
          widget_set_sensitive(lb, FALSE); /* 得让点击落到行本身 */
        }
      }
      s_menu_w[s_menu_n] = btn;
      s_menu_danger[s_menu_n] = danger ? TRUE : FALSE;
      s_menu_dis[s_menu_n] = a->dis ? TRUE : FALSE;
      s_menu_ctx[s_menu_n] = c;
      s_menu_n++;
      y += MENU_ITEM_H;
    }
  }
  scroll_view_set_virtual_h(sv, y + MENU_PAD);
  widget_invalidate_force(sv, NULL);
}

/* 菜单用 dlg_menu（popup）而不是 dlg_select：列表那种带过滤框，菜单不需要，
 * 而且 popup 有 close_when_click_outside —— 点别处就自己关掉，跟原生右键菜单一样。 */
static void menu_show(const char* title, int32_t n) {
  widget_t* dlg = NULL;
  widget_t* head = NULL;
  int32_t i = 0;
  int32_t w = 0;
  marquee_stop();
  int32_t text_w = 0;  /* 只算文案时需要的宽 */
  int32_t all_w = 0;   /* 文案 + 快捷键提示需要的宽 */
  int32_t h = 0;
  int32_t nitem = 0, nsep = 0;
  int32_t per_col = 0, per_hint = 0; /* 当前字号下一格多少像素（算菜单宽用） */
  int32_t pw = 0, ph = 0, x = 0, y = 0;
  bool_t show_kbd = TRUE;
  bool_t has_head = (title != NULL && title[0] != '\0');

  if (n <= 0) return;
  dlg = open_dialog("dlg_menu");
  if (dlg == NULL) return;
  pick_ctxs_free();
  disable_im_recursive(dlg);
  s_pick_dlg = dlg;
  s_pick_kind = PICK_ROW_MENU;
  s_pick_item_ids = s_menu_ids;
  s_pick_sv = widget_lookup(dlg, "options", TRUE);
  if (s_pick_sv != NULL)
    widget_on(s_pick_sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, s_pick_sv);
  s_pick_filter = NULL; /* 菜单没有过滤框 */
  s_pick_ext_id[0] = '\0';
  s_pick_items = s_menu_items;
  s_pick_items_n = n;

  for (i = 0; i < n; i++) {
    if (tk_str_eq(s_row_act[i].id, "-")) nsep++;
    else nitem++;
  }

  /* 宽：最长那行文案 + 两侧内边距（+ 右边那栁提示）。
     utf8_disp_width：CJK 算两格，一格按当前字号折成像素（latin 平均约 0.6 个字高）。 */
  per_col = (int32_t)((float)font_px(MENU_FS) * 0.6f);
  per_hint = (int32_t)((float)font_px(MENU_FS_HINT) * 0.62f);
  for (i = 0; i < n; i++) {
    int32_t tw, kw;
    if (tk_str_eq(s_row_act[i].id, "-")) continue;
    tw = MENU_PAD * 2 + utf8_disp_width(s_menu_items[i] == NULL ? (char*)"" : s_menu_items[i]) * per_col;
    kw = s_row_act[i].kbd[0] == '\0' ? 0 : (SC(14) + utf8_disp_width(s_row_act[i].kbd) * per_hint);
    if (tw > text_w) text_w = tw;
    if (tw + kw > all_w) all_w = tw + kw;
  }
  pw = dlg->parent == NULL ? SC(1200) : dlg->parent->w;
  ph = dlg->parent == NULL ? SC(800) : dlg->parent->h;
  if (all_w > pw - SC(40)) show_kbd = FALSE; /* 长语言先保文案，提示可省（M01 §8） */
  w = show_kbd ? all_w : text_w;
  if (w < SC(210)) w = SC(210);
  if (w > pw - SC(40)) w = pw - SC(40);
  h = MENU_PAD * 2 + (has_head ? MENU_HEAD_H : 0) + nitem * MENU_ITEM_H +
      nsep * (MENU_SEP_H + MENU_SEP_GAP * 2);
  if (h > ph - SC(40)) h = tk_max(SC(160), ph - SC(40));
  dlg->w = w;
  dlg->h = h;
  {
    /* 尺寸得写进 self_layout 参数里，不然 AWTK 下一轮排布会拿 XML 里那个 180 还原回去
       （实测：菜单算出来 155 高，一闪又变回 216，顶上多出一条空白）。 */
    char wb[24], hb[24];
    tk_snprintf(wb, sizeof(wb), "%d", (int)w);
    tk_snprintf(hb, sizeof(hb), "%d", (int)h);
    if (dlg->self_layout != NULL) widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
  }
  /* 贴着鼠标点；要出界了就往另一边翻（左边放不下就右对齐到点，上下同理） */
  x = s_menu_x + SC(6);
  y = s_menu_y + SC(6);
  if (s_menu_x >= 0) {
    if (x + w > pw - SC(6)) x = s_menu_x - w - SC(6);
    if (y + h > ph - SC(6)) y = s_menu_y - h - SC(6);
  }
  if (x < SC(6)) x = SC(6);
  if (y < SC(6)) y = SC(6);
  widget_move(dlg, x, y);

  /* 标题和项区自己摆（open_dialog 按 XML 缩放过了，这儿按有无标题重算） */
  head = widget_lookup(dlg, "lb_title", TRUE);
  if (head != NULL) {
    set_dialog_text(dlg, "lb_title", has_head ? title : "");
    head->visible = has_head ? TRUE : FALSE;
    /* 顶上那行和下面项的文案左对齐（项是 margin_left=12，标题也走 12 不是 6+12）。
       不对其的话标题会比项一“缩”，看上去像另一个控件（那就是对话框味）。 */
    dlg_pin(head, 0, MENU_PAD, w, MENU_HEAD_H - SC(4));
  }
  if (s_pick_sv != NULL)
    dlg_pin(s_pick_sv, 0, MENU_PAD + (has_head ? MENU_HEAD_H : 0), w,
            h - MENU_PAD * 2 - (has_head ? MENU_HEAD_H : 0));

  menu_rebuild(show_kbd);
  widget_on(dlg, EVT_KEY_DOWN, on_menu_key, NULL);
  widget_on(dlg, EVT_DESTROY, on_menu_destroy, NULL);
  widget_invalidate_force(dlg, NULL);
  log_debug("piGui: 右键菜单 %d 项（%d,%d 处 %dx%d，提示=%d）\n", (int)n, (int)x, (int)y, (int)w,
            (int)h, (int)show_kbd);
  /* 刚开窗，AWTK 已经给光标底下那行发了 LEAVE：补回来，菜单开着期间行保持高亮 */
  hover_reapply();
}

/* ComboBox 风格下拉列表：贴着触发按钮（如底部模型/思考按钮）向上或向下弹出，
 * 点外部或按 Esc 立即关闭，支持滚轮与键盘上下选择，不再弹居中大对话框。 */
static void dropdown_show(widget_t* anchor, char** items, int32_t n, pick_kind_t kind,
                          const char* current) {
  widget_t* dlg = NULL;
  widget_t* head = NULL;
  int32_t i = 0;
  int32_t w = 0, h = 0, y = 0;
  int32_t per_col = 0;
  int32_t pw = 0, ph = 0, px = 0, py = 0;
  int32_t max_h = 0;
  int32_t item_y = 0;
  int32_t cur_idx = -1;
  point_t pt = {0, 0};

  if (anchor == NULL || items == NULL || n <= 0) return;
  marquee_stop();
  dlg = open_dialog("dlg_menu");
  if (dlg == NULL) return;
  pick_ctxs_free();
  disable_im_recursive(dlg);
  s_pick_dlg = dlg;
  s_pick_kind = kind;
  s_pick_item_ids = NULL;
  s_pick_sv = widget_lookup(dlg, "options", TRUE);
  if (s_pick_sv != NULL)
    widget_on(s_pick_sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, s_pick_sv);
  s_pick_filter = NULL;
  s_pick_ext_id[0] = '\0';
  s_pick_items = NULL;
  s_pick_items_n = 0;

  per_col = (int32_t)((float)font_px(MENU_FS) * 0.62f);
  w = anchor->w;
  for (i = 0; i < n; i++) {
    int32_t tw = MENU_PAD * 2 + SC(28) +
                 utf8_disp_width(items[i] == NULL ? "" : items[i]) * per_col;
    if (tw > w) w = tw;
  }
  pw = dlg->parent == NULL ? SC(1200) : dlg->parent->w;
  ph = dlg->parent == NULL ? SC(800) : dlg->parent->h;
  if (w < SC(160)) w = SC(160);
  if (w > pw - SC(24)) w = pw - SC(24);

  max_h = tk_min(SC(340), ph - SC(80));
  if (max_h < SC(120)) max_h = SC(120);
  h = MENU_PAD * 2 + n * MENU_ITEM_H;
  if (h > max_h) h = max_h;

  dlg->w = w;
  dlg->h = h;
  {
    char wb[24], hb[24];
    tk_snprintf(wb, sizeof(wb), "%d", (int)w);
    tk_snprintf(hb, sizeof(hb), "%d", (int)h);
    if (dlg->self_layout != NULL) widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
  }

  widget_to_screen(anchor, &pt);
  px = pt.x;
  /* 优先贴着按钮上方弹出（ComboBox 在底部输入栏），上方不够高再翻到下方 */
  py = pt.y - h - SC(4);
  if (py < SC(8)) py = pt.y + anchor->h + SC(4);
  if (px + w > pw - SC(8)) px = pw - w - SC(8);
  if (px < SC(8)) px = SC(8);
  if (py + h > ph - SC(8)) py = ph - h - SC(8);
  if (py < SC(8)) py = SC(8);
  widget_move(dlg, px, py);

  head = widget_lookup(dlg, "lb_title", TRUE);
  if (head != NULL) {
    head->visible = FALSE;
    widget_set_sensitive(head, FALSE);
  }
  if (s_pick_sv != NULL) {
    dlg_pin(s_pick_sv, 0, MENU_PAD, w, h - MENU_PAD * 2);
    chat_destroy_rows(s_pick_sv);
  }

  s_menu_n = 0;
  s_menu_focus = -1;
  for (i = 0; i < n && s_pick_sv != NULL; i++) {
    const char* raw = items[i] == NULL ? "" : items[i];
    bool_t is_cur = (current != NULL && tk_str_eq(raw, current));
    widget_t* btn = button_create(s_pick_sv, 0, item_y, s_pick_sv->w, MENU_ITEM_H);
    pick_ctx_t* c;
    if (btn == NULL) continue;
    widget_set_name(btn, "pitem");
    widget_use_style(btn, is_cur ? "menuitem_hi" : "menuitem");
    widget_set_prop_bool(btn, WIDGET_PROP_ELLIPSES, TRUE);
    {
      char disp[512];
      tk_snprintf(disp, sizeof(disp), "%s%s", is_cur ? "✓ " : "   ", raw);
      widget_set_text_utf8(btn, disp);
    }
    c = pick_ctx_new(kind, "", raw);
    widget_on(btn, EVT_CLICK, on_pick_item, c);
    if (s_menu_n < MAX_ROW_ACT) {
      s_menu_w[s_menu_n] = btn;
      s_menu_danger[s_menu_n] = FALSE;
      s_menu_dis[s_menu_n] = FALSE;
      s_menu_ctx[s_menu_n] = c;
      if (is_cur) cur_idx = s_menu_n;
      s_menu_n++;
    }
    item_y += MENU_ITEM_H;
  }
  if (s_pick_sv != NULL) {
    widget_t* sb = widget_lookup(s_pick_sv, "scroll_bar", FALSE);
    scroll_view_set_virtual_h(s_pick_sv, item_y + MENU_PAD);
    if (sb != NULL) widget_set_visible(sb, item_y > s_pick_sv->h);
    if (cur_idx >= 0) {
      int32_t target_y = cur_idx * MENU_ITEM_H - s_pick_sv->h / 2 + MENU_ITEM_H / 2;
      if (target_y < 0) target_y = 0;
      if (target_y > item_y - s_pick_sv->h) target_y = tk_max(0, item_y - s_pick_sv->h);
      scroll_view_set_offset(s_pick_sv, 0, target_y);
      s_menu_focus = cur_idx;
    }
  }
  widget_on(dlg, EVT_KEY_DOWN, on_menu_key, NULL);
  widget_on(dlg, EVT_DESTROY, on_menu_destroy, NULL);
  widget_invalidate_force(dlg, NULL);
}

/* 「打开项目文件夹」入口：没有远端主机时直接弹本机选文件夹框；
 * 已配置远端主机时先弹一个右键菜单风格的位置菜单（本机 + 各主机）。 */
static void add_folder_start(void) {
  int32_t n = remote_hosts_count();
  int32_t i;
  if (n <= 0) {
    pick_folder_and_open();
    return;
  }
  row_acts_free();
  menu_add("lf", TR("Local folder…"), NULL, NULL);
  menu_sep();
  for (i = 0; i < n; i++) {
    const remote_host_t* h = remote_host_at(i);
    char id[12];
    if (h == NULL || h->name == NULL || h->name[0] == '\0') continue;
    tk_snprintf(id, sizeof(id), "rh%d", (int)i);
    menu_add(id, h->name, h->name, NULL);
  }
  for (i = 0; i < s_row_act_n; i++) s_menu_ids[i] = s_row_act[i].id;
  {
    point_t pt = {SC(20), SC(50)};
    widget_t* btn = a.win == NULL ? NULL : widget_lookup(a.win, "btn_folder", TRUE);
    if (btn != NULL) {
      pt.x = btn->w;
      pt.y = btn->h / 2;
      widget_to_screen(btn, &pt);
    }
    s_menu_x = pt.x;
    s_menu_y = pt.y;
  }
  log_debug("piGui: 打开文件夹：远端主机 %d 台，弹位置菜单\n", (int)n);
  menu_show(TR("Open project folder"), s_row_act_n);
}

static void collect_project_sessions(const char* dir, const char* host_id, char*** out_paths,
                                     int32_t* out_n) {
  project_t* p = NULL;
  int32_t i = 0;
  char** list = NULL;
  if (out_paths != NULL) *out_paths = NULL;
  if (out_n != NULL) *out_n = 0;
  if (dir == NULL) return;
  p = catalog_find_project_host(&(a.catalog), dir, host_id);
  if (p == NULL || p->n <= 0) return;
  list = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)p->n);
  if (list == NULL) return;
  for (i = 0; i < p->n; i++) {
    if (p->items[i] != NULL && p->items[i]->path != NULL) list[i] = xstrdup(p->items[i]->path);
    else list[i] = NULL;
  }
  if (out_paths != NULL) *out_paths = list;
  else {
    for (i = 0; i < p->n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
  }
  if (out_n != NULL) *out_n = p->n;
}

static void list_menu_for(bool_t on_session, session_info_t* s, project_t* p) {
  int32_t i;
  char buf[128];
  for (i = 0; i < MAX_ROW_ACT; i++) {
    TKMEM_FREE(s_menu_items[i]);
    s_menu_items[i] = NULL;
    s_menu_ids[i] = NULL;
  }
  row_acts_free();

  if (s_undo_n > 0 && s_row_act_n < MAX_ROW_ACT - 5) {
    /* “反悔”那一档放最顶上，和下面的动作隔一条线 */
    tk_snprintf(buf, sizeof(buf), TR("Undo last delete (%d)"), (int)s_undo_n);
    menu_add_kbd("un", buf, NULL, NULL, "Ctrl+Z");
    menu_sep();
  }

  if (on_session && s != NULL) {
    session_state_t st = session_state_host(s->path, s->host_id);
    if (s->path != NULL &&
        (s->host_id == NULL || s->host_id[0] == '\0') && !path_exists(s->path)) {
      /* 文件没了：项留着但灰掉，点一下说为什么（全隐藏的话用户只当菜单坏了） */
      const char* why = TR("The session file is gone.");
      menu_add_dis("op", TR("Open"), why, NULL, "Enter", why);
      menu_sep();
      menu_add_dis("d1", TR("Delete (move to trash)"), why, NULL, "Del", why);
      menu_add_dis("s1", TR("Select sessions to delete…"), why, NULL, "Space", why);
      for (i = 0; i < s_row_act_n; i++) s_menu_ids[i] = s_row_act[i].id;
      return;
    }
    /* 顺序和原型一致：打开 → 停止 → 删除 → 多选（状态不对的项直接不出现在菜单里）。
       项右边那小列是快捷键（Enter / Del / Ctrl+Z），和键盘 ↑↓+Enter 是同一条路。 */
    menu_add_kbd("op", TR("Open"), s->path, NULL, "Enter");
    if (s->host_id == NULL || s->host_id[0] == '\0')
      menu_add_kbd("rn", TR("Rename…"), s->path, NULL, "F2"); /* 远端会话暂不支持改名，不显示误导入口 */
    menu_sep();
    if (st != SS_IDLE) {
      menu_add("st", st == SS_BUSY ? TR("Stop pi (will interrupt this run)") : TR("Stop pi"), s->path,
               NULL);
      menu_sep();
    }
    if (!s_sel_mode) {
      menu_add_kbd("d1", TR("Delete (move to trash)"), s->path, NULL, "Del");
      menu_add("s1", TR("Select sessions to delete…"), s->path, NULL);
    } else {
      if (s_sel_n > 0) {
        tk_snprintf(buf, sizeof(buf), TR("Delete selected (%d)"), (int)s_sel_n);
        menu_add_kbd("dd", buf, NULL, NULL, "Del");
      }
      menu_add("fn", TR("Finish selecting"), NULL, NULL);
    }
  } else if (p != NULL) {
    int32_t alive = 0, i2;
    for (i2 = 0; i2 < p->n; i2++) {
      if (p->items[i2] != NULL &&
          session_state_host(p->items[i2]->path, p->host_id) != SS_IDLE)
        alive++;
    }
    if (alive > 0) {
      tk_snprintf(buf, sizeof(buf), TR("Stop this project's pi (%d)"), (int)alive);
      menu_add("stp", buf, p->host_id, p->dir);
      menu_sep();
    }
    if (!s_sel_mode) {
      if (p->n > 0) {
        tk_snprintf(buf, sizeof(buf), TR("Delete all sessions in this project (%d)"), (int)p->n);
        menu_add_kbd("dp", buf, p->host_id, p->dir, "Del");
      }
      menu_add("sp", TR("Select this project's sessions"), p->host_id, p->dir);
    } else {
      menu_add("sp", TR("Add this project's sessions to the selection"), p->host_id, p->dir);
      if (s_sel_n > 0) {
        tk_snprintf(buf, sizeof(buf), TR("Delete selected (%d)"), (int)s_sel_n);
        menu_add_kbd("dd", buf, NULL, NULL, "Del");
      }
      menu_add("fn", TR("Finish selecting"), NULL, NULL);
    }
  } else {
    /* 侧栏空白处：先是“看”（重扫 / 选项目），再是“删”那一档 */
    menu_add_kbd("rf", TR("Refresh list"), NULL, NULL, "R");
    menu_add_kbd("fo", TR("Open project folder…"), NULL, NULL, "Ctrl+O");
    menu_sep();
    if (!s_sel_mode) {
      menu_add("sm", TR("Select sessions to delete…"), NULL, NULL);
    } else {
      if (s_sel_n > 0) {
        tk_snprintf(buf, sizeof(buf), TR("Delete selected (%d)"), (int)s_sel_n);
        menu_add_kbd("dd", buf, NULL, NULL, "Del");
      }
      menu_add("fn", TR("Finish selecting"), NULL, NULL);
    }
  }
  for (i = 0; i < s_row_act_n; i++) s_menu_ids[i] = s_row_act[i].id;
}

static void row_menu_show(const char* title, bool_t on_session, session_info_t* s, project_t* p) {
  list_menu_for(on_session, s, p);
  if (s_row_act_n <= 0) return;
  menu_show(title, s_row_act_n);
}

/* 聊天区右键菜单要记得鼠标点在哪（选区在不在都靠这两个坐标找那条消息） */
static int32_t s_chat_menu_x = 0;
static int32_t s_chat_menu_y = 0;

/* ==================== 会话改名 ==================== */
static char s_rename_path[1024] = "";

static void rename_commit(void) {
  widget_t* dlg = top_dialog("dlg_input");
  widget_t* ed = dlg == NULL ? NULL : widget_lookup(dlg, "ed_value", TRUE);
  char text[512] = {0};
  char* p = text;
  size_t len;
  if (ed != NULL) widget_get_text_utf8(ed, text, sizeof(text));
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
  len = strlen(p);
  while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t' || p[len - 1] == '\r' || p[len - 1] == '\n')) {
    p[--len] = '\0';
  }
  if (len > 0 && s_rename_path[0] != '\0') {
    if (sessions_rename_file(s_rename_path, p)) {
      session_info_t* s = NULL;
      worker_t* w = worker_find(s_rename_path);
      if (w != NULL && pi_is_alive(w->pi)) {
        cJSON* cmd = cJSON_CreateObject();
        if (cmd != NULL) {
          cJSON_AddStringToObject(cmd, "type", "set_session_name");
          cJSON_AddStringToObject(cmd, "name", p);
          pi_send(w->pi, cmd, "rename");
        }
      }
      if (catalog_find_session(s_rename_path, &s) && s != NULL) {
        TKMEM_FREE(s->title);
        s->title = xstrdup(p);
      }
      if (a.session_path != NULL && path_same(a.session_path, s_rename_path)) {
        TKMEM_FREE(a.session_name);
        a.session_name = xstrdup(p);
        update_header();
      }
      refresh_sidebar_now();
      state_flash(TR("Session renamed"));
    }
  }
  s_rename_path[0] = '\0';
  if (dlg != NULL) window_close(dlg);
}

static ret_t on_rename_ok(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  rename_commit();
  return RET_OK;
}

static ret_t on_rename_cancel(void* ctx, event_t* e) {
  (void)ctx;
  s_rename_path[0] = '\0';
  return on_close_dialog(NULL, e);
}

static ret_t on_rename_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER) {
    rename_commit();
    return RET_STOP;
  }
  if (ke->key == TK_KEY_ESCAPE) {
    widget_t* dlg = top_dialog("dlg_input");
    s_rename_path[0] = '\0';
    if (dlg != NULL) window_close(dlg);
    return RET_STOP;
  }
  return RET_OK;
}

static void rename_session_open(const char* path) {
  session_info_t* s = NULL;
  widget_t* dlg;
  widget_t* ed;
  widget_t* ok_btn;
  widget_t* cancel_btn;
  if (path == NULL || path[0] == '\0') return;
  if (!catalog_find_session(path, &s) || s == NULL) return;
  tk_snprintf(s_rename_path, sizeof(s_rename_path), "%s", path);
  dlg = open_dialog("dlg_input");
  if (dlg == NULL) {
    s_rename_path[0] = '\0';
    return;
  }
  disable_im_recursive(dlg);
  set_dialog_text(dlg, "lb_title", TR("Rename session"));
  ed = widget_lookup(dlg, "ed_value", TRUE);
  if (ed != NULL) {
    if (s->title != NULL && s->title[0] != '\0') widget_set_text_utf8(ed, s->title);
    widget_set_focused(ed, TRUE);
    /* dlg_input 配了 open_im_when_focused="false"，仅设 focused 只接功能键（退格/回车），
     * 必须主动把输入法目标指到 ed，弹窗一开就能直接打字，不用先点一下输入框。 */
    input_method_request(input_method(), ed);
    widget_on(ed, EVT_KEY_DOWN, on_rename_key, NULL);
  }
  ok_btn = widget_lookup(dlg, "btn_ok", TRUE);
  cancel_btn = widget_lookup(dlg, "btn_cancel", TRUE);
  if (ok_btn != NULL) widget_on(ok_btn, EVT_CLICK, on_rename_ok, NULL);
  if (cancel_btn != NULL) widget_on(cancel_btn, EVT_CLICK, on_rename_cancel, NULL);
}

static void row_menu_act(const char* id) {
  row_act_t* act = row_act_find(id);
  if (act == NULL) return;

  if (tk_str_eq(act->id, "op")) {
    /* 右键菜单里也能打开会话（键盘/没准头的时候用） */
    session_info_t* s = NULL;
    if (act->path != NULL && catalog_find_session(act->path, &s) && s != NULL) open_session(s);
  } else if (tk_str_eq(act->id, "rn")) {
    rename_session_open(act->path);
  } else if (tk_str_eq(act->id, "d1")) {
    char* one[1];
    one[0] = act->path;
    delete_or_ask(one, 1);
  } else if (tk_str_eq(act->id, "st")) {
    char* one[1];
    one[0] = act->path;
    if (session_state_auto(act->path) == SS_BUSY)
      ask_stop(one, 1); /* 正在跑 → 要确认（M03） */
    else
      do_stop(one, 1, FALSE); /* 只是开着 → 直接停，没损失 */
  } else if (tk_str_eq(act->id, "stp")) {
    char** list = NULL;
    int32_t n = 0, i = 0, busy = 0;
    collect_project_sessions(act->dir, act->path, &list, &n);
    for (i = 0; i < n; i++) {
      if (session_state_auto(list[i]) == SS_BUSY) busy++;
    }
    if (busy > 0)
      ask_stop(list, n);
    else
      do_stop(list, n, FALSE);
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
  } else if (tk_str_eq(act->id, "s1")) {
    s_sel_mode = TRUE;
    sel_add(act->path);
    sel_refresh();
  } else if (tk_str_eq(act->id, "sm")) {
    s_sel_mode = TRUE;
    sel_refresh();
  } else if (tk_str_eq(act->id, "sp")) {
    char** list = NULL;
    int32_t n = 0, i = 0;
    collect_project_sessions(act->dir, act->path, &list, &n);
    for (i = 0; i < n; i++) sel_add(list[i]);
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
    s_sel_mode = TRUE;
    sel_refresh();
  } else if (tk_str_eq(act->id, "dp")) {
    char** list = NULL;
    int32_t n = 0, i = 0;
    collect_project_sessions(act->dir, act->path, &list, &n);
    if (n > 0) delete_or_ask(list, n);
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
  } else if (tk_str_eq(act->id, "dd")) {
    if (s_sel_n > 0) delete_or_ask(s_sel, s_sel_n);
  } else if (tk_str_eq(act->id, "fn")) {
    s_sel_mode = FALSE;
    sel_clear();
    sel_refresh();
  } else if (tk_str_eq(act->id, "un")) {
    undo_last_delete();
  } else if (tk_str_eq(act->id, "rf")) {
    catalog_rescan();
  } else if (tk_str_eq(act->id, "fo")) {
    add_folder_start();
  } else if (tk_str_eq(act->id, "lf")) {
    pick_folder_and_open();
  } else if (act->id[0] == 'r' && act->id[1] == 'h') {
    remote_folder_open(act->path);
  } else if (tk_str_eq(act->id, "cc")) {
    /* 聊天区右键：复制拖选的那段 */
    if (chat_copy_selection(&a.chat)) state_flash(TR("Copied to clipboard"));
  } else if (tk_str_eq(act->id, "cm")) {
    /* 聊天区右键：复制鼠标点所在那条消息的原文 */
    if (chat_copy_message_at(&a.chat, s_chat_menu_x, s_chat_menu_y)) {
      state_flash(TR("Copied to clipboard"));
    } else {
      log_debug("piGui: 右键复制整条：这点没落在任何消息上\n");
    }
  }
}

/* ==================== 聊天区右键：复制 ====================
 * 这份 AWTK 里 SDL 的右键是 EVT_CONTEXT_MENU（main_loop_sdl.c 里右键抬起时发，
 * 是个 pointer_event_t，带窗口坐标），会往下找到最里面的控件再往上冒，
 * 挂在 sv_chat 上就能收到（行、代码块都不管这个事件）。
 * 选区不会被弄掉：右键不产生 pointer 按下，不会触发“点空白处清选区”。
 */
static ret_t on_chat_context(void* ctx, event_t* e) {
  pointer_event_t* pe = pointer_event_cast(e);
  int32_t i;
  (void)ctx;
  row_acts_free();
  if (chat_has_selection(&a.chat)) menu_add_kbd("cc", TR("Copy selection"), NULL, NULL, "Ctrl+C");
  menu_add("cm", TR("Copy message"), NULL, NULL);
  if (pe != NULL) {
    s_chat_menu_x = (int32_t)pe->x;
    s_chat_menu_y = (int32_t)pe->y;
    s_menu_x = s_chat_menu_x;
    s_menu_y = s_chat_menu_y;
  }
  log_debug("piGui: 聊天区右键菜单 x=%d y=%d 有选区=%d\n", s_chat_menu_x, s_chat_menu_y,
            (int)chat_has_selection(&a.chat));
  /* 键盘 ↑↓ 走菜单靠这张 id 表（侧栏那个菜单在 list_menu_for 里填，这里自己填） */
  for (i = 0; i < s_row_act_n; i++) s_menu_ids[i] = s_row_act[i].id;
  menu_show("", s_row_act_n);
  return RET_STOP;
}

static ret_t on_session_context(void* ctx, event_t* e) {
  session_info_t* s = ev_session(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (e != NULL) {
    pointer_event_t* p = (pointer_event_t*)e;
    s_menu_x = p->x;
    s_menu_y = p->y;
  }
  if (s == NULL) return RET_OK;
  log_debug("piGui: 右键会话行 %s\n", s->path == NULL ? "?" : s->path);
  /* 菜单顶上那行用会话标题；没标题就用和侧栅一样的“（无标题会话）”，
     不要拿文件名（那边写的是 (untitled session)，两处不一致会让人以为是两个东西） */
  {
    const char* ht = (s->title != NULL && s->title[0] != '\0') ? s->title : TR("(untitled session)");
    row_menu_show(ht, TRUE, s, NULL);
  }
  return RET_STOP;
}

static ret_t on_project_context(void* ctx, event_t* e) {
  project_t* p = ev_project(e); /* 不用 ctx：重扫后那是废指针 */
  (void)ctx;
  if (e != NULL) {
    pointer_event_t* pe = (pointer_event_t*)e;
    s_menu_x = pe->x;
    s_menu_y = pe->y;
  }
  if (p == NULL) return RET_OK;
  log_debug("piGui: 右键项目行 %s（会话 %d 个）\n", p->name == NULL ? "?" : p->name, (int)p->n);
  row_menu_show(p->name == NULL ? TR("Project") : p->name, FALSE, NULL, p);
  return RET_STOP;
}

static ret_t on_side_context(void* ctx, event_t* e) {
  (void)ctx;
  if (e != NULL) {
    pointer_event_t* p = (pointer_event_t*)e;
    s_menu_x = p->x;
    s_menu_y = p->y;
  }
  log_debug("piGui: 右键侧栏空白处\n");
  row_menu_show(TR("Sessions"), FALSE, NULL, NULL);
  return RET_STOP;
}

/* 鼠标正按在侧栏里（正在点会话行/拖滚动条）时不要重建行：list_item 靠根下时的 pressed
   标记发 EVT_CLICK，控件在按下和抬起之间被销毁，这次点击就丢了。 */
static bool_t sidebar_pointer_pressed(void) {
  widget_t* wm = window_manager();
  input_device_status_t* ids = NULL;
  widget_t* t = NULL;
  if (a.win == NULL || a.sv_sessions == NULL || wm == NULL) return FALSE;
  ids = window_manager_get_input_device_status(wm);
  if (ids == NULL || !ids->pressed) return FALSE;
  t = widget_find_target(a.win, window_manager_get_pointer_x(wm), window_manager_get_pointer_y(wm));
  while (t != NULL) {
    if (t == a.sv_sessions) return TRUE;
    t = t->parent;
  }
  return FALSE;
}

static void refresh_sidebar_now(void) {
  int32_t y = 4;
  int32_t i;
  int32_t row_no = 0; /* PIGUI_ROWS=1 时打出来，测试钩子按这个编号点行 */
  int32_t keep_off = 0;
  widget_t* sv = a.sv_sessions;
  widget_t* cur_row = NULL;
  widget_t* fl = widget_lookup(a.win, "filter", TRUE);
  if (sv == NULL) return;
  if (sidebar_pointer_pressed()) {
    a.sidebar_dirty = TRUE; /* 抬手后再重建 */
    return;
  }
  marquee_stop(); /* 销毁行控件前先停跑马灯，避免 s_mq_lb 悬空 */
  if (fl != NULL) {
    char buf[256] = {0};
    widget_get_text_utf8(fl, buf, sizeof(buf));
    TKMEM_FREE(a.filter_text);
    a.filter_text = xstrdup(buf);
  }

  /* 先把读到的滚动位置存下：chat_destroy_rows 把子控件全拆掉后，AWTK 排版时会把
   * virtual_h 重算成“没内容”（=sv->h），yoffset 当场被限到 0（scroll_view.c:119-122）——
   * 就是「长列表里勾一下，列表跳到开头」。重建完再按存下的位置装回去。 */
  {
    keep_off = (int32_t)SCROLL_VIEW(sv)->yoffset;
  }
  chat_destroy_rows(sv);

  /* 本机区域 */
  sidebar_add_section_label(sv, &y, TR("Local"));
  for (i = 0; i < a.catalog.n; i++) {
    project_t* p = a.catalog.v[i];
    if (p->host_id != NULL && p->host_id[0] != '\0') continue;
    sidebar_add_project_entries(sv, &y, &row_no, p, &cur_row, FALSE);
  }
  /* 再按远端主机分组：每个主机一个独立工作区容器（底色/边框/左强调条），内部标题 + 项目/会话 */
  {
    bool_t any_remote = FALSE;
    int32_t first_group = TRUE;
    for (i = 0; i < a.catalog.n; i++) {
      project_t* p = a.catalog.v[i];
      int32_t k;
      bool_t seen = FALSE;
      if (p->host_id == NULL || p->host_id[0] == '\0') continue;
      if (!any_remote) {
        any_remote = TRUE;
        y += SC(8);
        sidebar_add_section_label_style(sv, &y, TR("Remote hosts"), "side_section_remote");
        y += SC(2);
      }
      for (k = 0; k < i; k++) {
        project_t* prev = a.catalog.v[k];
        if (prev->host_id != NULL && tk_str_eq(prev->host_id, p->host_id)) {
          seen = TRUE;
          break;
        }
      }
      if (seen) continue;
      if (!first_group) y += SC(8);
      first_group = FALSE;
      {
        int32_t gy = y;
        widget_t* panel = sidebar_add_remote_panel(sv, gy);
        y += SC(4); /* 容器顶部内边距 */
        sidebar_add_remote_host_header(sv, &y, p->host_id);
        if (!remote_host_is_collapsed(p->host_id)) {
          for (k = 0; k < a.catalog.n; k++) {
            project_t* q = a.catalog.v[k];
            if (q->host_id == NULL || !tk_str_eq(q->host_id, p->host_id)) continue;
            sidebar_add_project_entries(sv, &y, &row_no, q, &cur_row, TRUE);
          }
        }
        sidebar_finish_remote_panel(panel, gy, y - gy);
      }
    }
  }

  update_side_foot();

  scroll_view_set_virtual_h(sv, y + 10);

  /* 重建前读到哪儿，重建后还在那儿（删一条之后不会整列跳回开头） */
  if (keep_off > y + 10 - sv->h) keep_off = tk_max(0, y + 10 - sv->h);
  if (keep_off != (int32_t)SCROLL_VIEW(sv)->yoffset) scroll_view_set_offset(sv, 0, keep_off);

  /* 只有真的是“刚打开/切了会话”才把当前会话行滚进可视区。
     以前每次刷新都滚：多选模式下点一下勾也要刷新，列表就跳到当前会话那行（长列表里
     当前会话基本在顶上）——看上去就是“选中一次刷新一次、还跳到开头”。 */
  if (a.side_focus_row && cur_row != NULL && cur_row->parent == sv) {
    int32_t off = (int32_t)SCROLL_VIEW(sv)->yoffset;
    if (cur_row->y < off) {
      scroll_view_set_offset(sv, 0, cur_row->y - 6);
    } else if (cur_row->y + cur_row->h > off + sv->h) {
      scroll_view_set_offset(sv, 0, cur_row->y + cur_row->h - sv->h);
    }
  }

  a.side_focus_row = FALSE;
  sv_sync_bar(sv, y + 10); /* 行多了要告诉滚动条现在多高，不然滑块位置不对 */
  style_scale_apply_tree(sv); /* 侧栏行是动态建的，字号得按当前比例盖一遍 */
  widget_invalidate_force(sv, NULL);
  a.sidebar_dirty = FALSE;
}

static void catalog_rescan(void) {
  typedef struct _kept_proj_t {
    char* dir;
    char* host;
    bool_t added;
    bool_t collapsed;
  } kept_proj_t;
  int32_t i;
  kept_proj_t* kept = NULL;
  int32_t n_kept = 0;

  /* 保留用户手动添加的项目 + 所有项目的折叠状态（本机/远端）：
     - 刚选的新远程文件夹还没有会话，远端缓存里暂时没有它，不保留就会掉出侧栏；
     - 重扫时把 collapsed 也带上：否则点了折叠还没等下一次刷新（远端会话未落盘时的补扫等）
       状态就被重置成展开，表现为“其他文件夹折叠不了”。已删除的远端主机不再保留。 */
  for (i = 0; i < a.catalog.n; i++) {
    project_t* p = a.catalog.v[i];
    bool_t remote = (p->host_id != NULL && p->host_id[0] != '\0') ? TRUE : FALSE;
    if ((p->added || p->collapsed) && (!remote || remote_host_find(p->host_id) != NULL)) n_kept++;
  }
  if (n_kept > 0) {
    kept = (kept_proj_t*)TKMEM_ZALLOCN(kept_proj_t, n_kept);
    for (i = 0, n_kept = 0; i < a.catalog.n; i++) {
      project_t* p = a.catalog.v[i];
      bool_t remote = (p->host_id != NULL && p->host_id[0] != '\0') ? TRUE : FALSE;
      if ((p->added || p->collapsed) && (!remote || remote_host_find(p->host_id) != NULL)) {
        kept[n_kept].dir = xstrdup(p->dir);
        kept[n_kept].host = remote ? xstrdup(p->host_id) : NULL;
        kept[n_kept].added = p->added;
        kept[n_kept].collapsed = p->collapsed;
        n_kept++;
      }
    }
  }

  /* 不在 scan 这里销毁行：refresh_sidebar_now 会销毁重建；若此刻鼠标正按在行上，
     它会延后一拍，旧行靠 spath 属性还能查新 catalog，不能先把行拆掉 */
  catalog_free(&(a.catalog));
  catalog_init(&(a.catalog));
  catalog_scan(&(a.catalog));
  catalog_merge_remote_cache(&(a.catalog));
  for (i = 0; i < n_kept; i++) {
    project_t* p = catalog_find_project_host(&(a.catalog), kept[i].dir, kept[i].host);
    if (p == NULL && kept[i].added)
      p = catalog_add_project_host(&(a.catalog), kept[i].dir, kept[i].host);
    if (p != NULL) {
      if (kept[i].added) p->added = TRUE;
      if (kept[i].collapsed) p->collapsed = TRUE;
    }
    TKMEM_FREE(kept[i].dir);
    TKMEM_FREE(kept[i].host);
  }
  TKMEM_FREE(kept);
  refresh_sidebar_now();
}

/* ------------------------------------------------------------ 输入区 */

static void get_input_text(sb_t* out) {
  static char buf[INPUT_BUF];
  if (a.input == NULL) return;
  widget_get_text_utf8(a.input, buf, sizeof(buf));
  sb_set(out, buf);
}

static void clear_input(void) {
  if (a.input != NULL) widget_set_text_utf8(a.input, "");
}

/* ------------------------------------------------------------ 输入框 @文件补全 */

#define MENTION_SHOW_MAX 60
#define MENTION_VISIBLE_ROWS 7

typedef struct _mention_job_t {
  char* cwd;
  mention_index_t idx;
  tk_mutex_t* mu;
  tk_thread_t* th;
  volatile int32_t cancel;
  bool_t done;
} mention_job_t;

static widget_t* s_wMention = NULL;
static widget_t* s_mention_sv = NULL;
static widget_t* s_mention_rows[MENTION_SHOW_MAX];
static int32_t s_mention_rows_n = 0;
static mention_token_t s_mention_tok;
static bool_t s_mention_active = FALSE;
static bool_t s_mention_suppress = FALSE;
static bool_t s_mention_updating = FALSE;
static int32_t s_mention_sel = 0;
static mention_suggestion_t s_mention_sugs[MENTION_SHOW_MAX];
static int32_t s_mention_sugs_n = 0;
static char s_mention_last_query[MENTION_QUERY_MAX] = "";
static mention_index_t s_mention_cache;
static char* s_mention_cache_cwd = NULL;
static bool_t s_mention_cache_ready = FALSE;
static mention_job_t* s_mention_job = NULL;

static void mention_sync(void);
static void mention_accept(void);

static void* mention_scan_thread(void* ctx) {
  mention_job_t* j = (mention_job_t*)ctx;
  mention_scan(&j->idx, j->cwd, MENTION_SCAN_MAX, &j->cancel);
  tk_mutex_lock(j->mu);
  j->done = TRUE;
  tk_mutex_unlock(j->mu);
  return NULL;
}

static void mention_job_free(mention_job_t* j, bool_t cancel) {
  if (j == NULL) return;
  if (j->th != NULL) {
    if (cancel) j->cancel = 1;
    tk_thread_join(j->th);
    tk_thread_destroy(j->th);
    j->th = NULL;
  }
  mention_index_free(&j->idx);
  TKMEM_FREE(j->cwd);
  if (j->mu != NULL) tk_mutex_destroy(j->mu);
  TKMEM_FREE(j);
}

static void mention_scan_cancel(void) {
  if (s_mention_job != NULL) {
    mention_job_t* j = s_mention_job;
    s_mention_job = NULL;
    mention_job_free(j, TRUE);
  }
}

static void mention_start_scan(const char* cwd) {
  mention_job_t* j;
  if (cwd == NULL || cwd[0] == '\0') return;
  mention_scan_cancel();
  j = TKMEM_ZALLOC(mention_job_t);
  if (j == NULL) return;
  mention_index_init(&j->idx);
  j->cwd = xstrdup(cwd);
  j->mu = tk_mutex_create();
  if (j->cwd == NULL || j->mu == NULL) {
    mention_job_free(j, FALSE);
    return;
  }
  j->th = tk_thread_create(mention_scan_thread, j);
  if (j->th == NULL || tk_thread_start(j->th) != RET_OK) {
    mention_job_free(j, FALSE);
    return;
  }
  s_mention_job = j;
}

static void mention_ensure_cache(void) {
  const char* cwd = a.cwd;
  if (cwd == NULL || cwd[0] == '\0') return;
  if (s_mention_cache_ready && s_mention_cache_cwd != NULL &&
      path_same(cwd, s_mention_cache_cwd))
    return;
  if (s_mention_job != NULL && s_mention_job->cwd != NULL &&
      path_same(cwd, s_mention_job->cwd))
    return;
  mention_index_free(&s_mention_cache);
  TKMEM_FREE(s_mention_cache_cwd);
  s_mention_cache_cwd = NULL;
  s_mention_cache_ready = FALSE;
  mention_start_scan(cwd);
}

static void mention_poll_scan(void) {
  bool_t done = FALSE;
  mention_job_t* j;
  if (s_mention_job == NULL) return;
  j = s_mention_job;
  tk_mutex_lock(j->mu);
  done = j->done;
  tk_mutex_unlock(j->mu);
  if (!done) return;
  s_mention_job = NULL;
  if (j->th != NULL) {
    tk_thread_join(j->th);
    tk_thread_destroy(j->th);
    j->th = NULL;
  }
  if (!j->cancel && a.cwd != NULL && j->cwd != NULL && path_same(a.cwd, j->cwd)) {
    mention_index_free(&s_mention_cache);
    s_mention_cache = j->idx;
    mention_index_init(&j->idx);
    TKMEM_FREE(s_mention_cache_cwd);
    s_mention_cache_cwd = xstrdup(j->cwd);
    s_mention_cache_ready = TRUE;
    if (s_mention_active) mention_sync();
  }
  mention_job_free(j, FALSE);
}

static void widget_origin_in_win(widget_t* w, widget_t* root, int32_t* ox, int32_t* oy) {
  int32_t x = 0, y = 0;
  widget_t* p = w;
  while (p != NULL && p != root) {
    x += p->x;
    y += p->y;
    p = p->parent;
  }
  if (ox != NULL) *ox = x;
  if (oy != NULL) *oy = y;
}

static void mention_popup_ensure(void) {
  if (s_wMention != NULL || a.win == NULL) return;
  s_wMention = view_create(a.win, 0, 0, SC(420), SC(210));
  if (s_wMention == NULL) return;
  widget_set_name(s_wMention, "mention_popup");
  widget_use_style(s_wMention, "mention_menu");
  widget_set_prop_bool(s_wMention, WIDGET_PROP_FOCUSABLE, FALSE);
  s_mention_sv = scroll_view_create(s_wMention, SC(4), SC(4), SC(412), SC(202));
  if (s_mention_sv != NULL) {
    widget_set_name(s_mention_sv, "mention_list");
    widget_on(s_mention_sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, s_mention_sv);
  }
  widget_set_visible(s_wMention, FALSE);
  style_scale_apply_tree(s_wMention);
}

static void mention_popup_hide(void) {
  if (s_wMention != NULL) widget_set_visible(s_wMention, FALSE);
  s_mention_sugs_n = 0;
  s_mention_rows_n = 0;
}

static void mention_relayout(void) {
  int32_t ix = 0, iy = 0;
  int32_t pw, ph, x, y, row_h, rows;
  if (s_wMention == NULL || a.win == NULL || a.input == NULL || !s_wMention->visible) return;
  widget_origin_in_win(a.input, a.win, &ix, &iy);
  row_h = SC(28);
  rows = s_mention_sugs_n > MENTION_VISIBLE_ROWS ? MENTION_VISIBLE_ROWS : s_mention_sugs_n;
  if (rows < 1) rows = 1;
  pw = a.input->w + SC(24);
  if (pw < SC(260)) pw = SC(260);
  if (pw > SC(560)) pw = SC(560);
  if (pw > a.win->w - SC(16)) pw = a.win->w - SC(16);
  ph = rows * row_h + SC(8);
  x = ix - SC(12);
  if (x < SC(8)) x = SC(8);
  if (x + pw > a.win->w - SC(8)) x = a.win->w - pw - SC(8);
  y = iy - ph - SC(6);
  if (y < SC(8)) y = iy + a.input->h + SC(6);
  if (y + ph > a.win->h - SC(8)) y = a.win->h - ph - SC(8);
  if (y < SC(8)) y = SC(8);
  widget_move_resize(s_wMention, x, y, pw, ph);
  if (s_mention_sv != NULL) widget_move_resize(s_mention_sv, SC(4), SC(4), pw - SC(8), ph - SC(8));
}

static void mention_repaint_selection(void) {
  int32_t i;
  int32_t row_h = SC(28);
  for (i = 0; i < s_mention_rows_n; i++) {
    if (s_mention_rows[i] == NULL) continue;
    widget_use_style(s_mention_rows[i], i == s_mention_sel ? "menuitem_hl" : "menuitem");
    widget_invalidate_force(s_mention_rows[i], NULL);
  }
  if (s_mention_sv != NULL && s_mention_rows_n > 0) {
    int32_t off = (int32_t)SCROLL_VIEW(s_mention_sv)->yoffset;
    int32_t top = s_mention_sel * row_h;
    int32_t bottom = top + row_h;
    if (top < off) {
      scroll_view_set_offset(s_mention_sv, 0, top);
    } else if (bottom > off + s_mention_sv->h) {
      scroll_view_set_offset(s_mention_sv, 0, bottom - s_mention_sv->h);
    }
  }
}

static ret_t on_mention_item_click(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  if (idx >= 0 && idx < s_mention_sugs_n) {
    s_mention_sel = idx;
    mention_accept();
  }
  return RET_STOP;
}

static void mention_popup_rebuild(void) {
  int32_t i, y = 0;
  int32_t row_h = SC(28);
  mention_popup_ensure();
  if (s_wMention == NULL || s_mention_sv == NULL) return;
  if (s_mention_sel >= s_mention_sugs_n) s_mention_sel = 0;
  if (s_mention_sel < 0) s_mention_sel = 0;
  chat_destroy_rows(s_mention_sv);
  s_mention_rows_n = 0;
  memset(s_mention_rows, 0, sizeof(s_mention_rows));
  for (i = 0; i < s_mention_sugs_n && i < MENTION_SHOW_MAX; i++) {
    char disp[1024];
    widget_t* btn;
    tk_snprintf(disp, sizeof(disp), "%s%s", s_mention_sugs[i].path,
                s_mention_sugs[i].is_dir ? "/" : "");
    btn = button_create(s_mention_sv, 0, y, s_mention_sv->w, row_h);
    if (btn == NULL) continue;
    widget_set_name(btn, "mitem");
    widget_use_style(btn, i == s_mention_sel ? "menuitem_hl" : "menuitem");
    widget_set_prop_bool(btn, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
    widget_set_text_utf8(btn, disp);
    widget_on(btn, EVT_CLICK, on_mention_item_click, (void*)(intptr_t)i);
    s_mention_rows[s_mention_rows_n++] = btn;
    y += row_h;
  }
  scroll_view_set_virtual_h(s_mention_sv, y + SC(4));
  widget_set_visible(s_wMention, TRUE);
  mention_relayout();
  mention_repaint_selection();
  style_scale_apply_tree(s_wMention);
  widget_invalidate_force(s_wMention, NULL);
}

static void mention_sync(void) {
  sb_t text;
  uint32_t cursor_w;
  uint32_t cursor_byte = 0;
  mention_token_t tok;
  int32_t n;
  if (a.input == NULL || s_mention_updating) return;
  if (s_mention_suppress) {
    mention_popup_hide();
    return;
  }
  sb_init(&text);
  get_input_text(&text);
  cursor_w = mledit_get_cursor(a.input);
  if (cursor_w > a.input->text.size) cursor_w = a.input->text.size;
  if (cursor_w > 0) {
    char* pref = tk_utf8_dup_utf16(a.input->text.str, (int32_t)cursor_w);
    if (pref != NULL) {
      cursor_byte = (uint32_t)strlen(pref);
      TKMEM_FREE(pref);
    }
  }
  if (cursor_byte > text.len) cursor_byte = (uint32_t)text.len;
  if (!mention_token_parse(sb_str(&text), cursor_byte, &tok)) {
    sb_free(&text);
    s_mention_active = FALSE;
    s_mention_last_query[0] = '\0';
    mention_popup_hide();
    return;
  }
  s_mention_tok = tok;
  s_mention_active = TRUE;
  if (!tk_str_eq(s_mention_last_query, tok.query)) {
    tk_strncpy(s_mention_last_query, tok.query, sizeof(s_mention_last_query) - 1);
    s_mention_sel = 0;
  }
  sb_free(&text);
  mention_ensure_cache();
  if (!s_mention_cache_ready || s_mention_cache_cwd == NULL || a.cwd == NULL ||
      !path_same(a.cwd, s_mention_cache_cwd)) {
    mention_popup_hide();
    return;
  }
  n = mention_filter(&s_mention_cache, s_mention_tok.query, s_mention_sugs, MENTION_SHOW_MAX);
  if (n <= 0) {
    mention_popup_hide();
    return;
  }
  s_mention_sugs_n = n;
  if (s_mention_sel >= n) s_mention_sel = 0;
  mention_popup_rebuild();
}

static void mention_accept(void) {
  mention_suggestion_t sug;
  char comp[1024];
  sb_t old;
  sb_t neu;
  uint32_t at, end, new_cursor_byte;
  uint32_t new_cursor_w;
  int32_t comp_len;
  wstr_t ws;
  if (!s_mention_active || s_mention_sugs_n <= 0 || s_mention_sel < 0 ||
      s_mention_sel >= s_mention_sugs_n || a.input == NULL)
    return;
  sug = s_mention_sugs[s_mention_sel];
  comp_len = mention_build_completion(sug.path, sug.is_dir, s_mention_tok.quoted, comp,
                                      (int32_t)sizeof(comp));
  if (comp_len <= 0) return;
  sb_init(&old);
  get_input_text(&old);
  at = s_mention_tok.at_byte;
  end = s_mention_tok.cursor_byte;
  if (at > old.len) at = (uint32_t)old.len;
  if (end > old.len) end = (uint32_t)old.len;
  if (end < at) end = at;
  if (s_mention_tok.quoted && end < old.len && old.p[end] == '"') end++;
  sb_init(&neu);
  sb_append_n(&neu, sb_str(&old), at);
  sb_append(&neu, comp);
  if (end < old.len) sb_append(&neu, sb_str(&old) + end);
  new_cursor_byte = at + (uint32_t)comp_len;
  wstr_init(&ws, 0);
  wstr_set_utf8_with_len(&ws, sb_str(&neu), new_cursor_byte);
  new_cursor_w = ws.size;
  wstr_reset(&ws);
  s_mention_updating = TRUE;
  widget_set_text_utf8(a.input, sb_str(&neu));
  mledit_set_cursor(a.input, new_cursor_w);
  s_mention_updating = FALSE;
  sb_free(&neu);
  sb_free(&old);
  s_mention_suppress = FALSE;
  s_mention_sel = 0;
  widget_set_focused(a.input, TRUE);
  mention_sync();
}

static bool_t mention_handle_key(key_event_t* evt) {
  if (evt == NULL || !s_mention_active || s_wMention == NULL || !s_wMention->visible ||
      s_mention_sugs_n <= 0)
    return FALSE;
  if (evt->key == TK_KEY_UP || evt->key == TK_KEY_DOWN) {
    if (s_mention_sugs_n > 1) {
      if (evt->key == TK_KEY_UP)
        s_mention_sel = s_mention_sel <= 0 ? s_mention_sugs_n - 1 : s_mention_sel - 1;
      else
        s_mention_sel = s_mention_sel + 1 >= s_mention_sugs_n ? 0 : s_mention_sel + 1;
      mention_repaint_selection();
    }
    return TRUE;
  }
  if (evt->key == TK_KEY_TAB) {
    mention_accept();
    return TRUE;
  }
  if (evt->key == TK_KEY_RETURN && !evt->shift) {
    mention_accept();
    return TRUE;
  }
  if (evt->key == TK_KEY_ESCAPE) {
    s_mention_suppress = TRUE;
    s_mention_active = FALSE;
    mention_popup_hide();
    return TRUE;
  }
  return FALSE;
}

static ret_t on_input_value_changed(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_mention_updating) return RET_OK;
  s_mention_suppress = FALSE;
  mention_sync();
  return RET_OK;
}

static ret_t on_input_key_up_mention(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_mention_updating) return RET_OK;
  if (!s_mention_suppress) mention_sync();
  return RET_OK;
}

static void mention_shutdown(void) {
  mention_scan_cancel();
  mention_index_free(&s_mention_cache);
  TKMEM_FREE(s_mention_cache_cwd);
  s_mention_cache_cwd = NULL;
  s_mention_cache_ready = FALSE;
  s_mention_active = FALSE;
  s_mention_sugs_n = 0;
  s_mention_rows_n = 0;
  s_wMention = NULL;
  s_mention_sv = NULL;
}

/* ------------------------------------------------------------ 附件 */

static bool_t ext_is_image(const char* path) {
  return mime_from_ext(path) != NULL ? TRUE : FALSE;
}

/* ---- 输入区里的附件图标条 ----
 * 以前只用一个 label 把文件名拼成一行；现在一个附件一个图标（图片优先画缩略图，其它文件用 📄），
 * 鼠标移上去右上角冒出 ×，点 × 只去掉这一个（不用“全部清除”）。
 * 图标条挂在 composer 里输入框上方；composer 会因它变高（见 relayout_window）。 */
#define ATT_CHIP_BASE 38

/* 按路径删：点击时记下的下标等到 idle 里可能已经过期（同一拍点了两个 ×、
   或中间列表变了），用路径找才不会删错。 */
static void att_remove_path(const char* path) {
  int32_t i;
  if (path == NULL || path[0] == '\0') return;
  for (i = 0; i < a.n_attach; i++) {
    if (a.attach[i].path != NULL && tk_str_eq(a.attach[i].path, path)) break;
  }
  if (i >= a.n_attach) return;
  TKMEM_FREE(a.attach[i].path);
  for (; i + 1 < a.n_attach; i++) a.attach[i] = a.attach[i + 1];
  a.n_attach--;
  memset(&a.attach[a.n_attach], 0, sizeof(a.attach[0]));
  update_attach_ui();
}

static ret_t att_close_idle(const idle_info_t* info) {
  char* path = (char*)info->ctx;
  att_remove_path(path);
  TKMEM_FREE(path);
  return RET_REMOVE;
}

/* 附件图标：缩略图/图标 + 悬停时右上角画一个红色 × （自绘，不用子按钮：
   子按钮显隐在 GPU 的离屏快照/缓存下刷不稳，而且 ≤38px 的小方块里命中/失焦都别扭）。
   点在 × 那一块上就删这个附件（下一拍删，别在派发里拆自己）。 */
static void att_chip_badge_rect(widget_t* chip, int32_t* bx, int32_t* by, int32_t* bs) {
  int32_t b = SC(18);
  *bs = b;
  *bx = chip->w - b - SC(1);
  *by = SC(1);
}

static ret_t on_att_chip_paint(void* ctx, event_t* e) {
  widget_t* chip = WIDGET(e->target);
  paint_event_t* pe = paint_event_cast(e);
  canvas_t* c = pe == NULL ? NULL : pe->c;
  const char* path;
  (void)ctx;
  if (chip == NULL || c == NULL) return RET_OK;
  path = widget_get_prop_str(chip, "imgpath", NULL);
  if (path != NULL) {
    bitmap_t* bmp = img_file_bitmap(path, NULL, NULL);
    int32_t pad = SC(3);
    if (bmp != NULL && chip->w > 2 * pad && chip->h > 2 * pad)
      img_draw_fit(c, bmp, pad, pad, chip->w - 2 * pad, chip->h - 2 * pad, FALSE);
  }
  if (widget_get_prop_bool(chip, "hover", FALSE)) {
    int32_t bx = 0, by = 0, bs = 0;
    int32_t m;
    att_chip_badge_rect(chip, &bx, &by, &bs);
    canvas_set_fill_color(c, color_init(192, 57, 43, 255));
    canvas_fill_rect(c, bx, by, bs, bs);
    m = SC(5);
    /* canvas_draw_line 只实现横/竖线（斜线在 release 下直接 NOT_IMPL、什么都不画），
       所以 × 用小白方块沿两条对角线拼出来（2px 粗），哪个渲染后端都能画 */
    {
      int32_t i;
      int32_t span = bs - 2 * m;
      int32_t t = tk_max(1, SC(2));
      if (span > 0) {
        canvas_set_fill_color(c, color_init(255, 255, 255, 255));
        for (i = 0; i < span; i++) {
          canvas_fill_rect(c, bx + m + i, by + m + i, t, t);
          canvas_fill_rect(c, bx + bs - m - t - i, by + m + i, t, t);
        }
      }
    }
  }
  return RET_OK;
}

static ret_t on_att_chip_enter(void* ctx, event_t* e) {
  widget_t* chip = (widget_t*)ctx;
  (void)e;
  if (chip == NULL) return RET_OK;
  widget_set_prop_bool(chip, "hover", TRUE);
  widget_invalidate_force(chip, NULL);
  if (chip->parent != NULL) widget_invalidate_force(chip->parent, NULL);
  return RET_OK;
}

/* 鼠标离开图标后等一小会儿再收 ×：光标移到 × 那块上时也可能触发 LEAVE，
   定时器里再看指针还在不在图标框内。定时器挂在 chip 上，chip 被销毁时自动撤。 */
static ret_t att_chip_hide_timer(const timer_info_t* info) {
  widget_t* chip = WIDGET(info->ctx);
  point_t p;
  xy_t px, py;
  if (chip == NULL) return RET_REMOVE;
  p.x = 0;
  p.y = 0;
  widget_to_screen(chip, &p);
  px = window_manager_get_pointer_x(window_manager());
  py = window_manager_get_pointer_y(window_manager());
  if (px >= p.x && py >= p.y && px < p.x + chip->w && py < p.y + chip->h) return RET_REMOVE;
  widget_set_prop_bool(chip, "hover", FALSE);
  widget_invalidate_force(chip, NULL);
  if (chip->parent != NULL) widget_invalidate_force(chip->parent, NULL);
  return RET_REMOVE;
}

static ret_t on_att_chip_leave(void* ctx, event_t* e) {
  widget_t* chip = (widget_t*)ctx;
  (void)e;
  if (chip != NULL) widget_add_timer(chip, att_chip_hide_timer, 140);
  return RET_OK;
}

static ret_t on_att_chip_down(void* ctx, event_t* e) {
  widget_t* chip = (widget_t*)ctx;
  pointer_event_t* pe = pointer_event_cast(e);
  point_t p;
  int32_t lx, ly, bx = 0, by = 0, bs = 0;
  const char* path;
  char* copy;
  if (chip == NULL || pe == NULL) return RET_OK;
  p.x = 0;
  p.y = 0;
  widget_to_screen(chip, &p);
  lx = (int32_t)pe->x - p.x;
  ly = (int32_t)pe->y - p.y;
  att_chip_badge_rect(chip, &bx, &by, &bs);
  if (lx < bx || ly < by || lx >= bx + bs || ly >= by + bs) return RET_OK;
  path = widget_get_prop_str(chip, "attpath", NULL);
  if (path != NULL && path[0] != '\0') {
    copy = xstrdup(path);
    if (copy != NULL) {
      idle_add(att_close_idle, copy);
      return RET_STOP;
    }
  }
  return RET_OK;
}

static void att_bar_ensure(void) {
  if (s_attBar != NULL || s_wComposer == NULL) return;
  s_attBar = view_create(s_wComposer, SC(12), SC(7), SC(200), SC(ATT_CHIP_BASE));
  if (s_attBar == NULL) return;
  widget_set_name(s_attBar, "attbar");
  widget_set_visible(s_attBar, FALSE);
  /* AWTK 命中测试只看 sensitive/enable，不看 visible：隐藏的 attbar 若仍 sensitive，
     会盖在输入框第一行上把点击吃掉（鼠标是箭头、点了焦点还丢）。 */
  widget_set_sensitive(s_attBar, FALSE);
}

static void att_bar_rebuild(void) {
  int32_t i;
  int32_t chip = SC(ATT_CHIP_BASE);
  int32_t gap = SC(6);
  att_bar_ensure();
  if (s_attBar == NULL) return;
  widget_destroy_children(s_attBar);
  for (i = 0; i < a.n_attach; i++) {
    const char* path = a.attach[i].path;
    widget_t* c = view_create(s_attBar, i * (chip + gap), 0, chip, chip);
    if (c == NULL) continue;
    widget_set_name(c, "attchip");
    widget_use_style(c, "att_chip");
    widget_set_prop_str(c, "attpath", path == NULL ? "" : path);
    widget_set_prop_bool(c, "hover", FALSE);
    widget_on(c, EVT_POINTER_ENTER, on_att_chip_enter, c);
    widget_on(c, EVT_POINTER_LEAVE, on_att_chip_leave, c);
    widget_on(c, EVT_POINTER_DOWN, on_att_chip_down, c);
    widget_on(c, EVT_AFTER_PAINT, on_att_chip_paint, NULL);
    if (a.attach[i].is_image && path != NULL && img_file_bitmap(path, NULL, NULL) != NULL) {
      widget_set_prop_str(c, "imgpath", path);
    } else {
      widget_t* lb = label_create(c, 0, 0, chip, chip);
      if (lb != NULL) {
        widget_set_name(lb, "atticon");
        widget_use_style(lb, "att_icon");
        widget_set_text_utf8(lb, a.attach[i].is_image ? "\xf0\x9f\x96\xbc" : "\xf0\x9f\x93\x84");
        widget_set_sensitive(lb, FALSE);
      }
    }
  }
  widget_invalidate_force(s_attBar, NULL);
  if (s_attBar->parent != NULL) widget_invalidate_force(s_attBar->parent, NULL);
}

static void att_bar_relayout(void) {
  int32_t i;
  int32_t chip = SC(ATT_CHIP_BASE);
  int32_t gap = SC(6);
  if (s_attBar == NULL || s_attBar->children == NULL) return;
  for (i = 0; i < (int32_t)s_attBar->children->size; i++) {
    widget_t* c = WIDGET(s_attBar->children->elms[i]);
    widget_move_resize(c, i * (chip + gap), 0, chip, chip);
  }
}

static void update_attach_ui(void) {
  if (s_btnClipX != NULL) widget_set_visible(s_btnClipX, a.n_attach > 0 ? TRUE : FALSE);
  if (s_lbAttach != NULL) widget_set_visible(s_lbAttach, FALSE); /* 旧的一行文件名不显示了，改图标条 */
  s_att_gen++;
  relayout_window();
}

static void attach_clear(void) {
  int32_t i;
  for (i = 0; i < a.n_attach; i++) {
    TKMEM_FREE(a.attach[i].path);
    a.attach[i].path = NULL;
    a.attach[i].is_image = FALSE;
  }
  a.n_attach = 0;
  update_attach_ui();
}

static void attach_add(const char* path) {
  int32_t i;
  if (path == NULL || *path == '\0') return;
  for (i = 0; i < a.n_attach; i++) {
    if (a.attach[i].path != NULL && tk_str_eq(a.attach[i].path, path)) return;
  }
  if (a.n_attach >= MAX_ATTACH) {
    add_system_item(TR("At most 8 attachments"));
    return;
  }
  /* 附件一律只传路径，所以这里不读文件内容（以前图片要先读一遍判断大小，白读几 MB） */
  a.attach[a.n_attach].path = xstrdup(path);
  a.attach[a.n_attach].is_image = ext_is_image(path);
  a.n_attach++;
  update_attach_ui();
}

/* 把一组路径（clip_paste / clip_pick 返回的）参加附件并释放 */
static void add_attachments(char** paths, int32_t n) {
  int32_t i;
  for (i = 0; i < n; i++) {
    if (paths != NULL && paths[i] != NULL) attach_add(paths[i]);
  }
  for (i = 0; i < n; i++) {
    if (paths != NULL) TKMEM_FREE(paths[i]);
  }
  TKMEM_FREE(paths);
}

/* 计算当前会话对应的粘贴附件目录（优先放在当前 pi 会话目录的 attachments/ 子目录，
 * 避免落进系统 %TEMP% 导致历史文件丢失；可用 PIGUI_PASTE_DIR 覆盖）。 */
static char* session_attachments_dir(void) {
  char* ov = platform_get_env("PIGUI_PASTE_DIR");
  if (ov != NULL && ov[0] != '\0') return ov;
  TKMEM_FREE(ov);
  if (a.session_path != NULL && a.session_path[0] != '\0') {
    char* parent = path_parent(a.session_path);
    if (parent != NULL && parent[0] != '\0') {
      char* dst = path_join(parent, "attachments");
      TKMEM_FREE(parent);
      if (dst != NULL) return dst;
    }
    TKMEM_FREE(parent);
  }
  if (a.cwd != NULL && a.cwd[0] != '\0') {
    project_t* p = catalog_find_project(&(a.catalog), a.cwd);
    if (p != NULL && p->n > 0 && p->items[0] != NULL && p->items[0]->path != NULL) {
      char* parent = path_parent(p->items[0]->path);
      if (parent != NULL && parent[0] != '\0') {
        char* dst = path_join(parent, "attachments");
        TKMEM_FREE(parent);
        if (dst != NULL) return dst;
      }
      TKMEM_FREE(parent);
    }
  }
  {
    const char* root = sessions_root_dir();
    if (root != NULL && root[0] != '\0') return path_join(root, "attachments");
  }
  return NULL;
}

/* Ctrl+V：剪贴板里是文件（资源管理器复制）或图片（截图，只在内存里）
   就归档到当前 pi 对话目录的 attachments/ 下，再挂为附件 */
static void paste_as_attachment(void) {
  char** paths = NULL;
  char* dst_dir = session_attachments_dir();
  int32_t n = clip_paste_to(dst_dir, &paths);
  TKMEM_FREE(dst_dir);
  if (n <= 0) return;
  add_attachments(paths, n);
  log_debug("piGui: 粘贴了 %d 个附件\n", n);
}

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_PASTE=1 三秒后模拟一次“粘贴附件” */
static ret_t paste_test_timer(const timer_info_t* timer) {
  log_debug("piGui: 测试：模拟粘贴附件\n");
  paste_as_attachment();
  (void)timer;
  return RET_REMOVE;
}

/* 开发用：PIGUI_KEY="ctrl+v,ctrl+=" 发合成按键。
   SendKeys 在这种环境送不进 SDL 窗口，所以从窗口这一层调 widget_on_keydown，
   走的是真实链路：窗口 before_children → 焦点控件 before_children → 控件自己。 */
static char s_key_seq[256];
static int32_t s_key_pos = 0;

static int32_t key_code_of(const char* s) {
  if (s == NULL || *s == '\0') return 0;
  if (tk_str_eq(s, "enter") || tk_str_eq(s, "return")) return TK_KEY_RETURN;
  if (tk_str_eq(s, "esc") || tk_str_eq(s, "escape")) return TK_KEY_ESCAPE;
  if (tk_str_eq(s, "tab")) return TK_KEY_TAB;
  if (tk_str_eq(s, "space")) return TK_KEY_SPACE;
  if (s[1] == '\0') {
    char c = s[0];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return (int32_t)c;
  }
  return 0;
}

static ret_t key_seq_timer(const timer_info_t* timer) {
  char tok[48];
  char* parts[4];
  int32_t npart = 0, i = 0;
  bool_t more;
  const char* p = s_key_seq + s_key_pos;
  key_event_t evt;
  (void)timer;

  log_debug("piGui: 按键序列 tick 位置=%d\n", s_key_pos);
  while (*p != '\0' && *p == ',') p++;
  s_key_pos = (int32_t)(p - s_key_seq);
  if (*p == '\0') return RET_REMOVE;

  while (*p != '\0' && *p != ',' && i < (int32_t)sizeof(tok) - 1) tok[i++] = *p++;
  tok[i] = '\0';
  s_key_pos = (int32_t)(p - s_key_seq);

  parts[npart++] = tok;
  for (i = 0; tok[i] != '\0' && npart < 4; i++) {
    if (tok[i] == '+') {
      tok[i] = '\0';
      parts[npart++] = tok + i + 1;
    }
  }

  /* 后面还有没有键：决定这次发完是继续还是收工（要在发之前判断，
     否则最后一个键会被当成“序列已结束”而漏发） */
  more = s_key_seq[s_key_pos] != '\0';
  key_event_init(&evt, EVT_KEY_DOWN, a.win, 0);
  evt.key = (uint32_t)key_code_of(parts[npart - 1]);
  if (evt.key == 0) {
    log_debug("piGui: 测试：不认的按键 %s\n", tok);
    return more ? RET_REPEAT : RET_REMOVE;
  }
  for (i = 0; i + 1 < npart; i++) {
    if (tk_str_icmp(parts[i], "ctrl") == 0) {
      evt.ctrl = TRUE;
      evt.lctrl = TRUE;
    } else if (tk_str_icmp(parts[i], "alt") == 0) {
      evt.alt = TRUE;
      evt.lalt = TRUE;
    } else if (tk_str_icmp(parts[i], "shift") == 0) {
      evt.shift = TRUE;
      evt.lshift = TRUE;
    }
  }
  log_debug("piGui: 测试：按键 %s code=%u ctrl=%d\n", tok, evt.key, evt.ctrl);
  widget_on_keydown(a.win, &evt);
  return more ? RET_REPEAT : RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (paste/key 注入测试钩子) */

static ret_t on_btn_clip(void* ctx, event_t* e) {
  char** paths = NULL;
  int32_t n;
  (void)ctx;
  (void)e;
  /* 用系统自带的文件框（可多选）：AWTK 自带的 file_chooser 在 MinGW 下不可靠 */
  n = clip_pick(a.last_dir, &paths);
  if (n <= 0) return RET_OK;
  add_attachments(paths, n);
  if (a.attach[0].path != NULL) {
    char* dir = path_parent(a.attach[0].path);
    if (dir != NULL) {
      TKMEM_FREE(a.last_dir);
      a.last_dir = dir;
    }
  }
  return RET_OK;
}

static ret_t on_btn_clip_clear(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  attach_clear();
  return RET_OK;
}

/* 把文件/图片拖进窗口也能加附件（SDL 会发 EVT_DROP_FILE） */
static ret_t on_drop_file(void* ctx, event_t* e) {
  drop_file_event_t* d = drop_file_event_cast(e);
  (void)ctx;
  if (d == NULL || d->filename == NULL) return RET_OK;
  attach_add(d->filename);
  return RET_STOP;
}

/* ------------------------------------------------ 排队消息撤回（Alt+Q）
 * 消息发出去后 pi 回 disposition=queued：除了聊天区那条提示，输入框顶部用小字
 * 显示排队消息的首行 + “Alt+Q 撤回重新编辑”。按 Alt+Q 发 clear_queue，回执到了
 * 把原始输入（文本 + 附件）放回输入框。消息离开队列（开始执行/切会话）就撤掉这次机会。 */
static ret_t on_queue_steer_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  queue_undo_promote();
  return RET_STOP;
}

static void queue_bar_ensure(void) {
  if (s_lbQueued != NULL || s_wComposer == NULL) return;
  s_lbQueued = label_create(s_wComposer, SC(12), SC(4), SC(200), SC(22));
  if (s_lbQueued == NULL) return;
  widget_set_name(s_lbQueued, "lb_queued");
  widget_use_style(s_lbQueued, "t_queued");
  style_scale_visit(s_lbQueued);
  widget_set_prop_bool(s_lbQueued, WIDGET_PROP_ELLIPSES, TRUE);
  widget_set_prop_bool(s_lbQueued, WIDGET_PROP_WORD_WRAP, FALSE);
  widget_set_sensitive(s_lbQueued, FALSE); /* 纯显示，别挡住输入框点击 */
  widget_set_visible(s_lbQueued, FALSE);
  s_btnQueuedSteer = button_create(s_wComposer, SC(220), SC(3), SC(26), SC(22));
  if (s_btnQueuedSteer != NULL) {
    widget_set_name(s_btnQueuedSteer, "btn_queue_steer");
    widget_use_style(s_btnQueuedSteer, "qsteer");
    style_scale_visit(s_btnQueuedSteer);
    widget_set_prop_bool(s_btnQueuedSteer, WIDGET_PROP_FOCUSABLE, FALSE);
    widget_set_text_utf8(s_btnQueuedSteer, "\xe2\x86\x91"); /* ↑：点它把排队改成插队 */
    widget_on(s_btnQueuedSteer, EVT_CLICK, on_queue_steer_click, NULL);
    widget_set_visible(s_btnQueuedSteer, FALSE);
    widget_set_sensitive(s_btnQueuedSteer, FALSE);
  }
}

static void queue_bar_update(void) {
  bool_t icon_on = FALSE;
  bool_t mine = (s_q_owner != NULL && s_q_owner == a.pi) ? TRUE : FALSE;
  queue_bar_ensure();
  if (s_lbQueued == NULL) return;
  if (!s_q_armed || !mine) {
    if (s_lbQueued->visible) widget_set_visible(s_lbQueued, FALSE);
    if (s_btnQueuedSteer != NULL) {
      widget_set_visible(s_btnQueuedSteer, FALSE);
      widget_set_sensitive(s_btnQueuedSteer, FALSE);
    }
  } else {
    char first[180];
    size_t n = 0;
    const char* p = s_q_raw_text == NULL ? "" : s_q_raw_text;
    char buf[512];
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    while (*p != '\0' && *p != '\n' && *p != '\r' && n + 1 < sizeof(first)) {
      first[n++] = *p++;
    }
    while (n > 0 && (first[n - 1] == ' ' || first[n - 1] == '\t')) n--;
    first[n] = '\0';
    if (first[0] == '\0') {
      if (s_q_attach_n > 0 && s_q_attach[0] != NULL)
        tk_snprintf(first, sizeof(first), "%s", dir_basename(s_q_attach[0]));
      else
        tk_snprintf(first, sizeof(first), "%s", TR("(empty message)"));
    }
    widget_use_style(s_lbQueued, s_q_steer ? "t_steer" : "t_queued");
    if (s_q_steer) {
      tk_snprintf(buf, sizeof(buf), TR("Steering: %s  ·  Alt+Q to withdraw and edit"), first);
    } else {
      tk_snprintf(buf, sizeof(buf), TR("Queued: %s  ·  Alt+Q withdraw  ·  Alt+I steer"), first);
      icon_on = TRUE;
    }
    widget_set_text_utf8(s_lbQueued, buf);
    widget_set_sensitive(s_lbQueued, FALSE);
    widget_set_visible(s_lbQueued, TRUE);
    if (s_btnQueuedSteer != NULL) {
      widget_set_visible(s_btnQueuedSteer, icon_on);
      widget_set_sensitive(s_btnQueuedSteer, icon_on);
    }
  }
  relayout_window();
}

static void queue_undo_free_snapshot(void) {
  int32_t i;
  TKMEM_FREE(s_q_sent_msg);
  TKMEM_FREE(s_q_raw_text);
  for (i = 0; i < s_q_attach_n; i++) {
    TKMEM_FREE(s_q_attach[i]);
    s_q_attach[i] = NULL;
  }
  s_q_attach_n = 0;
}

static void queue_undo_prepare(const char* raw_text, bool_t steer) {
  int32_t i;
  /* 新发一条：旧的排队撤回机会作废（队列里现在有新的这条） */
  queue_undo_free_snapshot();
  s_q_owner = a.pi;
  s_q_restore_pending = FALSE;
  s_q_sent_pending = TRUE;
  s_q_armed = FALSE;
  s_q_clear_pending = FALSE;
  s_q_promote_pending = FALSE;
  s_q_interrupt_pending = FALSE;
  s_q_steer = steer;
  s_q_sent_msg = xstrdup(raw_text == NULL ? "" : raw_text); /* 先占位，后面换成完整 msg */
  s_q_raw_text = xstrdup(raw_text == NULL ? "" : raw_text);
  for (i = 0; i < a.n_attach && i < MAX_ATTACH; i++) {
    if (a.attach[i].path != NULL) s_q_attach[s_q_attach_n++] = xstrdup(a.attach[i].path);
  }
  if (s_lbQueued != NULL && s_lbQueued->visible) {
    widget_set_visible(s_lbQueued, FALSE);
    relayout_window();
  }
}

/* 发送时把完整 msg（含附件说明）记下来，用来在 queue_update 里判断这条还在不在队列里 */
static void queue_undo_set_sent_msg(const char* full_msg) {
  if (!s_q_sent_pending) return;
  TKMEM_FREE(s_q_sent_msg);
  s_q_sent_msg = xstrdup(full_msg == NULL ? "" : full_msg);
}

static void queue_undo_arm(void) {
  s_q_sent_pending = FALSE;
  s_q_armed = TRUE;
  s_q_clear_pending = FALSE;
  s_q_promote_pending = FALSE;
  s_q_interrupt_pending = FALSE;
  queue_bar_update();
}

static void queue_undo_clear(void) {
  bool_t had_ui = s_q_armed && s_lbQueued != NULL && s_lbQueued->visible;
  queue_undo_free_snapshot();
  s_q_sent_pending = FALSE;
  s_q_armed = FALSE;
  s_q_clear_pending = FALSE;
  s_q_promote_pending = FALSE;
  s_q_interrupt_pending = FALSE;
  s_q_steer = FALSE;
  s_q_owner = NULL;
  s_q_restore_pending = FALSE;
  if (had_ui || (s_lbQueued != NULL && s_lbQueued->visible)) {
    if (s_lbQueued != NULL) widget_set_visible(s_lbQueued, FALSE);
    relayout_window();
  }
}

static bool_t queue_owner_active(void) {
  int32_t i;
  if (s_q_owner == NULL) return FALSE;
  if (s_q_owner == a.pi) return (a.streaming || a.run_started_ms > 0) ? TRUE : FALSE;
  for (i = 0; i < s_wk_n; i++) {
    if (s_wk[i].pi == s_q_owner) return s_wk[i].streaming;
  }
  return FALSE;
}

static void queue_undo_on_disposition(const char* disp) {
  if (!s_q_sent_pending) return;
  if (disp != NULL && tk_str_eq(disp, "queued")) {
    /* 极端时序：这条排队消息可能在 queued 回执到达前就已经跑完并 settled；
       这时不要再把“已排队”提示挂回去 */
    if (queue_owner_active()) queue_undo_arm();
    else queue_undo_clear();
  } else {
    /* started / handled / 空：没进队列，没有可撤回的 */
    queue_undo_clear();
  }
}

static bool_t queue_undo_withdraw(void) {
  cJSON* cmd;
  if (!s_q_armed) return FALSE;
  if (s_q_clear_pending) return TRUE;
  if (s_q_owner == NULL || s_q_owner != a.pi || !pi_is_alive(s_q_owner)) return FALSE;
  cmd = cJSON_CreateObject();
  if (cmd == NULL) return FALSE;
  cJSON_AddStringToObject(cmd, "type", "clear_queue");
  pi_send(s_q_owner, cmd, "clear_queue");
  s_q_clear_pending = TRUE;
  log_debug("piGui: Alt+Q 撤回排队消息\n");
  return TRUE;
}

/* 把当前这条排队消息改成插队：clear_queue 清掉 pi 的两个队列，再把快照按 steer 重发。
 * 这是 pi 现有 RPC 能做的原子替代（没有单独的 move-to-steer 命令）。 */
static bool_t queue_undo_promote(void) {
  cJSON* cmd;
  if (!s_q_armed || s_q_clear_pending || s_q_promote_pending || s_q_interrupt_pending)
    return FALSE;
  if (s_q_owner == NULL || s_q_owner != a.pi || !pi_is_alive(s_q_owner) || s_q_sent_msg == NULL)
    return FALSE;
  cmd = cJSON_CreateObject();
  if (cmd == NULL) return FALSE;
  cJSON_AddStringToObject(cmd, "type", "clear_queue");
  pi_send(s_q_owner, cmd, "clear_queue");
  s_q_promote_pending = TRUE;
  s_q_armed = FALSE;
  queue_bar_update();
  log_debug("piGui: Alt+I / 点排队图标：中断当前任务并立即跑排队消息\n");
  return TRUE;
}

/* 清掉 pi 的排队队列后，先 abort 当前整个任务；等 abort 回执后再把这条临时改成普通 prompt 发出去。
 * 不向 pi 发 streamingBehavior=steer（那个只是插到下一次模型调用前，不会中断当前工具/循环）。 */
static void queue_undo_finish_promote(void) {
  pi_t* owner = s_q_owner;
  if (!s_q_promote_pending) return;
  s_q_promote_pending = FALSE;
  if (s_q_sent_msg == NULL || owner == NULL || !pi_is_alive(owner)) {
    queue_undo_clear();
    return;
  }
  s_q_interrupt_pending = TRUE;
  s_q_armed = FALSE;
  s_q_clear_pending = FALSE;
  pi_send_simple(owner, "abort");
  log_debug("piGui: 插队：已请求中断当前任务，等待中止后发送排队消息\n");
  queue_bar_update();
}

static void queue_undo_finish_interrupt(void) {
  cJSON* cmd;
  pi_t* owner = s_q_owner;
  if (!s_q_interrupt_pending) return;
  s_q_interrupt_pending = FALSE;
  if (s_q_sent_msg == NULL || owner == NULL || !pi_is_alive(owner)) {
    queue_undo_clear();
    return;
  }
  cmd = cJSON_CreateObject();
  if (cmd == NULL) {
    queue_undo_clear();
    return;
  }
  cJSON_AddStringToObject(cmd, "type", "prompt");
  cJSON_AddStringToObject(cmd, "streamingBehavior", "followUp");
  cJSON_AddStringToObject(cmd, "message", s_q_sent_msg);
  s_q_steer = TRUE;
  s_q_sent_pending = TRUE;
  s_q_armed = FALSE;
  s_q_clear_pending = FALSE;
  s_q_promote_pending = FALSE;
  {
    char* id = pi_send(owner, cmd, "interrupt");
    if (id == NULL) {
      queue_undo_clear();
      if (owner == a.pi) add_system_item(TR("Send failed"));
    } else {
      TKMEM_FREE(id);
      if (owner == a.pi) {
        a.streaming = TRUE;
        a.run_started_ms = now_ms();
        chat_tick_live(&(a.chat), TRUE, a.run_started_ms, 0);
        set_state(TR("· working"));
        worker_fg_sync();
      }
    }
  }
  queue_bar_update();
}

static void queue_undo_apply_restore(void) {
  int32_t i;
  char* raw = s_q_raw_text;
  s_q_raw_text = NULL; /* 交给输入框，别被 clear 释放掉 */
  if (a.input != NULL) widget_set_text_utf8(a.input, raw == NULL ? "" : raw);
  TKMEM_FREE(raw);
  attach_clear();
  for (i = 0; i < s_q_attach_n; i++) {
    if (s_q_attach[i] != NULL) attach_add(s_q_attach[i]);
  }
  if (a.input != NULL) widget_set_focused(a.input, TRUE);
  queue_undo_clear();
  state_flash(TR("Withdrawn from queue"));
}

static void queue_undo_restore_then_clear(void) {
  if (s_q_owner != NULL && s_q_owner != a.pi) {
    /* 撤回操作是从原会话发起的，但回执回来时用户已经切到别的会话：
       不能把原会话的文本塞进当前输入框（否则会发给另一个会话），等切回原会话再恢复。 */
    s_q_restore_pending = TRUE;
    s_q_sent_pending = FALSE;
    s_q_armed = FALSE;
    s_q_clear_pending = FALSE;
    s_q_promote_pending = FALSE;
    queue_bar_update();
    return;
  }
  queue_undo_apply_restore();
}

static void queue_undo_foreground_changed(void) {
  if (s_q_restore_pending && s_q_owner != NULL && s_q_owner == a.pi) {
    s_q_restore_pending = FALSE;
    queue_undo_apply_restore();
    return;
  }
  queue_bar_update();
}

static void queue_undo_on_queue_update(cJSON* rec) {
  cJSON* lists[2];
  int32_t li;
  if (!s_q_armed || s_q_clear_pending || s_q_promote_pending) return;
  if (s_q_sent_msg == NULL) return;
  lists[0] = JGET(rec, "followUp");
  lists[1] = JGET(rec, "steering");
  for (li = 0; li < 2; li++) {
    cJSON* arr = lists[li];
    cJSON* it = NULL;
    if (!cJSON_IsArray(arr)) continue;
    cJSON_ArrayForEach(it, arr) {
      if (cJSON_IsString(it) && tk_str_eq(it->valuestring, s_q_sent_msg)) return; /* 还在队列里 */
    }
  }
  /* 已经不在了：要么开始执行了，要么被别处清了 —— 撤回机会作废 */
  queue_undo_clear();
}

static void send_current_text_ex(const char* text, bool_t steer) {
  cJSON* cmd;
  sb_t msg;
  int32_t i;
  if ((text == NULL || *text == '\0') && a.n_attach == 0) return;
  /* 还有扩展提的问题等着答：这句话当答案用掉，不发成新消息。
     空格子回车（只挂附件）不算答案；答完只清文字，不动用户已经挂好的附件。 */
  if (text != NULL && *text != '\0') {
    int32_t qr = q_try_answer_text(text);
    if (qr == 1) {
      clear_input();
      return;
    }
    if (qr == 2) return;
  }
  /* 开口了就不再提醒“在这里输入”，界面里那条提示也拿掉 */
  hint_new_session_clear();
  if (!pi_is_alive(a.pi)) {
    add_system_item(TR("pi is not running; cannot send"));
    return;
  }
  cmd = cJSON_CreateObject();
  if (cmd == NULL) return;
  sb_init(&msg);
  if (text != NULL) sb_append(&msg, text);

  if (a.n_attach > 0) {
    /* 附件一律只把路径交给 pi（图片也一样，pi 自己用 read 工具读）：
       以前图片要 base64 塞进 images，几 MB 进内存、还卡在 5MB 上限，而传路径什么文件都能发 */
    sb_append(&msg, msg.len == 0 ? "" : "\n\n");
    sb_append(&msg, TR("Attachments (read these files with tools):"));
    for (i = 0; i < a.n_attach; i++) {
      const char* path = a.attach[i].path;
      if (path == NULL) continue;
      sb_appendf(&msg, "\n- %s", path);
    }
  }
  if (msg.len == 0) sb_append(&msg, TR("(empty message)"));

  /* 不管本地以为自己在不在跑，一律发 prompt + streamingBehavior=followUp，让 pi 自己定：
   * 闲着就 disposition=started（真的开始这一轮），在跑就 disposition=queued（本轮完自动接上）。
   *
   * 以前是本地按 a.streaming 选 follow_up 还是 prompt。a.streaming 一旦和 pi 对不上（事件
   * 漏了一条、响应慢了一步），就会在 pi 已经闲着的时候发 follow_up —— pi 对闲着的 follow_up
   * 只回 disposition=queued 就把消息攒在队列里永远不动，界面就一句“已排队：当前这轮结束后
   * 自动开始”。人那边就是“我回它的话，发出去只提示正在排队，永远没反应”。 */
  cJSON_AddStringToObject(cmd, "type", "prompt");
  cJSON_AddStringToObject(cmd, "streamingBehavior", steer ? "steer" : "followUp");
  cJSON_AddStringToObject(cmd, "message", sb_str(&msg));
  queue_undo_prepare(text, steer);
  queue_undo_set_sent_msg(sb_str(&msg));
  {
    bool_t was_streaming = a.streaming;
    char* id = pi_send(a.pi, cmd, was_streaming ? (steer ? "steer" : "followup") : "prompt");
    if (id == NULL) {
      queue_undo_clear();
      add_system_item(TR("Send failed"));
    } else if (!was_streaming) {
      a.run_started_ms = now_ms();
      chat_tick_live(&(a.chat), TRUE, a.run_started_ms, 0);
    }
    TKMEM_FREE(id);
  }
  sb_free(&msg);
  clear_input();
  attach_clear();
}

static void send_current_text(const char* text) {
  send_current_text_ex(text, FALSE);
}

/* 回车/点发送不立刻读输入框，而是延后 20ms 到下一轮事件循环：
 * Windows 中文输入法确认候选时，回车 keydown 可能先于 IME 提交的文字
 * (SDL_TEXTINPUT) 到达；立刻 get_input_text() 会读到空文字，只把附件发出去，
 * 随后提交的文字留在输入框里，再按回车就变成上一条任务还在跑时的排队消息。
 * 等一个短定时器，让同一批/紧随的输入法提交事件先进入 edit，再统一读取发送。 */
static bool_t s_input_send_pending = FALSE;
static bool_t s_input_send_steer = FALSE;
static void send_input_text_now(bool_t steer) {
  sb_t text;
  sb_init(&text);
  get_input_text(&text);
  send_current_text_ex(sb_str(&text), steer);
  sb_free(&text);
}
static ret_t send_input_timer(const timer_info_t* info) {
  bool_t steer = s_input_send_steer;
  (void)info;
  s_input_send_pending = FALSE;
  s_input_send_steer = FALSE;
  send_input_text_now(steer);
  return RET_REMOVE;
}
static void schedule_send_input(bool_t steer) {
  if (s_input_send_pending || a.input == NULL) return;
  s_input_send_pending = TRUE;
  s_input_send_steer = steer;
  if (timer_add(send_input_timer, NULL, 20) == 0) {
    s_input_send_pending = FALSE;
    s_input_send_steer = FALSE;
    send_input_text_now(steer);
  }
}

static void stop_run(void) {
  bool_t had_queue;
  if (!pi_is_alive(a.pi)) return;
  had_queue = (a.queue_count > 0 ||
               (s_q_owner == a.pi && (s_q_armed || s_q_sent_pending || s_q_clear_pending ||
                                       s_q_promote_pending || s_q_interrupt_pending)))
                  ? TRUE
                  : FALSE;
  if (had_queue) {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd != NULL) cJSON_AddStringToObject(cmd, "type", "clear_queue");
    pi_send(a.pi, cmd, "clearq");
  }
  /* 停止时立刻清掉本会话的排队条/插队按钮（不能等 clear_queue 回执，
     abort 可能会先回、pi 也可能不再回 queue_update）。 */
  if (s_q_owner == a.pi) queue_undo_clear();
  if (a.queue_count != 0 || had_queue) {
    a.queue_count = 0;
    worker_fg_sync();
    update_header();
  }
  pi_send_simple(a.pi, "abort");
  set_state(TR("· stopping…"));
}

static ret_t on_send_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  schedule_send_input(FALSE);
  return RET_OK;
}

static ret_t on_input_key(void* ctx, event_t* e) {
  key_event_t* evt = key_event_cast(e);
  (void)ctx;
  if (evt == NULL) return RET_OK;
  if (platform_env_get_bool("PIGUI_KEYDEBUG"))
    log_debug("piGui: 按键(输入框) key=%d ctrl=%d shift=%d alt=%d\n", evt->key, evt->ctrl,
              evt->shift, evt->alt);
  if (mention_handle_key(evt)) return RET_STOP;

  if (evt->key == TK_KEY_RETURN) {
    if (evt->shift) return RET_OK; /* 插入换行 */
    schedule_send_input(FALSE);
    return RET_STOP;
  }
  if (evt->key == TK_KEY_ESCAPE) {
    if (a.streaming) stop_run();
    return RET_STOP;
  }
  if (evt->key == TK_KEY_v && evt->ctrl && !evt->shift && !evt->alt) {
    /* 剪贴板里是文件或图片 → 当附件；否则当普通文字粘贴（让输入框自己贴） */
    if (clip_has_attachment()) {
      paste_as_attachment();
      return RET_STOP;
    }
    if (platform_env_get_bool("PIGUI_KEYDEBUG")) {
      const char* t = clip_board_get_text();
      log_debug("piGui: 剪贴板文本（AWTK 读到）=%s\n", t == NULL ? "(null)" : t);
    }
    return RET_OK;
  }
  return RET_OK;
}

static ret_t on_btn_model(void* ctx, event_t* e) {
  int32_t i;
  (void)ctx;
  (void)e;
  if (a.n_models <= 0) {
    cmd_get_models();
    add_system_item(TR("Model list not ready yet; try again in a moment"));
    return RET_OK;
  }
  {
    char** items = (char**)TKMEM_ALLOC(sizeof(char*) * (size_t)a.n_models);
    if (items == NULL) return RET_OK;
    for (i = 0; i < a.n_models; i++) items[i] = a.models[i].label;
    dropdown_show(a.cb_model, items, a.n_models, PICK_MODEL, a.model_label);
    TKMEM_FREE(items);
  }
  return RET_OK;
}

static ret_t on_btn_thinking(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (a.n_levels <= 0) {
    cmd_get_thinking_levels();
    add_system_item(TR("This model has no thinking levels"));
    return RET_OK;
  }
  dropdown_show(a.cb_thinking, a.levels, a.n_levels, PICK_THINKING, a.thinking_level);
  return RET_OK;
}

static ret_t on_btn_stop(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  stop_run();
  return RET_OK;
}

static ret_t on_filter_changed(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  mark_sidebar_dirty();
  return RET_OK;
}

/* ==================== 远程文件夹选择器 ====================
 * 先在位置菜单里选远程主机，再在 dlg_remote_folder 里浏览/新建/选择目录；
 * 选好后按跨机器会话流程启动远端 pi。协议动作见 pigui-agent.js 的 list_dirs/mkdir。 */
typedef struct _rf_state_t {
  widget_t* dlg;
  char host[128];
  char path[1024];
  char parent[1024];
  char home[1024];
  char sel[1024]; /* 当前选中目录（空 = 未选，Select folder 用当前目录） */
  uint64_t last_click_ms;
  remote_dir_t* dirs;
  int32_t n;
} rf_state_t;
static rf_state_t s_rf;
static ret_t on_rf_dir_click(void* ctx, event_t* e);
static void rf_apply_row_sel(widget_t* row, bool_t sel);

static void rf_free_dirs(void) {
  remote_dirs_free(s_rf.dirs, s_rf.n);
  s_rf.dirs = NULL;
  s_rf.n = 0;
}

static void rf_clear_state(void) {
  rf_free_dirs();
  s_rf.host[0] = '\0';
  s_rf.path[0] = '\0';
  s_rf.parent[0] = '\0';
  s_rf.home[0] = '\0';
  s_rf.sel[0] = '\0';
  s_rf.last_click_ms = 0;
}

static void rf_buf_append(char* out, size_t cap, size_t* n, const char* s, size_t len) {
  size_t room;
  if (out == NULL || cap == 0 || s == NULL) return;
  if (*n >= cap - 1) return;
  room = cap - 1 - *n;
  if (len > room) len = room;
  memcpy(out + *n, s, len);
  *n += len;
  out[*n] = '\0';
}

/* 路径转面包屑：/home/livens -> "/ home / livens"；C:\Users\HP -> "C: / Users / HP" */
static void rf_format_breadcrumb(const char* path, char* out, size_t cap) {
  const char* p = path == NULL ? "" : path;
  bool_t unix_abs = (p[0] == '/') ? TRUE : FALSE;
  bool_t first = TRUE;
  size_t n = 0;
  if (out == NULL || cap == 0) return;
  out[0] = '\0';
  if (*p == '\0') {
    tk_strncpy(out, "/", cap - 1);
    return;
  }
  if (unix_abs) rf_buf_append(out, cap, &n, "/ ", 2);
  while (*p != '\0') {
    const char* s;
    size_t len;
    while (*p == '/' || *p == '\\') p++;
    if (*p == '\0') break;
    s = p;
    while (*p != '\0' && *p != '/' && *p != '\\') p++;
    len = (size_t)(p - s);
    if (!first) rf_buf_append(out, cap, &n, " / ", 3);
    rf_buf_append(out, cap, &n, s, len);
    first = FALSE;
  }
  if (first) tk_strncpy(out, unix_abs ? "/" : "", cap - 1);
}

static void rf_update_ui(void) {
  widget_t* dlg = s_rf.dlg;
  widget_t* host_lb;
  widget_t* prefix_lb;
  widget_t* chip;
  widget_t* path_lb;
  widget_t* up_btn;
  char crumb[1400];
  if (dlg == NULL) return;
  host_lb = widget_lookup(dlg, "lb_rf_host", TRUE);
  prefix_lb = widget_lookup(dlg, "lb_rf_host_prefix", TRUE);
  chip = widget_lookup(dlg, "rf_host_chip", TRUE);
  if (prefix_lb != NULL) widget_set_text_utf8(prefix_lb, TR("Remote host:"));
  if (host_lb != NULL) widget_set_text_utf8(host_lb, s_rf.host);
  if (chip != NULL && prefix_lb != NULL && host_lb != NULL) {
    int32_t pw = 0, hw = 0, max_host = SC(300);
    int32_t chip_w;
    float_t mw;
    mw = widget_measure_text(prefix_lb, prefix_lb->text.str);
    if (mw > 0.5f) pw = (int32_t)(mw + 0.5f) + SC(2);
    mw = widget_measure_text(host_lb, host_lb->text.str);
    if (mw > 0.5f) hw = (int32_t)(mw + 0.5f) + SC(2);
    if (hw > max_host) hw = max_host;
    if (pw < SC(40)) pw = SC(40);
    chip_w = SC(30) + pw + SC(6) + hw + SC(12);
    if (chip_w > dlg->w - SC(48)) chip_w = dlg->w - SC(48);
    dlg_pin(chip, SC(24), SC(58), chip_w, SC(30));
    dlg_pin(prefix_lb, SC(30), 0, pw, SC(30));
    dlg_pin(host_lb, SC(30) + pw + SC(6), 0, tk_max(SC(20), hw), SC(30));
  }
  path_lb = widget_lookup(dlg, "lb_rf_path", TRUE);
  if (path_lb != NULL) {
    rf_format_breadcrumb(s_rf.path, crumb, sizeof(crumb));
    widget_set_text_utf8(path_lb, crumb);
  }
  up_btn = widget_lookup(dlg, "btn_rf_up", TRUE);
  if (up_btn != NULL) {
    bool_t can_up = (s_rf.parent[0] != '\0' && !tk_str_eq(s_rf.parent, s_rf.path)) ? TRUE : FALSE;
    widget_set_enable(up_btn, can_up);
    widget_set_sensitive(up_btn, can_up);
  }
}

static void rf_set_status(const char* text) {
  widget_t* lb = NULL;
  if (s_rf.dlg == NULL) return;
  lb = widget_lookup(s_rf.dlg, "lb_rf_status", TRUE);
  if (lb != NULL) widget_set_text_utf8(lb, text == NULL ? "" : text);
}

static void rf_apply_row_sel(widget_t* row, bool_t sel) {
  widget_t* icon;
  widget_t* check;
  widget_t* sep;
  widget_t* bar;
  if (row == NULL) return;
  widget_use_style(row, sel ? "rf_row_sel" : "rf_row");
  icon = widget_lookup(row, "rf_ficon", TRUE);
  check = widget_lookup(row, "rf_check", TRUE);
  sep = widget_lookup(row, "rf_sep", TRUE);
  bar = widget_lookup(row, "rf_selbar", TRUE);
  if (icon != NULL) set_text_safe(icon, sel ? "\xf0\x9f\x93\x82" : "\xf0\x9f\x93\x81");
  if (check != NULL) widget_set_visible(check, sel);
  if (sep != NULL) widget_set_visible(sep, sel ? FALSE : TRUE);
  if (bar != NULL) widget_set_visible(bar, sel);
}

static void rf_populate_list(void) {
  widget_t* dlg = s_rf.dlg;
  widget_t* sv;
  widget_t* sb;
  int32_t i, y = 0;
  int32_t row_h = SC(44);
  if (dlg == NULL) return;
  sv = widget_lookup(dlg, "rf_list", TRUE);
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  if (s_rf.n <= 0) {
    widget_t* lb = label_create(sv, SC(34), SC(12), sv->w - SC(68), SC(24));
    if (lb != NULL) {
      widget_set_name(lb, "rf_empty");
      widget_use_style(lb, "t_meta");
      set_text_safe(lb, TR("No subfolders"));
    }
    y = SC(50);
  } else {
    for (i = 0; i < s_rf.n; i++) {
      remote_dir_t* d = &(s_rf.dirs[i]);
      widget_t* btn;
      widget_t* icon;
      widget_t* check;
      widget_t* sep;
      widget_t* bar;
      bool_t sel;
      if (d->name == NULL || d->name[0] == '\0') continue;
      btn = button_create(sv, 0, y, sv->w, row_h);
      if (btn == NULL) continue;
      widget_set_name(btn, "rf_dir");
      widget_use_style(btn, "rf_row");
      widget_set_text_utf8(btn, d->name);
      widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
      if (d->path != NULL) widget_set_prop_str(btn, "rfpath", d->path);
      sel = (s_rf.sel[0] != '\0' && d->path != NULL && tk_str_eq(s_rf.sel, d->path)) ? TRUE : FALSE;
      icon = label_create(btn, SC(14), 0, SC(24), row_h);
      if (icon != NULL) {
        widget_set_name(icon, "rf_ficon");
        widget_use_style(icon, "rf_folder_icon");
        widget_set_sensitive(icon, FALSE);
        set_text_safe(icon, "\xf0\x9f\x93\x81");
      }
      check = label_create(btn, btn->w - SC(38), 0, SC(24), row_h);
      if (check != NULL) {
        widget_set_name(check, "rf_check");
        widget_use_style(check, "rf_check");
        widget_set_sensitive(check, FALSE);
        set_text_safe(check, "\xe2\x9c\x93");
        widget_set_visible(check, FALSE);
      }
      sep = view_create(btn, SC(18), row_h - SC(1), tk_max(SC(10), btn->w - SC(36)), SC(1));
      if (sep != NULL) {
        widget_set_name(sep, "rf_sep");
        widget_use_style(sep, "rf_sep");
        widget_set_sensitive(sep, FALSE);
      }
      bar = view_create(btn, 0, SC(8), SC(3), row_h - SC(16));
      if (bar != NULL) {
        widget_set_name(bar, "rf_selbar");
        widget_use_style(bar, "rf_selbar");
        widget_set_sensitive(bar, FALSE);
        widget_set_visible(bar, FALSE);
      }
      rf_apply_row_sel(btn, sel);
      widget_on(btn, EVT_CLICK, on_rf_dir_click, NULL);
      y += row_h;
    }
  }
  scroll_view_set_virtual_h(sv, y + SC(6));
  scroll_view_set_offset(sv, 0, 0);
  sv_sync_bar(sv, y + SC(6));
  sb = sv_bar_of(sv);
  if (sb != NULL) widget_set_visible(sb, (y + SC(6) > sv->h) ? TRUE : FALSE);
}

static bool_t rf_fetch(const char* want_path, char** out_err) {
  const remote_host_t* h;
  remote_dir_t* dirs = NULL;
  int32_t n = 0;
  char* p = NULL;
  char* par = NULL;
  char* home = NULL;
  char* err = NULL;
  if (out_err != NULL) *out_err = NULL;
  h = remote_host_find(s_rf.host);
  if (h == NULL) {
    if (out_err != NULL) *out_err = xstrdup("remote host not found");
    return FALSE;
  }
  if (!remote_list_dirs(h, want_path, &p, &par, &home, &dirs, &n, &err)) {
    if (out_err != NULL) *out_err = xstrdup(err == NULL ? "failed to list folders" : err);
    TKMEM_FREE(err);
    TKMEM_FREE(p);
    TKMEM_FREE(par);
    TKMEM_FREE(home);
    remote_dirs_free(dirs, n);
    return FALSE;
  }
  rf_free_dirs();
  s_rf.dirs = dirs;
  s_rf.n = n;
  tk_strncpy(s_rf.path, p == NULL ? "" : p, sizeof(s_rf.path) - 1);
  tk_strncpy(s_rf.parent, par == NULL ? "" : par, sizeof(s_rf.parent) - 1);
  tk_strncpy(s_rf.home, home == NULL ? "" : home, sizeof(s_rf.home) - 1);
  s_rf.path[sizeof(s_rf.path) - 1] = '\0';
  s_rf.parent[sizeof(s_rf.parent) - 1] = '\0';
  s_rf.home[sizeof(s_rf.home) - 1] = '\0';
  TKMEM_FREE(p);
  TKMEM_FREE(par);
  TKMEM_FREE(home);
  return TRUE;
}

static ret_t rf_restyle_visit(void* ctx, const void* data) {
  widget_t* w = WIDGET(data);
  const char* path;
  (void)ctx;
  if (w == NULL || w->name == NULL || !tk_str_eq(w->name, "rf_dir")) return RET_OK;
  path = widget_get_prop_str(w, "rfpath", NULL);
  rf_apply_row_sel(w, (path != NULL && s_rf.sel[0] != '\0' && tk_str_eq(path, s_rf.sel)) ? TRUE : FALSE);
  return RET_OK;
}

static void rf_restyle_rows(void) {
  widget_t* sv = NULL;
  if (s_rf.dlg == NULL) return;
  sv = widget_lookup(s_rf.dlg, "rf_list", TRUE);
  if (sv != NULL) widget_foreach(sv, rf_restyle_visit, NULL);
  widget_invalidate_force(s_rf.dlg, NULL);
}

static void rf_navigate(const char* want_path) {
  char* err = NULL;
  if (!rf_fetch(want_path, &err)) {
    char msg[1200];
    tk_snprintf(msg, sizeof(msg), TR("Cannot open remote folder: %s"),
                err == NULL ? "?" : err);
    TKMEM_FREE(err);
    if (s_rf.dlg != NULL)
      rf_set_status(msg);
    else {
      add_system_item(msg);
      dialog_toast(msg, 3000);
    }
    return;
  }
  s_rf.sel[0] = '\0';
  s_rf.last_click_ms = 0;
  if (s_rf.dlg != NULL) {
    rf_populate_list();
    rf_update_ui();
    rf_set_status("");
  }
}

static void rf_close_dialog(void) {
  widget_t* dlg = s_rf.dlg;
  s_rf.dlg = NULL;
  if (dlg != NULL) window_close(dlg);
  rf_clear_state();
}

static ret_t on_rf_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_rf.dlg = NULL;
  rf_clear_state();
  return RET_OK;
}

static ret_t on_rf_dlg_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_ESCAPE) {
    rf_close_dialog();
    return RET_STOP;
  }
  return RET_OK;
}

static widget_t* rf_row_widget(widget_t* w) {
  while (w != NULL) {
    if (w->name != NULL && tk_str_eq(w->name, "rf_dir")) return w;
    w = w->parent;
  }
  return NULL;
}

static ret_t on_rf_dir_click(void* ctx, event_t* e) {
  widget_t* row = e == NULL ? NULL : rf_row_widget(WIDGET(e->target));
  const char* path = row == NULL ? NULL : widget_get_prop_str(row, "rfpath", NULL);
  uint64_t now;
  (void)ctx;
  if (path == NULL || path[0] == '\0') return RET_STOP;
  now = now_ms();
  if (s_rf.sel[0] != '\0' && tk_str_eq(s_rf.sel, path) && now >= s_rf.last_click_ms &&
      now - s_rf.last_click_ms <= 600) {
    char want[1024];
    tk_strncpy(want, path, sizeof(want) - 1);
    want[sizeof(want) - 1] = '\0';
    rf_navigate(want);
    return RET_STOP;
  }
  tk_strncpy(s_rf.sel, path, sizeof(s_rf.sel) - 1);
  s_rf.sel[sizeof(s_rf.sel) - 1] = '\0';
  s_rf.last_click_ms = now;
  rf_restyle_rows();
  return RET_STOP;
}

static ret_t on_rf_up_click(void* ctx, event_t* e) {
  char want[1024];
  (void)ctx;
  (void)e;
  if (s_rf.parent[0] == '\0' || tk_str_eq(s_rf.parent, s_rf.path)) return RET_OK;
  tk_strncpy(want, s_rf.parent, sizeof(want) - 1);
  want[sizeof(want) - 1] = '\0';
  rf_navigate(want);
  return RET_OK;
}

static ret_t on_rf_refresh_click(void* ctx, event_t* e) {
  char want[1024];
  (void)ctx;
  (void)e;
  if (s_rf.path[0] == '\0') return RET_OK;
  tk_strncpy(want, s_rf.path, sizeof(want) - 1);
  want[sizeof(want) - 1] = '\0';
  rf_navigate(want);
  return RET_OK;
}

static void rf_new_commit(void) {
  widget_t* dlg = top_dialog("dlg_input");
  widget_t* ed = dlg == NULL ? NULL : widget_lookup(dlg, "ed_value", TRUE);
  char name[512] = {0};
  char* s = name;
  size_t len;
  const remote_host_t* h = NULL;
  char* newpath = NULL;
  char* err = NULL;
  char created[1024];
  if (ed != NULL) widget_get_text_utf8(ed, name, sizeof(name));
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  len = strlen(s);
  while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
    s[--len] = '\0';
  }
  if (len == 0) {
    dialog_toast(TR("Folder name cannot be empty"), 2500);
    return;
  }
  if (dlg != NULL) window_close(dlg);
  if (s_rf.host[0] == '\0' || s_rf.path[0] == '\0') return;
  h = remote_host_find(s_rf.host);
  if (h == NULL) return;
  if (!remote_mkdir(h, s_rf.path, s, &newpath, &err)) {
    char msg[1024];
    tk_snprintf(msg, sizeof(msg), TR("New folder failed: %s"), err == NULL ? "?" : err);
    TKMEM_FREE(err);
    if (s_rf.dlg != NULL) rf_set_status(msg);
    dialog_toast(msg, 3000);
    return;
  }
  tk_strncpy(created, newpath == NULL ? "" : newpath, sizeof(created) - 1);
  created[sizeof(created) - 1] = '\0';
  TKMEM_FREE(newpath);
  if (!rf_fetch(created, &err)) {
    char msg[1200];
    tk_snprintf(msg, sizeof(msg), TR("Cannot open remote folder: %s"),
                err == NULL ? "?" : err);
    TKMEM_FREE(err);
    if (s_rf.dlg != NULL) rf_set_status(msg);
    return;
  }
  s_rf.sel[0] = '\0';
  s_rf.last_click_ms = 0;
  if (s_rf.dlg != NULL) {
    char msg[1100];
    tk_snprintf(msg, sizeof(msg), TR("New folder created: %s"), created);
    rf_populate_list();
    rf_update_ui();
    rf_set_status(msg);
  }
}

static ret_t on_rf_new_ok(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  rf_new_commit();
  return RET_STOP;
}

static ret_t on_rf_new_cancel(void* ctx, event_t* e) {
  widget_t* dlg = top_dialog("dlg_input");
  (void)ctx;
  (void)e;
  if (dlg != NULL) window_close(dlg);
  return RET_OK;
}

static ret_t on_rf_new_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER) {
    rf_new_commit();
    return RET_STOP;
  }
  if (ke->key == TK_KEY_ESCAPE) {
    widget_t* dlg = top_dialog("dlg_input");
    if (dlg != NULL) window_close(dlg);
    return RET_STOP;
  }
  return RET_OK;
}

static ret_t on_rf_new_click(void* ctx, event_t* e) {
  widget_t* dlg;
  widget_t* ed;
  widget_t* ok_btn;
  widget_t* cancel_btn;
  (void)ctx;
  (void)e;
  if (s_rf.dlg == NULL || s_rf.path[0] == '\0') return RET_OK;
  dlg = open_dialog("dlg_input");
  if (dlg == NULL) return RET_OK;
  disable_im_recursive(dlg);
  set_dialog_text(dlg, "lb_title", TR("New folder"));
  ed = widget_lookup(dlg, "ed_value", TRUE);
  if (ed != NULL) {
    widget_set_text_utf8(ed, "");
    edit_set_tips(ed, TR("Folder name"));
    widget_set_focused(ed, TRUE);
    input_method_request(input_method(), ed);
    widget_on(ed, EVT_KEY_DOWN, on_rf_new_key, NULL);
  }
  ok_btn = widget_lookup(dlg, "btn_ok", TRUE);
  cancel_btn = widget_lookup(dlg, "btn_cancel", TRUE);
  if (ok_btn != NULL) widget_on(ok_btn, EVT_CLICK, on_rf_new_ok, NULL);
  if (cancel_btn != NULL) widget_on(cancel_btn, EVT_CLICK, on_rf_new_cancel, NULL);
  return RET_OK;
}

static ret_t on_rf_select_click(void* ctx, event_t* e) {
  char dir[1024];
  char host[128];
  const char* chosen = (s_rf.sel[0] != '\0') ? s_rf.sel : s_rf.path;
  (void)ctx;
  (void)e;
  if (chosen[0] == '\0' || s_rf.host[0] == '\0') return RET_OK;
  tk_strncpy(dir, chosen, sizeof(dir) - 1);
  dir[sizeof(dir) - 1] = '\0';
  tk_strncpy(host, s_rf.host, sizeof(host) - 1);
  host[sizeof(host) - 1] = '\0';
  rf_close_dialog();
  log_debug("piGui: 选择远程文件夹 host=%s dir=%s\n", host, dir);
  catalog_add_project_host(&(a.catalog), dir, host);
  start_process_host(dir, host);
  refresh_sidebar_now();
  return RET_OK;
}

static void remote_folder_open(const char* host_name) {
  const remote_host_t* h;
  widget_t* dlg;
  widget_t* btn;
  char* err = NULL;
  if (host_name == NULL || host_name[0] == '\0') return;
  if (s_rf.dlg != NULL) return;
  h = remote_host_find(host_name);
  if (h == NULL) {
    add_system_item_f(TR("Cannot open remote folder: %s"), TR("remote host not found"));
    return;
  }
  rf_clear_state();
  tk_strncpy(s_rf.host, host_name, sizeof(s_rf.host) - 1);
  if (!rf_fetch("", &err)) {
    char msg[1200];
    tk_snprintf(msg, sizeof(msg), TR("Cannot open remote folder: %s"), err == NULL ? "?" : err);
    TKMEM_FREE(err);
    add_system_item(msg);
    dialog_toast(msg, 3000);
    rf_clear_state();
    return;
  }
  dlg = open_dialog_no_fit("dlg_remote_folder");
  if (dlg == NULL) {
    rf_clear_state();
    return;
  }
  disable_im_recursive(dlg);
  s_rf.dlg = dlg;
  set_dialog_text(dlg, "lb_title", TR("Choose a folder"));
  btn = widget_lookup(dlg, "btn_rf_up", TRUE);
  if (btn != NULL) {
    char buf[128];
    tk_snprintf(buf, sizeof(buf), "\xe2\x86\x91  %s", TR("Up"));
    widget_set_text_utf8(btn, buf);
    widget_on(btn, EVT_CLICK, on_rf_up_click, NULL);
  }
  btn = widget_lookup(dlg, "btn_rf_new", TRUE);
  if (btn != NULL) {
    char buf[128];
    tk_snprintf(buf, sizeof(buf), "+  %s", TR("New folder"));
    widget_set_text_utf8(btn, buf);
    widget_on(btn, EVT_CLICK, on_rf_new_click, NULL);
  }
  btn = widget_lookup(dlg, "btn_rf_cancel", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_close_dialog, NULL);
  btn = widget_lookup(dlg, "btn_rf_ok", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_rf_select_click, NULL);
  btn = widget_lookup(dlg, "btn_rf_close", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_close_dialog, NULL);
  btn = widget_lookup(dlg, "btn_rf_refresh", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_rf_refresh_click, NULL);
  {
    widget_t* sv = widget_lookup(dlg, "rf_list", TRUE);
    if (sv != NULL) {
      widget_on(sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, sv);
      sv_wire(sv);
    }
  }
  widget_on(dlg, EVT_KEY_DOWN, on_rf_dlg_key, NULL);
  widget_on(dlg, EVT_DESTROY, on_rf_dlg_destroy, NULL);
  rf_populate_list();
  rf_update_ui();
  rf_set_status("");
  log_debug("piGui: 打开远程文件夹选择器 host=%s path=%s dirs=%d\n", s_rf.host, s_rf.path,
            (int)s_rf.n);
}

/* 「打开」（左边竖栏最上）= 选一个新的文件夹，在那个文件夹里开会话。
 * 要在已经打开的项目里新建会话，用侧栏项目行右边的「+」（或 Ctrl+N）。 */
static ret_t on_btn_folder(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  log_debug("piGui: 按了「打开」（左边最上那个）：选一个文件夹，在那个文件夹里开 pi\n");
  add_folder_start();
  return RET_OK;
}

static ret_t on_btn_refresh(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  catalog_rescan();
  return RET_OK;
}

/* ==================== 远端主机管理界面 ==================== */

static widget_t* s_remote_dlg = NULL;
static widget_t* s_remote_edit_dlg = NULL;
static widget_t* s_quit_dlg = NULL;
static char s_remote_edit_old[128] = "";
static char s_remote_del_name[128] = "";
static remote_disc_t* s_disc_list = NULL;
static int32_t s_disc_n = 0;
static tk_thread_t* s_disc_thread = NULL;
static tk_mutex_t* s_disc_lock = NULL;
static bool_t s_disc_scanning = FALSE;
static bool_t s_disc_pending = FALSE;
static bool_t s_disc_new_ready = FALSE;
static remote_disc_t* s_disc_new_list = NULL;
static int32_t s_disc_new_n = 0;
static bool_t s_local_probe_valid = FALSE;
static int32_t s_local_probe_port = 0;
static char s_local_probe_token[192] = "";
static bool_t s_local_probe_online = FALSE;
static char s_local_probe_detail[512] = "";
typedef struct _remote_probe_job_t {
  bool_t for_edit;
  bool_t is_start;
  uint64_t gen;
  char name[128];
  remote_host_t host;
  bool_t done;
  bool_t ok;
  char* info;
  char* err;
  tk_mutex_t* lock;
} remote_probe_job_t;
static remote_probe_job_t* s_probe_job = NULL;
static tk_thread_t* s_probe_thread = NULL;
static uint64_t s_redit_gen = 0;
#define REMOTE_STATUS_MAX 64
typedef struct _remote_status_t {
  char name[128];
  bool_t valid;
  bool_t online;
  char detail[512];
} remote_status_t;
static remote_status_t s_remote_status[REMOTE_STATUS_MAX];
static char s_local_port[16] = "";
static char s_local_token[192] = "";
static bool_t s_local_cfg_loaded = FALSE;

static remote_status_t* remote_status_find(const char* name, bool_t create) {
  int32_t i, free_i = -1;
  if (name == NULL || name[0] == '\0') return NULL;
  for (i = 0; i < REMOTE_STATUS_MAX; i++) {
    if (s_remote_status[i].name[0] != '\0' && tk_str_eq(s_remote_status[i].name, name)) {
      return &s_remote_status[i];
    }
    if (free_i < 0 && s_remote_status[i].name[0] == '\0') free_i = i;
  }
  if (!create || free_i < 0) return NULL;
  memset(&s_remote_status[free_i], 0, sizeof(s_remote_status[free_i]));
  tk_strncpy(s_remote_status[free_i].name, name, sizeof(s_remote_status[free_i].name) - 1);
  return &s_remote_status[free_i];
}

static void remote_status_set(const char* name, bool_t online, const char* detail) {
  remote_status_t* st = remote_status_find(name, TRUE);
  if (st == NULL) return;
  st->valid = TRUE;
  st->online = online;
  tk_strncpy(st->detail, detail == NULL ? "" : detail, sizeof(st->detail) - 1);
}

static void remote_status_invalidate(const char* name) {
  remote_status_t* st = remote_status_find(name, FALSE);
  if (st != NULL) st->valid = FALSE;
}

static const char* remote_ev_host(event_t* e) {
  widget_t* w = (e == NULL) ? NULL : WIDGET(e->target);
  if (w == NULL) return NULL;
  return widget_get_prop_str(w, "rhost", NULL);
}

/* ping 信息第一行（agent v1 · os · user@host）；后面的 sessions 路径不往紧凑状态行里塞 */
static void remote_info_head(const char* info, char* out, size_t cap) {
  size_t n;
  if (out == NULL || cap == 0) return;
  out[0] = '\0';
  if (info == NULL) return;
  {
    const char* nl = strchr(info, '\n');
    n = nl == NULL ? strlen(info) : (size_t)(nl - info);
  }
  if (n >= cap) n = cap - 1;
  memcpy(out, info, n);
  out[n] = '\0';
}

/* 列表里的状态行更短：只要 agent v1 · os（user@host 留给详情/发现列表） */
static void remote_info_brief(const char* info, char* out, size_t cap) {
  const char* sep1;
  const char* sep2;
  size_t n;
  remote_info_head(info, out, cap);
  sep1 = strstr(out, " · ");
  sep2 = sep1 == NULL ? NULL : strstr(sep1 + 3, " · ");
  if (sep2 != NULL) {
    n = (size_t)(sep2 - out);
    if (n < cap) out[n] = '\0';
  }
}

static char* remote_dlg_field(widget_t* dlg, const char* name) {
  char buf[1024] = {0};
  widget_t* w = widget_lookup(dlg, name, TRUE);
  if (w != NULL) widget_get_text_utf8(w, buf, sizeof(buf));
  return xstrdup(buf);
}

static void remote_edit_set(widget_t* dlg, const char* name, const char* text) {
  widget_t* w = widget_lookup(dlg, name, TRUE);
  if (w != NULL) widget_set_text_utf8(w, text == NULL ? "" : text);
}

static void remote_gen_token(char* out, size_t cap) {
  static uint64_t seed = 0;
  static const char* hex = "0123456789abcdef";
  size_t i, n;
  if (out == NULL || cap == 0) return;
  if (seed == 0) seed = (uint64_t)now_epoch_ms() ^ (uint64_t)(uintptr_t)&seed;
  n = cap - 1;
  if (n > 24) n = 24;
  for (i = 0; i < n; i++) {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    out[i] = hex[(seed >> 33) & 0xF];
  }
  out[n] = '\0';
}

static const char* remote_net_host(const char* host) {
  const char* at = host == NULL ? NULL : strrchr(host, '@');
  return (at != NULL && at[1] != '\0') ? at + 1 : host;
}

static bool_t remote_is_local_host(const char* host) {
  const char* h = remote_net_host(host);
  return (ascii_ieq(h, "127.0.0.1") || ascii_ieq(h, "localhost") || tk_str_eq(h, "::1")) ? TRUE
                                                                                       : FALSE;
}

/* token 会嵌入远端启动命令（node -e / PowerShell），限定安全字符避免注入 */
static bool_t remote_token_safe(const char* token) {
  size_t i, n;
  if (token == NULL) return FALSE;
  n = strlen(token);
  if (n == 0 || n > 128) return FALSE;
  for (i = 0; i < n; i++) {
    unsigned char c = (unsigned char)token[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          c == '.' || c == '_' || c == '-'))
      return FALSE;
  }
  return TRUE;
}

static char* remote_agent_script_b64(void) {
  const char* root = app_res_root();
  char* path = (root != NULL && root[0] != '\0')
                   ? path_join(root, "assets/default/raw/agent/pigui-agent.js")
                   : xstrdup("res/assets/default/raw/agent/pigui-agent.js");
  char* data;
  char* b64 = NULL;
  size_t len = 0;
  if (path == NULL) return NULL;
  data = read_file_all(path, &len);
  TKMEM_FREE(path);
  if (data == NULL || len <= 0) {
    TKMEM_FREE(data);
    return NULL;
  }
  b64 = base64_encode(data, (int32_t)len);
  TKMEM_FREE(data);
  return b64;
}

static char* remote_ps_encoded(const char* script) {
  size_t i, n;
  unsigned char* buf;
  char* out;
  if (script == NULL) return NULL;
  n = strlen(script);
  buf = (unsigned char*)TKMEM_ALLOC(n * 2 + 2);
  if (buf == NULL) return NULL;
  for (i = 0; i < n; i++) {
    buf[i * 2] = (unsigned char)script[i];
    buf[i * 2 + 1] = 0;
  }
  buf[n * 2] = 0;
  buf[n * 2 + 1] = 0;
  out = base64_encode(buf, (int32_t)(n * 2));
  TKMEM_FREE(buf);
  return out;
}

static bool_t remote_run_process(char* const* argv, const char* input, char** out_text) {
  str_t out;
  int32_t code = -1;
  ret_t ret;
  str_init(&out, 0);
  ret = tk_process_run(NULL, argv, input, input == NULL ? 0 : (uint32_t)strlen(input), &out, 4000,
                       &code);
  if (out_text != NULL) *out_text = xstrdup(out.str == NULL ? "" : out.str);
  str_reset(&out);
  return (ret == RET_OK && code == 0) ? TRUE : FALSE;
}

#define LOCAL_AGENT_MAX 8
typedef struct _local_agent_t {
  tk_process_t* proc;
  int32_t port;
  char token[192];
} local_agent_t;
static local_agent_t s_local_agents[LOCAL_AGENT_MAX];

static void local_agent_cleanup_dead(void) {
  int32_t i;
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL && !tk_process_is_alive(s_local_agents[i].proc)) {
      tk_process_destroy(s_local_agents[i].proc);
      memset(&s_local_agents[i], 0, sizeof(s_local_agents[i]));
    }
  }
}

static local_agent_t* local_agent_find_port(int32_t port) {
  int32_t i;
  local_agent_cleanup_dead();
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL && s_local_agents[i].port == port) return &s_local_agents[i];
  }
  return NULL;
}

static bool_t local_agent_has_live(void) {
  int32_t i;
  bool_t any = FALSE;
  local_agent_cleanup_dead();
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL) any = TRUE;
  }
  return any;
}

static void local_agent_stop_all(void) {
  int32_t i;
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL) {
      tk_process_t* proc = s_local_agents[i].proc;
      s_local_agents[i].proc = NULL;
      tk_process_terminate(proc);
      tk_process_destroy(proc);
      memset(&s_local_agents[i], 0, sizeof(s_local_agents[i]));
    }
  }
}

static void local_agent_detach_all(void) {
  int32_t i;
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL) {
      tk_process_t* proc = s_local_agents[i].proc;
      s_local_agents[i].proc = NULL;
      tk_process_detach(proc);
      memset(&s_local_agents[i], 0, sizeof(s_local_agents[i]));
    }
  }
}

static void local_service_load(void) {
  char* path;
  char* text;
  cJSON* root;
  if (s_local_cfg_loaded) return;
  s_local_cfg_loaded = TRUE;
  tk_strncpy(s_local_port, "8765", sizeof(s_local_port) - 1);
  s_local_token[0] = '\0';
  path = path_join(app_state_dir(), "local-service.json");
  if (path == NULL) return;
  text = read_file_all(path, NULL);
  TKMEM_FREE(path);
  if (text == NULL) return;
  root = cJSON_Parse(text);
  TKMEM_FREE(text);
  if (root == NULL) return;
  {
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, "port");
    if (cJSON_IsNumber(v) && v->valuedouble > 0 && v->valuedouble <= 65535) {
      tk_snprintf(s_local_port, sizeof(s_local_port), "%d", (int)v->valuedouble);
    }
    v = cJSON_GetObjectItemCaseSensitive(root, "token");
    if (cJSON_IsString(v) && v->valuestring != NULL) {
      tk_strncpy(s_local_token, v->valuestring, sizeof(s_local_token) - 1);
    }
  }
  cJSON_Delete(root);
}

static void local_service_save_cfg(const char* port_s, const char* token) {
  char* base = app_state_dir();
  char* path;
  cJSON* root;
  char* text;
  if (base == NULL) return;
  path_ensure_dir(base);
  path = path_join(base, "local-service.json");
  TKMEM_FREE(base);
  if (path == NULL) return;
  root = cJSON_CreateObject();
  if (root == NULL) {
    TKMEM_FREE(path);
    return;
  }
  cJSON_AddNumberToObject(root, "port", atoi(port_s));
  cJSON_AddStringToObject(root, "token", token == NULL ? "" : token);
  text = cJSON_Print(root);
  cJSON_Delete(root);
  if (text != NULL) {
    write_file_all(path, text, strlen(text));
    cJSON_free(text);
  }
  TKMEM_FREE(path);
  tk_strncpy(s_local_port, port_s == NULL ? "8765" : port_s, sizeof(s_local_port) - 1);
  tk_strncpy(s_local_token, token == NULL ? "" : token, sizeof(s_local_token) - 1);
}

static bool_t remote_start_local_agent(int32_t port, const char* token, char** err_msg) {
  char* node = pi_find_node_bin();
  char* script = NULL;
  const char* root = app_res_root();
  char port_s[24];
  int32_t i;
  if (local_agent_find_port(port) != NULL) {
    TKMEM_FREE(node);
    return TRUE;
  }
  local_agent_cleanup_dead();
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc == NULL) break;
  }
  if (i >= LOCAL_AGENT_MAX) {
    if (err_msg != NULL) *err_msg = xstrdup("本机 agent 数量已达上限");
    TKMEM_FREE(node);
    return FALSE;
  }
  script = (root != NULL && root[0] != '\0')
               ? path_join(root, "assets/default/raw/agent/pigui-agent.js")
               : xstrdup("res/assets/default/raw/agent/pigui-agent.js");
  if (script == NULL) {
    TKMEM_FREE(node);
    return FALSE;
  }
  tk_snprintf(port_s, sizeof(port_s), "%d", (int)port);
  {
    char* argv[] = {node == NULL ? (char*)"node" : node,
                    script,
                    (char*)"--port",
                    port_s,
                    (char*)"--token",
                    (char*)token,
                    (char*)"--bind",
                    (char*)"0.0.0.0",
                    NULL};
    tk_process_t* proc = tk_process_create();
    char* perr = NULL;
    char* adir = app_state_dir();
    char* alog = adir == NULL ? NULL : path_join(adir, "local-agent.log");
    if (proc == NULL || tk_process_start(proc, NULL, argv, NULL, alog, &perr) != RET_OK) {
      if (err_msg != NULL)
        *err_msg = xstrdupf("本机 agent 启动失败：%s", perr == NULL ? "?" : perr);
      TKMEM_FREE(perr);
      if (proc != NULL) tk_process_destroy(proc);
      TKMEM_FREE(alog);
      TKMEM_FREE(adir);
      TKMEM_FREE(node);
      TKMEM_FREE(script);
      return FALSE;
    }
    TKMEM_FREE(alog);
    TKMEM_FREE(adir);
    sleep_ms(200);
    {
      int32_t acode = -1;
      bool_t aalive = tk_process_is_alive(proc);
      if (!aalive) tk_process_get_exit_code(proc, &acode);
      app_logf("步骤：本机 agent 已启动 port=%d node=%s script=%s alive=%d code=%d", (int)port,
               node == NULL ? "(null)" : node, script, (int)aalive, (int)acode);
      if (!aalive) {
        if (err_msg != NULL) {
          *err_msg = xstrdupf("本机 agent 启动后立即退出（code=%d），端口 %d 可能已被占用",
                              (int)acode, (int)port);
        }
        tk_process_destroy(proc);
        TKMEM_FREE(node);
        TKMEM_FREE(script);
        return FALSE;
      }
    }
    s_local_agents[i].proc = proc;
    s_local_agents[i].port = port;
    tk_strncpy(s_local_agents[i].token, token == NULL ? "" : token,
               sizeof(s_local_agents[i].token) - 1);
  }
  TKMEM_FREE(node);
  TKMEM_FREE(script);
  return TRUE;
}

static bool_t remote_start_agent(const char* host_input, int32_t port, const char* token,
                                 char** out_info, char** err_msg) {
  char* b64 = NULL;
  char* bootstrap = NULL;
  char* target = (char*)host_input;
  char* output = NULL;
  bool_t started = FALSE;
  bool_t local = remote_is_local_host(host_input);
  if (out_info != NULL) *out_info = NULL;
  if (err_msg != NULL) *err_msg = NULL;
  app_logf("步骤：启动远端服务 host=%s port=%d local=%d", host_input, (int)port, (int)local);
  b64 = remote_agent_script_b64();
  if (b64 == NULL) {
    if (err_msg != NULL) *err_msg = xstrdup("找不到内置的 pigui-agent.js（资源缺失）");
    return FALSE;
  }
  bootstrap = xstrdupf(
      "const fs=require('fs'),os=require('os'),p=require('path'),cp=require('child_process');"
      "let d='';process.stdin.on('data',c=>d+=c).on('end',()=>{"
      "const f=p.join(os.homedir(),'.pi','agent','bin','pigui-agent.js');"
      "fs.mkdirSync(p.dirname(f),{recursive:true});"
      "fs.writeFileSync(f,Buffer.from(d.trim(),'base64'));"
      "const c=cp.spawn(process.execPath,[f],{detached:true,stdio:'ignore',"
      "env:{...process.env,PIGUI_AGENT_PORT:'%d',PIGUI_AGENT_TOKEN:'%s',PIGUI_AGENT_BIND:'0.0.0.0'}});"
      "c.unref();console.log('PIGUI_AGENT_STARTED');process.exit(0);});",
      (int)port, token == NULL ? "" : token);
  if (bootstrap == NULL) {
    TKMEM_FREE(b64);
    return FALSE;
  }
  if (local) {
    started = remote_start_local_agent(port, token, err_msg);
    if (!started) {
      remote_host_t pre;
      char* info = NULL;
      char* perr = NULL;
      memset(&pre, 0, sizeof(pre));
      pre.name = (char*)"tmp";
      pre.host = (char*)"127.0.0.1";
      pre.port = port;
      pre.token = (char*)token;
      if (remote_ping_info(&pre, &info, &perr)) {
        started = TRUE;
        if (err_msg != NULL && *err_msg != NULL) {
          TKMEM_FREE(*err_msg);
          *err_msg = NULL;
        }
      }
      TKMEM_FREE(info);
      TKMEM_FREE(perr);
    }
  } else {
    char* ssh = platform_find_in_path("ssh");
    char* cmd = xstrdupf("node -e \"%s\"", bootstrap);
    char* argv[] = {ssh == NULL ? (char*)"ssh" : ssh,
                    (char*)"-o",
                    (char*)"BatchMode=yes",
                    (char*)"-o",
                    (char*)"ConnectTimeout=6",
                    (char*)"-o",
                    (char*)"StrictHostKeyChecking=accept-new",
                    target,
                    cmd,
                    NULL};
    remote_run_process(argv, b64, &output);
    started = (output != NULL && strstr(output, "PIGUI_AGENT_STARTED") != NULL) ? TRUE : FALSE;
    TKMEM_FREE(cmd);
    TKMEM_FREE(ssh);
    if (!started) {
      /* POSIX shell 不行就试 Windows 远端 PowerShell（-EncodedCommand 避开 cmd 引号问题） */
      char* ps_script = xstrdupf(
          "$ErrorActionPreference='Stop';$b=[Console]::In.ReadToEnd();"
          "$f=Join-Path $env:USERPROFILE '.pi\\agent\\bin\\pigui-agent.js';"
          "New-Item -ItemType Directory -Force (Split-Path $f) | Out-Null;"
          "[IO.File]::WriteAllBytes($f,[Convert]::FromBase64String($b.Trim()));"
          "$env:PIGUI_AGENT_PORT='%d';$env:PIGUI_AGENT_TOKEN='%s';$env:PIGUI_AGENT_BIND='0.0.0.0';"
          "Start-Process -FilePath 'node' -ArgumentList ('\"'+$f+'\"') -WindowStyle Hidden;"
          "Write-Output 'PIGUI_AGENT_STARTED'",
          (int)port, token == NULL ? "" : token);
      char* enc = ps_script == NULL ? NULL : remote_ps_encoded(ps_script);
      TKMEM_FREE(ps_script);
      if (enc != NULL) {
        char* ssh2 = platform_find_in_path("ssh");
        char* cmd2 = xstrdupf("powershell -NoProfile -ExecutionPolicy Bypass -EncodedCommand %s", enc);
        char* argv2[] = {ssh2 == NULL ? (char*)"ssh" : ssh2,
                         (char*)"-o",
                         (char*)"BatchMode=yes",
                         (char*)"-o",
                         (char*)"ConnectTimeout=6",
                         (char*)"-o",
                         (char*)"StrictHostKeyChecking=accept-new",
                         target,
                         cmd2,
                         NULL};
        char* output2 = NULL;
        TKMEM_FREE(output);
        output = NULL;
        remote_run_process(argv2, b64, &output2);
        started = (output2 != NULL && strstr(output2, "PIGUI_AGENT_STARTED") != NULL) ? TRUE : FALSE;
        if (!started) {
          TKMEM_FREE(output);
          output = output2;
        } else {
          TKMEM_FREE(output2);
        }
        TKMEM_FREE(cmd2);
        TKMEM_FREE(ssh2);
        TKMEM_FREE(enc);
      }
      if (!started && err_msg != NULL) {
        *err_msg = xstrdupf("通过 SSH 启动远端服务失败（需要配置免密登录/密钥）：%s",
                            output == NULL ? "?" : output);
      }
    }
  }
  TKMEM_FREE(output);
  TKMEM_FREE(bootstrap);
  TKMEM_FREE(b64);
  if (started && out_info != NULL) {
    remote_host_t tmp;
    char* info = NULL;
    char* err = NULL;
    int32_t tries;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = (char*)"tmp";
    tmp.host = (char*)host_input;
    tmp.port = port;
    tmp.token = (char*)token;
    for (tries = 0; tries < 6; tries++) {
      app_logf("步骤：等待远端服务可连（第 %d 次）", (int)(tries + 1));
      if (remote_ping_info(&tmp, &info, &err)) break;
      app_logf("步骤：远端 ping 失败: %s", err == NULL ? "?" : err);
      TKMEM_FREE(err);
      err = NULL;
      sleep_ms(250);
    }
    if (info != NULL) {
      *out_info = info;
    } else {
      *out_info = xstrdupf("Service started; waiting for %s:%d to be reachable%s%s",
                           remote_net_host(host_input), (int)port, err == NULL ? "" : ": ",
                           err == NULL ? "" : err);
      TKMEM_FREE(err);
    }
  }
  return started;
}

static void remote_dlg_populate(widget_t* dlg);
static void remote_edit_open(const remote_host_t* h);
static void remote_edit_open_ex(const remote_host_t* h, const char* pf_name, const char* pf_host,
                                int32_t pf_port, const char* hint);

static void remote_disc_clear(void) {
  remote_disc_list_free(s_disc_list, s_disc_n);
  s_disc_list = NULL;
  s_disc_n = 0;
}

typedef struct _remote_disc_job_t {
  int32_t probe_port;
  char probe_token[192];
} remote_disc_job_t;

static void* remote_disc_worker(void* args) {
  remote_disc_t* list = NULL;
  int32_t n = 0, i, keep = 0;
  bool_t show_local = FALSE;
  bool_t probe_valid = FALSE, probe_online = FALSE;
  char probe_detail[512];
  remote_disc_job_t* job = (remote_disc_job_t*)args;
  probe_detail[0] = '\0';
  if (job != NULL && job->probe_port > 0 && job->probe_token[0] != '\0') {
    remote_host_t tmp;
    char* info = NULL;
    char* perr = NULL;
    memset(&tmp, 0, sizeof(tmp));
    tmp.name = (char*)"devprobe";
    tmp.host = (char*)"127.0.0.1";
    tmp.port = job->probe_port;
    tmp.token = job->probe_token;
    probe_valid = TRUE;
    probe_online = remote_ping_info(&tmp, &info, &perr);
    if (probe_online && info != NULL) {
      remote_info_head(info, probe_detail, sizeof(probe_detail));
    }
    TKMEM_FREE(info);
    TKMEM_FREE(perr);
  }
  n = remote_discover_lan(700, &list);
#ifdef PIGUI_ENABLE_TEST_HOOKS
  show_local = platform_env_get_bool("PIGUI_SHOW_LOCAL_DISCOVERY");
#else
  (void)show_local;
#endif
  if (!show_local && list != NULL) {
    for (i = 0; i < n; i++) {
      if (remote_disc_is_local(&list[i])) continue;
      if (keep != i) list[keep] = list[i];
      keep++;
    }
    n = keep;
  }
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  if (s_disc_new_list != NULL) remote_disc_list_free(s_disc_new_list, s_disc_new_n);
  s_disc_new_list = list;
  s_disc_new_n = n;
  s_disc_new_ready = TRUE;
  if (probe_valid) {
    s_local_probe_valid = TRUE;
    s_local_probe_port = job == NULL ? 0 : job->probe_port;
    tk_strncpy(s_local_probe_token, job == NULL ? "" : job->probe_token,
               sizeof(s_local_probe_token) - 1);
    s_local_probe_online = probe_online;
    tk_strncpy(s_local_probe_detail, probe_detail, sizeof(s_local_probe_detail) - 1);
  }
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
  if (job != NULL) {
    TKMEM_FREE(job);
  }
  return NULL;
}

static void remote_disc_rescan_async(void) {
  if (s_disc_lock == NULL) s_disc_lock = tk_mutex_create();
  if (s_disc_scanning) {
    s_disc_pending = TRUE;
    return;
  }
  if (s_disc_thread != NULL) {
    tk_thread_join(s_disc_thread);
    tk_thread_destroy(s_disc_thread);
    s_disc_thread = NULL;
  }
  s_disc_pending = FALSE;
  s_disc_scanning = TRUE;
  {
    remote_disc_job_t* job = (remote_disc_job_t*)TKMEM_ZALLOC(remote_disc_job_t);
    if (job != NULL) {
      job->probe_port = atoi(s_local_port);
      if (job->probe_port <= 0 || job->probe_port > 65535) job->probe_port = REMOTE_DEFAULT_PORT;
      tk_strncpy(job->probe_token, s_local_token, sizeof(job->probe_token) - 1);
    }
    s_disc_thread = tk_thread_create(remote_disc_worker, job);
    if (s_disc_thread == NULL || tk_thread_start(s_disc_thread) != RET_OK) {
      if (s_disc_thread != NULL) tk_thread_destroy(s_disc_thread);
      s_disc_thread = NULL;
      s_disc_scanning = FALSE;
      s_disc_pending = TRUE;
      TKMEM_FREE(job);
    }
  }
}

static void remote_disc_shutdown(void) {
  if (s_disc_thread != NULL) {
    tk_thread_join(s_disc_thread);
    tk_thread_destroy(s_disc_thread);
    s_disc_thread = NULL;
  }
  s_disc_scanning = FALSE;
  s_disc_pending = FALSE;
  if (s_disc_new_list != NULL) {
    remote_disc_list_free(s_disc_new_list, s_disc_new_n);
    s_disc_new_list = NULL;
    s_disc_new_n = 0;
  }
  s_disc_new_ready = FALSE;
  if (s_disc_lock != NULL) {
    tk_mutex_destroy(s_disc_lock);
    s_disc_lock = NULL;
  }
  remote_disc_clear();
}

static ret_t remote_scan_tick(const timer_info_t* timer) {
  bool_t got = FALSE;
  remote_disc_t* list = NULL;
  int32_t n = 0;
  (void)timer;
  if (s_remote_dlg == NULL) return RET_REMOVE;
  if (s_disc_new_ready) {
    if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
    list = s_disc_new_list;
    n = s_disc_new_n;
    s_disc_new_list = NULL;
    s_disc_new_n = 0;
    s_disc_new_ready = FALSE;
    if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
    if (s_disc_thread != NULL) {
      tk_thread_join(s_disc_thread);
      tk_thread_destroy(s_disc_thread);
      s_disc_thread = NULL;
    }
    s_disc_scanning = FALSE;
    remote_disc_list_free(s_disc_list, s_disc_n);
    s_disc_list = list;
    s_disc_n = n;
    app_logf("步骤：mDNS 局域网发现 %d 个服务", (int)s_disc_n);
    got = TRUE;
  }
  if (s_disc_pending && !s_disc_scanning) remote_disc_rescan_async();
  if (got && s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  return RET_REPEAT;
}

static bool_t remote_host_matches_disc(const remote_host_t* h, const remote_disc_t* d) {
  const char* net = remote_net_host(h->host);
  if (h == NULL || d == NULL || net == NULL || d->host == NULL) return FALSE;
  return (h->port == d->port && tk_str_ieq(net, d->host)) ? TRUE : FALSE;
}

static void local_service_refresh_ui(widget_t* dlg) {
  widget_t* st;
  widget_t* info_w;
  widget_t* b_start;
  widget_t* b_stop;
  widget_t* b_copy;
  char* port_s;
  char* token;
  int32_t port;
  local_agent_t* la;
  char* pinfo = NULL;
  char* perr = NULL;
  bool_t tracked = FALSE;
  bool_t online = FALSE;
  char status[128];
  char infobuf[512];
  if (dlg == NULL) return;
  st = widget_lookup(dlg, "lb_local_status", TRUE);
  info_w = widget_lookup(dlg, "lb_local_info", TRUE);
  b_start = widget_lookup(dlg, "btn_local_start", TRUE);
  b_stop = widget_lookup(dlg, "btn_local_stop", TRUE);
  b_copy = widget_lookup(dlg, "btn_local_copy", TRUE);
  port_s = remote_dlg_field(dlg, "ed_local_port");
  token = remote_dlg_field(dlg, "ed_local_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) port = REMOTE_DEFAULT_PORT;
  la = local_agent_find_port(port);
  if (la == NULL) {
    int32_t i;
    local_agent_cleanup_dead();
    for (i = 0; i < LOCAL_AGENT_MAX; i++) {
      if (s_local_agents[i].proc != NULL) {
        la = &s_local_agents[i];
        port = la->port;
        break;
      }
    }
  }
  tracked = (la != NULL && la->proc != NULL) ? TRUE : FALSE;
  if (s_disc_lock != NULL) tk_mutex_lock(s_disc_lock);
  if (s_local_probe_valid && s_local_probe_port == port &&
      tk_str_eq(s_local_probe_token, token)) {
    online = s_local_probe_online;
    if (online && s_local_probe_detail[0] != '\0') pinfo = xstrdup(s_local_probe_detail);
  }
  if (s_disc_lock != NULL) tk_mutex_unlock(s_disc_lock);
  if (tracked) {
    tk_snprintf(status, sizeof(status), "%s · %d", TR("Running"), (int)port);
    if (st != NULL) widget_use_style(st, "remote_status_on");
  } else if (online) {
    tk_snprintf(status, sizeof(status), "%s · %d", TR("Running (external)"), (int)port);
    if (st != NULL) widget_use_style(st, "remote_status_warn");
  } else {
    tk_snprintf(status, sizeof(status), "%s", TR("Stopped"));
    if (st != NULL) widget_use_style(st, "remote_status_off");
  }
  if (st != NULL) set_text_safe(st, status);
  if (online && pinfo != NULL) {
    char first[256];
    const char* sep1;
    const char* sep2;
    remote_info_head(pinfo, first, sizeof(first));
    sep1 = strstr(first, " · ");
    sep2 = sep1 == NULL ? NULL : strstr(sep1 + 3, " · ");
    if (sep2 != NULL) {
      tk_snprintf(infobuf, sizeof(infobuf), "%.*s\n%s", (int)(sep2 - first), first, sep2 + 3);
    } else {
      tk_snprintf(infobuf, sizeof(infobuf), "%s", first);
    }
    if (info_w != NULL) set_text_safe(info_w, infobuf);
  } else if (tracked) {
    tk_snprintf(infobuf, sizeof(infobuf), "agent 127.0.0.1:%d", (int)port);
    if (info_w != NULL) set_text_safe(info_w, infobuf);
  } else {
    if (info_w != NULL) set_text_safe(info_w, TR("Local service will be advertised on the LAN via mDNS."));
  }
  if (b_start != NULL) {
    widget_set_sensitive(b_start, (tracked || online) ? FALSE : TRUE);
    widget_set_enable(b_start, (tracked || online) ? FALSE : TRUE);
  }
  if (b_stop != NULL) {
    widget_set_sensitive(b_stop, tracked ? TRUE : FALSE);
    widget_set_enable(b_stop, tracked ? TRUE : FALSE);
  }
  if (b_copy != NULL) {
    widget_set_sensitive(b_copy, token[0] != '\0' ? TRUE : FALSE);
    widget_set_enable(b_copy, token[0] != '\0' ? TRUE : FALSE);
  }
  TKMEM_FREE(pinfo);
  TKMEM_FREE(perr);
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
}

static ret_t on_local_start(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_dlg;
  widget_t* info_w;
  char* port_s;
  char* token;
  int32_t port;
  char* info = NULL;
  char* err = NULL;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  port_s = remote_dlg_field(dlg, "ed_local_port");
  token = remote_dlg_field(dlg, "ed_local_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) {
    port = REMOTE_DEFAULT_PORT;
    TKMEM_FREE(port_s);
    port_s = xstrdupf("%d", (int)port);
    remote_edit_set(dlg, "ed_local_port", port_s);
  }
  if (token[0] == '\0') {
    char gen[32];
    remote_gen_token(gen, sizeof(gen));
    TKMEM_FREE(token);
    token = xstrdup(gen);
    remote_edit_set(dlg, "ed_local_token", token);
  }
  info_w = widget_lookup(dlg, "lb_local_info", TRUE);
  if (!remote_token_safe(token)) {
    if (info_w != NULL) set_text_safe(info_w, TR("Token may contain only letters, digits, . _ -"));
    TKMEM_FREE(port_s);
    TKMEM_FREE(token);
    return RET_OK;
  }
  local_service_save_cfg(port_s, token);
  if (remote_start_agent("127.0.0.1", port, token, &info, &err)) {
    char msg[256];
    tk_snprintf(msg, sizeof(msg), TR("Local service started on port %d"), (int)port);
    add_system_item(msg);
    state_flash(TR("Local service started"));
    remote_disc_rescan_async();
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  } else {
    char msg[512];
    tk_snprintf(msg, sizeof(msg), TR("Failed to start local service: %s"),
                err == NULL ? "?" : err);
    if (info_w != NULL) set_text_safe(info_w, msg);
    state_flash(msg);
  }
  TKMEM_FREE(info);
  TKMEM_FREE(err);
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
  return RET_OK;
}

static ret_t on_local_stop(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_dlg;
  char* port_s;
  int32_t port;
  local_agent_t* la;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  port_s = remote_dlg_field(dlg, "ed_local_port");
  port = atoi(port_s);
  TKMEM_FREE(port_s);
  la = local_agent_find_port(port);
  if (la == NULL) {
    int32_t i;
    local_agent_cleanup_dead();
    for (i = 0; i < LOCAL_AGENT_MAX; i++) {
      if (s_local_agents[i].proc != NULL) {
        la = &s_local_agents[i];
        break;
      }
    }
  }
  if (la != NULL && la->proc != NULL) {
    tk_process_t* proc = la->proc;
    la->proc = NULL;
    tk_process_terminate(proc);
    tk_process_destroy(proc);
    memset(la, 0, sizeof(*la));
    state_flash(TR("Local service stopped"));
  }
  remote_disc_rescan_async();
  if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  return RET_OK;
}

static ret_t on_local_copy(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_dlg;
  char* token;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  token = remote_dlg_field(dlg, "ed_local_token");
  if (token[0] != '\0' && clip_set_text_utf8(token)) {
    state_flash(TR("Copied local token"));
  }
  TKMEM_FREE(token);
  return RET_OK;
}

static ret_t on_quit_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_quit_dlg = NULL;
  return RET_OK;
}

static ret_t on_quit_keep(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  local_agent_detach_all();
  if (s_quit_dlg != NULL) window_close(s_quit_dlg);
  app_logf("步骤：退出时保留通过界面启动的本机服务");
  main_loop_quit(main_loop());
  return RET_OK;
}

static ret_t on_quit_stop(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  local_agent_stop_all();
  if (s_quit_dlg != NULL) window_close(s_quit_dlg);
  app_logf("步骤：退出时停止通过界面启动的本机服务");
  main_loop_quit(main_loop());
  return RET_OK;
}

static ret_t on_quit_cancel(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_quit_dlg != NULL) window_close(s_quit_dlg);
  return RET_OK;
}

static void show_quit_service_dialog(void) {
  widget_t* dlg;
  widget_t* b;
  char msg[512];
  int32_t port = REMOTE_DEFAULT_PORT;
  int32_t i;
  for (i = 0; i < LOCAL_AGENT_MAX; i++) {
    if (s_local_agents[i].proc != NULL) {
      port = s_local_agents[i].port;
      break;
    }
  }
  dlg = open_dialog_no_fit("dlg_quit_service");
  if (dlg == NULL) return;
  s_quit_dlg = dlg;
  widget_on(dlg, EVT_DESTROY, on_quit_dlg_destroy, NULL);
  set_dialog_text(dlg, "lb_title", TR("Local service is running"));
  widget_set_text_utf8(dlg, TR("Local service is running"));
  tk_snprintf(msg, sizeof(msg),
              TR("A local agent service started by piGui is still running (port %d).\n"
                 "Keep it so other devices can still connect, or stop it before quitting."),
              (int)port);
  set_dialog_text(dlg, "lb_msg", msg);
  b = widget_lookup(dlg, "btn_cancel", TRUE);
  if (b != NULL) {
    widget_set_text_utf8(b, TR("Cancel"));
    widget_on(b, EVT_CLICK, on_quit_cancel, NULL);
  }
  b = widget_lookup(dlg, "btn_quit_stop", TRUE);
  if (b != NULL) {
    widget_set_text_utf8(b, TR("Stop service & quit"));
    widget_on(b, EVT_CLICK, on_quit_stop, NULL);
  }
  b = widget_lookup(dlg, "btn_quit_keep", TRUE);
  if (b != NULL) {
    widget_set_text_utf8(b, TR("Keep service & quit"));
    widget_on(b, EVT_CLICK, on_quit_keep, NULL);
  }
}

static ret_t on_request_quit_app(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_quit_dlg != NULL) return RET_STOP;
  if (!local_agent_has_live()) return RET_OK;
  show_quit_service_dialog();
  return RET_STOP;
}

static ret_t on_remote_reply_ok(void* ctx, event_t* e) {
  char* err = NULL;
  (void)ctx;
  if (remote_host_remove(s_remote_del_name, &err)) {
    char msg[256];
    remote_status_invalidate(s_remote_del_name);
    remote_catalog_cache_drop_host(s_remote_del_name);
    tk_snprintf(msg, sizeof(msg), TR("Removed remote host %s"), s_remote_del_name);
    add_system_item(msg);
    state_flash(TR("Remote host removed"));
    remote_catalog_refresh_async();
    catalog_rescan();
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  } else {
    add_system_item(err == NULL ? TR("Failed to remove remote host") : err);
  }
  TKMEM_FREE(err);
  return on_close_dialog(NULL, e);
}

static ret_t on_remote_row_del(void* ctx, event_t* e) {
  const char* name = remote_ev_host(e);
  widget_t* dlg;
  widget_t* ok;
  char msg[300];
  (void)ctx;
  if (name == NULL) return RET_OK;
  tk_strncpy(s_remote_del_name, name, sizeof(s_remote_del_name) - 1);
  dlg = open_dialog("dlg_confirm");
  if (dlg == NULL) return RET_OK;
  set_dialog_text(dlg, "lb_title", TR("Delete remote host"));
  tk_snprintf(msg, sizeof(msg), TR("Remove remote host \"%s\"? This only deletes the local configuration; remote files are untouched."), name);
  set_dialog_text(dlg, "lb_msg", msg);
  widget_set_text_utf8(dlg, TR("Delete remote host"));
  ok = widget_lookup(dlg, "btn_ok", TRUE);
  if (ok != NULL) {
    widget_set_text_utf8(ok, TR("Delete"));
    widget_on(ok, EVT_CLICK, on_remote_reply_ok, NULL);
  }
  {
    widget_t* cancel = widget_lookup(dlg, "btn_cancel", TRUE);
    if (cancel != NULL) widget_on(cancel, EVT_CLICK, on_close_dialog, NULL);
  }
  return RET_STOP;
}

static void* remote_probe_worker(void* args) {
  remote_probe_job_t* job = (remote_probe_job_t*)args;
  char* info = NULL;
  char* err = NULL;
  bool_t ok;
  if (job->is_start) {
    ok = remote_start_agent(job->host.host, job->host.port, job->host.token, &info, &err);
  } else {
    ok = remote_ping_info(&job->host, &info, &err);
  }
  if (job->lock != NULL) tk_mutex_lock(job->lock);
  job->ok = ok;
  job->info = info;
  job->err = err;
  job->done = TRUE;
  if (job->lock != NULL) tk_mutex_unlock(job->lock);
  return NULL;
}

static bool_t remote_probe_start(bool_t for_edit, bool_t is_start, uint64_t gen, const char* name,
                                 const char* host, int32_t port, const char* token) {
  remote_probe_job_t* job;
  if (s_probe_job != NULL) return FALSE;
  job = (remote_probe_job_t*)TKMEM_ZALLOC(remote_probe_job_t);
  if (job == NULL) return FALSE;
  job->for_edit = for_edit;
  job->is_start = is_start;
  job->gen = gen;
  tk_strncpy(job->name, name == NULL ? "" : name, sizeof(job->name) - 1);
  job->host.name = xstrdup(name == NULL ? "" : name);
  job->host.host = xstrdup(host == NULL ? "" : host);
  job->host.port = port;
  job->host.token = xstrdup(token == NULL ? "" : token);
  job->lock = tk_mutex_create();
  s_probe_job = job;
  s_probe_thread = tk_thread_create(remote_probe_worker, job);
  if (s_probe_thread == NULL || tk_thread_start(s_probe_thread) != RET_OK) {
    if (s_probe_thread != NULL) tk_thread_destroy(s_probe_thread);
    s_probe_thread = NULL;
    TKMEM_FREE(job->host.name);
    TKMEM_FREE(job->host.host);
    TKMEM_FREE(job->host.token);
    if (job->lock != NULL) tk_mutex_destroy(job->lock);
    TKMEM_FREE(job);
    s_probe_job = NULL;
    return FALSE;
  }
  return TRUE;
}

static ret_t remote_probe_tick(const timer_info_t* timer) {
  remote_probe_job_t* job;
  bool_t done = FALSE;
  (void)timer;
  job = s_probe_job;
  if (job == NULL) return RET_REPEAT;
  if (job->lock != NULL) tk_mutex_lock(job->lock);
  done = job->done;
  if (job->lock != NULL) tk_mutex_unlock(job->lock);
  if (!done) return RET_REPEAT;
  if (s_probe_thread != NULL) {
    tk_thread_join(s_probe_thread);
    tk_thread_destroy(s_probe_thread);
    s_probe_thread = NULL;
  }
  s_probe_job = NULL;
  if (job->is_start) {
    char head[512];
    remote_info_head(job->info, head, sizeof(head));
    if (job->ok) {
      remote_status_set(job->name, TRUE, head[0] != '\0' ? head : "OK");
      add_system_item(head[0] != '\0' ? head : TR("Remote service started"));
      state_flash(TR("Remote service started"));
      remote_catalog_refresh_async();
      catalog_rescan();
    } else {
      remote_status_set(job->name, FALSE,
                        job->err == NULL ? TR("Failed to start remote service") : job->err);
      state_flash(TR("Failed to start remote service"));
      if (job->err != NULL) add_system_item(job->err);
    }
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  } else if (job->for_edit) {
    if (s_remote_edit_dlg != NULL && job->gen == s_redit_gen) {
      widget_t* out = widget_lookup(s_remote_edit_dlg, "lb_redit_test", TRUE);
      widget_t* btn = widget_lookup(s_remote_edit_dlg, "btn_redit_test", TRUE);
      if (out != NULL) {
        if (job->ok) set_text_safe(out, job->info == NULL ? TR("Connection OK") : job->info);
        else set_text_safe(out, job->err == NULL ? TR("Connection failed") : job->err);
      }
      if (btn != NULL) {
        widget_set_enable(btn, TRUE);
        widget_set_sensitive(btn, TRUE);
      }
    }
  } else {
    if (job->name[0] != '\0') {
      if (job->ok) {
        char head[512];
        char brief[512];
        remote_info_head(job->info, head, sizeof(head));
        remote_info_brief(job->info, brief, sizeof(brief));
        remote_status_set(job->name, TRUE, brief);
        state_flash(head[0] != '\0' ? head : TR("Connection OK"));
      } else {
        remote_status_set(job->name, FALSE,
                          job->err == NULL ? TR("Connection failed") : job->err);
        state_flash(job->err == NULL ? TR("Connection failed") : job->err);
      }
    }
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  }
  TKMEM_FREE(job->host.name);
  TKMEM_FREE(job->host.host);
  TKMEM_FREE(job->host.token);
  TKMEM_FREE(job->info);
  TKMEM_FREE(job->err);
  if (job->lock != NULL) tk_mutex_destroy(job->lock);
  TKMEM_FREE(job);
  return RET_REPEAT;
}

static void remote_probe_shutdown(void) {
  remote_probe_job_t* job = s_probe_job;
  if (s_probe_thread != NULL) {
    tk_thread_join(s_probe_thread);
    tk_thread_destroy(s_probe_thread);
    s_probe_thread = NULL;
  }
  if (job != NULL) {
    TKMEM_FREE(job->host.name);
    TKMEM_FREE(job->host.host);
    TKMEM_FREE(job->host.token);
    TKMEM_FREE(job->info);
    TKMEM_FREE(job->err);
    if (job->lock != NULL) tk_mutex_destroy(job->lock);
    TKMEM_FREE(job);
    s_probe_job = NULL;
  }
}

static ret_t on_remote_row_test(void* ctx, event_t* e) {
  const char* name = remote_ev_host(e);
  const remote_host_t* h;
  (void)ctx;
  if (name == NULL) return RET_OK;
  h = remote_host_find(name);
  if (h != NULL) {
    state_flash(TR("Testing connection…"));
    remote_probe_start(FALSE, FALSE, 0, h->name, h->host, h->port, h->token);
  }
  return RET_STOP;
}

static ret_t on_remote_row_edit(void* ctx, event_t* e) {
  const char* name = remote_ev_host(e);
  (void)ctx;
  if (name != NULL) remote_edit_open(remote_host_find(name));
  return RET_STOP;
}

static ret_t on_remote_row_start(void* ctx, event_t* e) {
  const char* name = remote_ev_host(e);
  const remote_host_t* h;
  remote_status_t* rstat;
  bool_t local;
  char* info = NULL;
  char* err = NULL;
  (void)ctx;
  if (name == NULL) return RET_OK;
  h = remote_host_find(name);
  if (h == NULL) return RET_STOP;
  rstat = remote_status_find(h->name, FALSE);
  if (rstat != NULL && rstat->valid && rstat->online) {
    state_flash(TR("Service is already online"));
    return RET_STOP;
  }
  if (h->token == NULL || h->token[0] == '\0') {
    state_flash(TR("Token is required"));
    return RET_STOP;
  }
  if (!remote_token_safe(h->token)) {
    state_flash(TR("Token may contain only letters, digits, . _ -"));
    return RET_STOP;
  }
  local = remote_is_local_host(h->host);
  if (!local && strchr(h->host, '@') == NULL) {
    state_flash(TR("To start a service on a remote machine, use SSH format user@host, or run pigui-agent on that machine."));
    return RET_STOP;
  }
  if (!local) {
    state_flash(TR("Starting service…"));
    remote_probe_start(FALSE, TRUE, 0, h->name, h->host, h->port, h->token);
    return RET_STOP;
  }
  if (remote_start_agent(h->host, h->port, h->token, &info, &err)) {
    char msg[512];
    char first[256];
    remote_info_head(info, first, sizeof(first));
    remote_status_set(h->name, TRUE, first);
    tk_snprintf(msg, sizeof(msg), TR("Service started. Token: %s\n%s"), h->token, first);
    add_system_item(msg);
    state_flash(TR("Remote service started"));
    {
      char portbuf[24];
      tk_snprintf(portbuf, sizeof(portbuf), "%d", (int)h->port);
      local_service_save_cfg(portbuf, h->token);
      if (s_remote_dlg != NULL) {
        remote_edit_set(s_remote_dlg, "ed_local_port", portbuf);
        remote_edit_set(s_remote_dlg, "ed_local_token", h->token);
      }
      remote_disc_rescan_async();
    }
    remote_catalog_refresh_async();
    catalog_rescan();
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  } else {
    remote_status_set(h->name, FALSE, err == NULL ? TR("Failed to start remote service") : err);
    state_flash(TR("Failed to start remote service"));
    if (err != NULL) add_system_item(err);
  }
  TKMEM_FREE(info);
  TKMEM_FREE(err);
  return RET_STOP;
}

static ret_t on_disc_add(void* ctx, event_t* e) {
  widget_t* btn = e == NULL ? NULL : WIDGET(e->target);
  int32_t idx = btn == NULL ? -1 : widget_get_prop_int(btn, "didx", -1);
  (void)ctx;
  if (idx < 0 || idx >= s_disc_n) return RET_STOP;
  {
    const remote_disc_t* d = &s_disc_list[idx];
    remote_edit_open_ex(NULL, d->name, d->host, d->port,
                        TR("Enter the token shown on the remote machine, then click Test connection."));
  }
  return RET_STOP;
}

static void remote_dlg_empty_state(widget_t* sv, const char* title, const char* sub) {
  widget_t* lb;
  int32_t cy = sv->h / 2;
  lb = label_create(sv, SC(12), cy - SC(24), sv->w - SC(24), SC(22));
  if (lb != NULL) {
    widget_use_style(lb, "remote_empty_title");
    set_text_safe(lb, title);
  }
  lb = label_create(sv, SC(12), cy + SC(2), sv->w - SC(24), SC(20));
  if (lb != NULL) {
    widget_use_style(lb, "remote_empty_sub");
    set_text_safe(lb, sub);
  }
}

static void remote_dlg_populate_disc(widget_t* dlg) {
  widget_t* sv = widget_lookup(dlg, "disc", TRUE);
  int32_t i, y = 0;
  int32_t row_h = SC(58);
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  scroll_view_set_offset(sv, 0, 0);
  for (i = 0; i < s_disc_n; i++) {
    const remote_disc_t* d = &s_disc_list[i];
    widget_t* row;
    widget_t* lb_name;
    widget_t* lb_addr;
    widget_t* btn;
    bool_t exists = FALSE;
    int32_t j;
    char namebuf[160];
    char addr[128];
    if (d == NULL) continue;
    for (j = 0; j < remote_hosts_count(); j++) {
      const remote_host_t* h = remote_host_at(j);
      if (h != NULL && remote_host_matches_disc(h, d)) {
        exists = TRUE;
        break;
      }
    }
    row = view_create(sv, 0, y, sv->w, row_h);
    if (row == NULL) continue;
    widget_set_name(row, "disc_row");
    widget_use_style(row, "remote_row");
    tk_snprintf(namebuf, sizeof(namebuf), "%s", d->name == NULL ? "?" : d->name);
    tk_snprintf(addr, sizeof(addr), "%s:%d", d->host == NULL ? "?" : d->host, (int)d->port);
    lb_name = label_create(row, SC(12), SC(7), sv->w - SC(96), SC(22));
    widget_set_name(lb_name, "dname");
    widget_use_style(lb_name, "remote_row_name");
    set_text_safe(lb_name, namebuf);
    lb_addr = label_create(row, SC(12), SC(29), sv->w - SC(96), SC(18));
    widget_set_name(lb_addr, "daddr");
    widget_use_style(lb_addr, "remote_row_addr");
    set_text_safe(lb_addr, addr);
    btn = button_create(row, sv->w - SC(74), SC(14), SC(64), SC(30));
    if (btn != NULL) {
      widget_set_name(btn, "btn_disc_add");
      widget_use_style(btn, "remote_btn");
      widget_set_text_utf8(btn, TR(exists ? "Added" : "Add"));
      widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
      widget_set_sensitive(btn, exists ? FALSE : TRUE);
      widget_set_enable(btn, exists ? FALSE : TRUE);
      if (!exists) {
        widget_set_prop_int(btn, "didx", i);
        widget_on(btn, EVT_CLICK, on_disc_add, NULL);
      }
    }
    y += row_h + SC(6);
  }
  if (s_disc_n == 0) {
    remote_dlg_empty_state(sv, s_disc_scanning ? TR("Scanning LAN…") : TR("No services discovered"),
                           s_disc_scanning ? "" : TR("Click Scan LAN to refresh"));
    scroll_view_set_virtual_h(sv, sv->h);
  } else {
    scroll_view_set_virtual_h(sv, y + SC(2));
  }
  {
    widget_t* sb = widget_lookup(sv, "scroll_bar", FALSE);
    if (sb != NULL) widget_set_visible(sb, s_disc_n > 0 && y > sv->h);
  }
  style_scale_apply_tree(sv);
  widget_invalidate_force(sv, NULL);
}

static int32_t s_remote_row_bw = 0;
static int32_t s_remote_row_bws = 0;

/* 按实际文案宽度算按钮宽（CJK/拉丁/西里尔都按字体现测），避免长翻译把文字挤出按钮边界。 */
static int32_t remote_btn_pref_w(widget_t* parent, const char* style, const char* text,
                                 int32_t min_w, int32_t hpad) {
  widget_t* tmp = parent == NULL ? NULL : button_create(parent, 0, 0, SC(10), SC(10));
  int32_t w = min_w;
  if (tmp != NULL) {
    float_t tw;
    widget_set_visible(tmp, FALSE);
    widget_use_style(tmp, style);
    if (tmp->need_update_style) widget_update_style(tmp);
    widget_set_text_utf8(tmp, text == NULL ? "" : text);
    tw = widget_measure_text(tmp, tmp->text.str);
    widget_destroy(tmp);
    if (tw > 0.5f) {
      int32_t need = (int32_t)(tw + 0.5f) + SC(hpad);
      if (need > w) w = need;
    }
  }
  return w;
}

/* 底栏一排按钮：从左边开始流式排，Close 固定在右下；文案太长时先减内边距/间距，再不够才截断。 */
static void remote_dlg_layout_bottom(widget_t* dlg) {
  static const char* names[4] = {"btn_remote_scan", "btn_remote_refresh", "btn_remote_add",
                                 "btn_remote_copy"};
  widget_t* btns[4] = {NULL, NULL, NULL, NULL};
  widget_t* close_btn;
  int32_t i;
  int32_t x = SC(28);
  int32_t end;
  int32_t avail;
  int32_t widths[4];
  int32_t tw[4];
  int32_t gap, pad;
  int32_t total = 0;
  if (dlg == NULL) return;
  close_btn = widget_lookup(dlg, "btn_remote_close", TRUE);
  end = close_btn != NULL ? close_btn->x - SC(12) : dlg->w - SC(28);
  avail = end - x;
  for (i = 0; i < 4; i++) {
    btns[i] = widget_lookup(dlg, names[i], TRUE);
    widths[i] = btns[i] == NULL ? 0 : btns[i]->w;
    tw[i] = 0;
    if (btns[i] != NULL) {
      float_t mw = widget_measure_text(btns[i], btns[i]->text.str);
      if (mw > 0.5f) tw[i] = (int32_t)(mw + 0.5f);
    }
  }
  /* 先试宽松内边距（左右各 12）+ 间距 12；放不下再收紧 */
  for (int pass = 0; pass < 2; pass++) {
    gap = (pass == 0) ? SC(12) : SC(8);
    pad = (pass == 0) ? SC(24) : SC(16);
    total = gap * 3;
    for (i = 0; i < 4; i++) {
      int32_t minw = btns[i] == NULL ? 0 : (pass == 0 ? btns[i]->w : widths[i]);
      widths[i] = minw;
      if (tw[i] > 0) {
        int32_t need = tw[i] + pad;
        if (need > widths[i]) widths[i] = need;
      }
      total += widths[i];
    }
    if (total <= avail) break;
  }
  if (total > avail) {
    /* 极端长翻译：按比例压到可用宽度内（文字会由按钮自身椭圆裁切，但不会压到 Close）。 */
    int32_t over = total - avail;
    for (i = 3; i >= 0 && over > 0; i--) {
      int32_t minw = SC(56);
      int32_t cut = tk_min(over, tk_max(0, widths[i] - minw));
      widths[i] -= cut;
      over -= cut;
    }
  }
  for (i = 0; i < 4; i++) {
    if (btns[i] == NULL) continue;
    dlg_pin(btns[i], x, btns[i]->y, widths[i], btns[i]->h);
    x += widths[i] + gap;
  }
}

static void remote_dlg_populate(widget_t* dlg) {
  widget_t* sv = widget_lookup(dlg, "hosts", TRUE);
  int32_t n = remote_hosts_count();
  int32_t i, y = 0;
  int32_t row_h = SC(76);
  if (sv == NULL) return;
  chat_destroy_rows(sv);
  scroll_view_set_offset(sv, 0, 0);
  {
    int32_t bw0 = SC(48), bw1, bw2, bw3, bws0;
    bw1 = remote_btn_pref_w(sv, "remote_btn", TR("Edit"), SC(48), 18);
    bw2 = remote_btn_pref_w(sv, "remote_btn", TR("Test"), SC(48), 18);
    bw3 = remote_btn_pref_w(sv, "remote_btn", TR("Delete"), SC(48), 18);
    bws0 = remote_btn_pref_w(sv, "remote_btn", TR("Start service"), SC(84), 18);
    if (bw1 > bw0) bw0 = bw1;
    if (bw2 > bw0) bw0 = bw2;
    if (bw3 > bw0) bw0 = bw3;
    s_remote_row_bw = bw0;
    s_remote_row_bws = bws0;
  }
  for (i = 0; i < n; i++) {
    const remote_host_t* h = remote_host_at(i);
    widget_t* row;
    widget_t* lb_name;
    widget_t* lb_addr;
    widget_t* lb_status;
    widget_t* btn;
    char addr[256];
    char namebuf[160];
    remote_status_t* rstat;
    int32_t bw = s_remote_row_bw, bws = s_remote_row_bws, gap = SC(6);
    int32_t total = bw * 3 + bws + gap * 3;
    int32_t bx = sv->w - total - SC(8);
    int32_t text_w = bx - SC(22);
    if (h == NULL) continue;
    if (text_w < SC(80)) text_w = SC(80);
    row = view_create(sv, 0, y, sv->w, row_h);
    if (row == NULL) continue;
    widget_set_name(row, "rhost_row");
    widget_use_style(row, "remote_row");
    tk_snprintf(namebuf, sizeof(namebuf), "%s", h->name == NULL ? "?" : h->name);
    tk_snprintf(addr, sizeof(addr), "%s:%d", h->host == NULL ? "?" : h->host, (int)h->port);
    lb_name = label_create(row, SC(12), SC(7), text_w, SC(22));
    widget_set_name(lb_name, "rname");
    widget_use_style(lb_name, "remote_row_name");
    widget_set_prop_bool(lb_name, WIDGET_PROP_ELLIPSES, TRUE);
    set_text_safe(lb_name, namebuf);
    lb_addr = label_create(row, SC(12), SC(29), text_w, SC(18));
    widget_set_name(lb_addr, "raddr");
    widget_use_style(lb_addr, "remote_row_addr");
    widget_set_prop_bool(lb_addr, WIDGET_PROP_ELLIPSES, TRUE);
    set_text_safe(lb_addr, addr);
    lb_status = label_create(row, SC(12), SC(50), text_w, SC(18));
    widget_set_name(lb_status, "rstatus");
    widget_use_style(lb_status, "remote_row_status");
    widget_set_prop_bool(lb_status, WIDGET_PROP_ELLIPSES, TRUE);

    rstat = remote_status_find(h->name, FALSE);
    if (rstat != NULL && rstat->valid) {
      char line[600];
      tk_snprintf(line, sizeof(line), "%s · %s",
                  rstat->online ? TR("Online") : TR("Offline"),
                  rstat->detail[0] != '\0' ? rstat->detail : "?");
      set_text_safe(lb_status, line);
    } else {
      set_text_safe(lb_status, TR("Not checked yet"));
    }

    {
      int32_t by = (row_h - SC(30)) / 2;
      btn = button_create(row, bx, by, bw, SC(30));
      if (btn != NULL) {
        widget_set_name(btn, "redit");
        widget_use_style(btn, "remote_btn");
        widget_set_text_utf8(btn, TR("Edit"));
        widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
        widget_set_prop_str(btn, "rhost", h->name);
        widget_on(btn, EVT_CLICK, on_remote_row_edit, NULL);
      }
      btn = button_create(row, bx + bw + gap, by, bw, SC(30));
      if (btn != NULL) {
        widget_set_name(btn, "rtest");
        widget_use_style(btn, "remote_btn");
        widget_set_text_utf8(btn, TR("Test"));
        widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
        widget_set_prop_str(btn, "rhost", h->name);
        widget_on(btn, EVT_CLICK, on_remote_row_test, NULL);
      }
      btn = button_create(row, bx + (bw + gap) * 2, by, bws, SC(30));
      if (btn != NULL) {
        bool_t online_now = (rstat != NULL && rstat->valid && rstat->online) ? TRUE : FALSE;
        widget_set_name(btn, "rstart");
        widget_use_style(btn, "remote_btn");
        widget_set_text_utf8(btn, TR("Start service"));
        widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
        widget_set_prop_str(btn, "rhost", h->name);
        widget_set_enable(btn, online_now ? FALSE : TRUE);
        widget_set_sensitive(btn, online_now ? FALSE : TRUE);
        widget_on(btn, EVT_CLICK, on_remote_row_start, NULL);
      }
      btn = button_create(row, bx + (bw + gap) * 2 + bws + gap, by, bw, SC(30));
      if (btn != NULL) {
        widget_set_name(btn, "rdel");
        widget_use_style(btn, "remote_btn_danger");
        widget_set_text_utf8(btn, TR("Delete"));
        widget_set_prop_bool(btn, WIDGET_PROP_FOCUSABLE, FALSE);
        widget_set_prop_str(btn, "rhost", h->name);
        widget_on(btn, EVT_CLICK, on_remote_row_del, NULL);
      }
    }
    y += row_h + SC(6);
  }
  if (n == 0) {
    remote_dlg_empty_state(sv, TR("No saved hosts yet"),
                           TR("Click Add host, or pick a discovered service"));
    scroll_view_set_virtual_h(sv, sv->h);
  } else {
    scroll_view_set_virtual_h(sv, y + SC(2));
  }
  {
    widget_t* sb = widget_lookup(sv, "scroll_bar", FALSE);
    if (sb != NULL) widget_set_visible(sb, n > 0 && y > sv->h);
  }
  style_scale_apply_tree(sv);
  widget_invalidate_force(sv, NULL);
  remote_dlg_populate_disc(dlg);
  local_service_refresh_ui(dlg);
  {
    widget_t* hint = widget_lookup(dlg, "lb_remote_hint", TRUE);
    if (hint != NULL) {
      if (s_disc_scanning) {
        set_text_safe(hint, TR("Scanning LAN…"));
      } else if (s_disc_n > 0) {
        char hb[160];
        tk_snprintf(hb, sizeof(hb), "mDNS · %d", (int)s_disc_n);
        set_text_safe(hint, hb);
      } else {
        set_text_safe(hint, "mDNS · _pigui-agent._tcp.local");
      }
    }
  }
}

static ret_t on_remote_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_remote_dlg = NULL;
  return RET_OK;
}

static ret_t on_remote_edit_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_remote_edit_dlg = NULL;
  return RET_OK;
}

static ret_t on_btn_remote_close(void* ctx, event_t* e) {
  (void)ctx;
  return on_close_dialog(NULL, e);
}

static ret_t on_remote_reply_refresh(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  remote_disc_rescan_async();
  remote_catalog_refresh_async();
  catalog_rescan();
  if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  state_flash(TR("Refreshing remote sessions…"));
  return RET_OK;
}

static ret_t on_remote_reply_scan(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  remote_disc_rescan_async();
  if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  state_flash(TR("Scanning LAN…"));
  return RET_OK;
}

static ret_t on_remote_reply_add(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  remote_edit_open(NULL);
  return RET_OK;
}

static ret_t on_remote_reply_copy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (clip_set_text_utf8("node pigui-agent.js --port 8765 --token <your-token>")) {
    state_flash(TR("Copied agent command"));
  }
  return RET_OK;
}

static ret_t on_btn_remote(void* ctx, event_t* e) {
  widget_t* dlg;
  widget_t* ed;
  (void)ctx;
  (void)e;
  if (s_remote_dlg != NULL) return RET_OK;
  local_service_load();
  if (s_local_token[0] == '\0') {
    remote_gen_token(s_local_token, sizeof(s_local_token));
    local_service_save_cfg(s_local_port, s_local_token);
  }
  dlg = open_dialog_no_fit("dlg_remote");
  if (dlg == NULL) return RET_OK;
  s_remote_dlg = dlg;
  remote_dlg_layout_bottom(dlg);
  widget_on(dlg, EVT_DESTROY, on_remote_dlg_destroy, NULL);
  remote_edit_set(dlg, "ed_local_port", s_local_port);
  remote_edit_set(dlg, "ed_local_token", s_local_token);
  ed = widget_lookup(dlg, "ed_local_port", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  ed = widget_lookup(dlg, "ed_local_token", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  {
    widget_t* b = widget_lookup(dlg, "btn_local_start", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_local_start, NULL);
    b = widget_lookup(dlg, "btn_local_stop", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_local_stop, NULL);
    b = widget_lookup(dlg, "btn_local_copy", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_local_copy, NULL);
    b = widget_lookup(dlg, "btn_remote_close", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_btn_remote_close, NULL);
    b = widget_lookup(dlg, "btn_remote_refresh", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_refresh, NULL);
    b = widget_lookup(dlg, "btn_remote_add", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_add, NULL);
    b = widget_lookup(dlg, "btn_remote_copy", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_copy, NULL);
    b = widget_lookup(dlg, "btn_remote_scan", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_remote_reply_scan, NULL);
  }
  {
    widget_t* sv = widget_lookup(dlg, "hosts", TRUE);
    if (sv != NULL) widget_on(sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, sv);
    sv = widget_lookup(dlg, "disc", TRUE);
    if (sv != NULL) widget_on(sv, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, sv);
  }
  remote_dlg_populate(dlg);
  widget_add_timer(dlg, remote_scan_tick, 120);
  remote_disc_rescan_async();
  remote_catalog_refresh_async();
  return RET_OK;
}

static ret_t on_redit_cancel(void* ctx, event_t* e) {
  (void)ctx;
  return on_close_dialog(NULL, e);
}

static ret_t on_redit_test(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_edit_dlg;
  widget_t* out;
  widget_t* btn;
  char* host = NULL;
  char* port_s = NULL;
  char* token = NULL;
  char* name = NULL;
  int32_t port;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  name = remote_dlg_field(dlg, "ed_remote_name");
  host = remote_dlg_field(dlg, "ed_remote_host");
  port_s = remote_dlg_field(dlg, "ed_remote_port");
  token = remote_dlg_field(dlg, "ed_remote_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) port = REMOTE_DEFAULT_PORT;
  out = widget_lookup(dlg, "lb_redit_test", TRUE);
  btn = widget_lookup(dlg, "btn_redit_test", TRUE);
  if (host[0] == '\0') {
    if (out != NULL) set_text_safe(out, TR("Host is required"));
  } else if (s_probe_job == NULL) {
    if (remote_probe_start(TRUE, FALSE, s_redit_gen, name[0] != '\0' ? name : host, host, port,
                           token)) {
      if (out != NULL) set_text_safe(out, TR("Testing connection…"));
      if (btn != NULL) {
        widget_set_enable(btn, FALSE);
        widget_set_sensitive(btn, FALSE);
      }
    } else if (out != NULL) {
      set_text_safe(out, TR("Testing connection…"));
    }
  } else if (out != NULL) {
    set_text_safe(out, TR("Testing connection…"));
  }
  TKMEM_FREE(name);
  TKMEM_FREE(host);
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
  return RET_OK;
}

static ret_t on_redit_ok(void* ctx, event_t* e) {
  widget_t* dlg = s_remote_edit_dlg;
  widget_t* out;
  char* name;
  char* host;
  char* port_s;
  char* token;
  char* err = NULL;
  int32_t port;
  (void)ctx;
  (void)e;
  if (dlg == NULL) return RET_OK;
  name = remote_dlg_field(dlg, "ed_remote_name");
  host = remote_dlg_field(dlg, "ed_remote_host");
  port_s = remote_dlg_field(dlg, "ed_remote_port");
  token = remote_dlg_field(dlg, "ed_remote_token");
  port = atoi(port_s);
  if (port <= 0 || port > 65535) port = REMOTE_DEFAULT_PORT;
  if (name[0] == '\0') {
    TKMEM_FREE(name);
    name = xstrdup(host);
  }
  out = widget_lookup(dlg, "lb_redit_test", TRUE);
  if (host[0] == '\0') {
    if (out != NULL) set_text_safe(out, TR("Host is required"));
  } else if (token[0] != '\0' && !remote_token_safe(token)) {
    if (out != NULL) set_text_safe(out, TR("Token may contain only letters, digits, . _ -"));
  } else if (remote_host_upsert(s_remote_edit_old, name, host, port, token, &err)) {
    char msg[256];
    remote_status_invalidate(s_remote_edit_old);
    remote_status_invalidate(name);
    if (s_remote_edit_old[0] != '\0' && !tk_str_eq(s_remote_edit_old, name)) {
      remote_catalog_cache_drop_host(s_remote_edit_old);
    }
    tk_snprintf(msg, sizeof(msg), TR("Saved remote host %s"), name);
    add_system_item(msg);
    state_flash(TR("Remote host saved"));
    window_close(dlg);
    remote_catalog_refresh_async();
    catalog_rescan();
    if (s_remote_dlg != NULL) remote_dlg_populate(s_remote_dlg);
  } else if (out != NULL) {
    set_text_safe(out, err == NULL ? TR("Failed to save remote host") : err);
  }
  TKMEM_FREE(err);
  TKMEM_FREE(name);
  TKMEM_FREE(host);
  TKMEM_FREE(port_s);
  TKMEM_FREE(token);
  return RET_OK;
}

static void remote_edit_open_ex(const remote_host_t* h, const char* pf_name, const char* pf_host,
                                int32_t pf_port, const char* hint) {
  widget_t* dlg;
  widget_t* ed;
  if (s_remote_edit_dlg != NULL) return;
  dlg = open_dialog_no_fit("dlg_remote_edit");
  if (dlg == NULL) return;
  s_remote_edit_dlg = dlg;
  s_redit_gen++;
  widget_on(dlg, EVT_DESTROY, on_remote_edit_destroy, NULL);
  {
    widget_t* b = widget_lookup(dlg, "btn_redit_cancel", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_redit_cancel, NULL);
    b = widget_lookup(dlg, "btn_redit_test", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_redit_test, NULL);
    b = widget_lookup(dlg, "btn_redit_ok", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_redit_ok, NULL);
  }
  ed = widget_lookup(dlg, "ed_remote_name", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  ed = widget_lookup(dlg, "ed_remote_host", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  ed = widget_lookup(dlg, "ed_remote_port", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);
  ed = widget_lookup(dlg, "ed_remote_token", TRUE);
  if (ed != NULL) edit_set_password_visible(ed, TRUE);

  if (h != NULL) {
    char portbuf[24];
    tk_strncpy(s_remote_edit_old, h->name == NULL ? "" : h->name, sizeof(s_remote_edit_old) - 1);
    set_dialog_text(dlg, "lb_redit_title", TR("Edit remote host"));
    widget_set_text_utf8(dlg, TR("Edit remote host"));
    remote_edit_set(dlg, "ed_remote_name", h->name);
    remote_edit_set(dlg, "ed_remote_host", h->host);
    tk_snprintf(portbuf, sizeof(portbuf), "%d", (int)h->port);
    remote_edit_set(dlg, "ed_remote_port", portbuf);
    remote_edit_set(dlg, "ed_remote_token", h->token == NULL ? "" : h->token);
  } else {
    s_remote_edit_old[0] = '\0';
    set_dialog_text(dlg, "lb_redit_title", TR("Add remote host"));
    widget_set_text_utf8(dlg, TR("Add remote host"));
    remote_edit_set(dlg, "ed_remote_name", pf_name == NULL ? "" : pf_name);
    remote_edit_set(dlg, "ed_remote_host", pf_host == NULL ? "" : pf_host);
    if (pf_port > 0 && pf_port <= 65535) {
      char portbuf[24];
      tk_snprintf(portbuf, sizeof(portbuf), "%d", (int)pf_port);
      remote_edit_set(dlg, "ed_remote_port", portbuf);
    } else {
      remote_edit_set(dlg, "ed_remote_port", "8765");
    }
    remote_edit_set(dlg, "ed_remote_token", "");
  }
  set_dialog_text(dlg, "lb_redit_test", hint == NULL ? "" : hint);
}

static void remote_edit_open(const remote_host_t* h) {
  remote_edit_open_ex(h, NULL, NULL, 0, NULL);
}

static widget_t* s_about_dlg = NULL;

static void about_update_refresh(widget_t* dlg) {
  updater_status_t st;
  widget_t* w;
  widget_t* btn;
  widget_t* pb;
  char buf[512];
  if (dlg == NULL) return;
  updater_get_status(&st);
  w = widget_lookup(dlg, "lb_update_current", TRUE);
  if (w != NULL) {
    tk_snprintf(buf, sizeof(buf), TR("Current version v%s"),
                st.current_version[0] != '\0' ? st.current_version : PIGUI_VERSION);
    widget_set_text_utf8(w, buf);
  }
  w = widget_lookup(dlg, "lb_update_status", TRUE);
  btn = widget_lookup(dlg, "btn_upgrade", TRUE);
  pb = widget_lookup(dlg, "pb_update", TRUE);
  {
    const char* btn_text = TR("Upgrade");
    bool_t enabled = TRUE;
    switch (st.state) {
      case UPDATER_IDLE:
        set_text_safe(w, TR("Check GitHub Releases and download the latest version."));
        btn_text = TR("Upgrade");
        break;
      case UPDATER_CHECKING:
        set_text_safe(w, TR("Checking GitHub for the latest version…"));
        btn_text = TR("Checking…");
        enabled = FALSE;
        break;
      case UPDATER_UP_TO_DATE:
        tk_snprintf(buf, sizeof(buf), TR("You're up to date (v%s)."),
                    st.latest_version[0] != '\0' ? st.latest_version : st.current_version);
        set_text_safe(w, buf);
        btn_text = TR("Check again");
        break;
      case UPDATER_DOWNLOADING:
        if (st.progress >= 0) {
          tk_snprintf(buf, sizeof(buf), TR("New version v%s found. Downloading… %d%%"),
                      st.latest_version, (int)st.progress);
        } else {
          tk_snprintf(buf, sizeof(buf), TR("New version v%s found. Downloading…"),
                      st.latest_version);
        }
        set_text_safe(w, buf);
        btn_text = TR("Downloading…");
        enabled = FALSE;
        break;
      case UPDATER_PREPARING:
        set_text_safe(w, TR("Preparing update package…"));
        btn_text = TR("Preparing…");
        enabled = FALSE;
        break;
      case UPDATER_READY:
        tk_snprintf(buf, sizeof(buf), TR("New version v%s is ready. Restart to finish upgrading."),
                    st.latest_version);
        set_text_safe(w, buf);
        btn_text = TR("Restart & upgrade");
        break;
      case UPDATER_APPLYING:
        set_text_safe(w, TR("Restarting and applying update…"));
        btn_text = TR("Applying…");
        enabled = FALSE;
        break;
      case UPDATER_ERROR:
      default:
        tk_snprintf(buf, sizeof(buf), TR("Upgrade failed: %s"),
                    st.message[0] != '\0' ? st.message : TR("Unknown error."));
        set_text_safe(w, buf);
        btn_text = TR("Retry");
        break;
    }
    if (btn != NULL) {
      widget_set_text_utf8(btn, btn_text);
      widget_set_enable(btn, enabled);
      widget_set_sensitive(btn, enabled);
    }
  }
  if (pb != NULL) {
    bool_t show = (st.state == UPDATER_DOWNLOADING) ? TRUE : FALSE;
    widget_set_visible(pb, show);
    if (show) {
      progress_bar_set_value(pb, st.progress >= 0 ? (double)st.progress : 0);
      progress_bar_set_show_text(pb, FALSE);
    }
  }
}

static ret_t about_update_tick(const timer_info_t* timer) {
  (void)timer;
  if (s_about_dlg == NULL) return RET_REMOVE;
  about_update_refresh(s_about_dlg);
  return RET_REPEAT;
}

static ret_t on_about_dlg_destroy(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_about_dlg = NULL;
  return RET_OK;
}

static ret_t on_update_anyway_ok(void* ctx, event_t* e) {
  widget_t* btn = e == NULL ? NULL : WIDGET(e->target);
  widget_t* dlg = btn == NULL ? NULL : widget_get_window(btn);
  (void)ctx;
  if (dlg != NULL) window_close(dlg);
  if (updater_start_apply()) {
    app_logf("步骤：升级包已就绪，启动升级助手并退出");
    main_loop_quit(main_loop());
  } else if (s_about_dlg != NULL) {
    about_update_refresh(s_about_dlg);
  }
  return RET_OK;
}

static void ask_upgrade_with_others(int32_t others) {
  widget_t* dlg = open_dialog("dlg_confirm");
  widget_t* ok;
  char msg[512];
  if (dlg == NULL) return;
  set_dialog_text(dlg, "lb_title", TR("Other piGui instances are running"));
  tk_snprintf(msg, sizeof(msg),
              TR("%d other piGui instance(s) are using the same install folder. Close them first; "
                 "if you choose Upgrade anyway and they stay open, the upgrade will fail and restart "
                 "the old version."),
              (int)others);
  set_dialog_text(dlg, "lb_msg", msg);
  widget_set_text_utf8(dlg, TR("Other piGui instances are running"));
  ok = widget_lookup(dlg, "btn_ok", TRUE);
  if (ok != NULL) {
    widget_set_text_utf8(ok, TR("Upgrade anyway"));
    widget_on(ok, EVT_CLICK, on_update_anyway_ok, NULL);
  }
  {
    widget_t* cancel = widget_lookup(dlg, "btn_cancel", TRUE);
    if (cancel != NULL) widget_on(cancel, EVT_CLICK, on_close_dialog, NULL);
  }
}

static ret_t on_btn_upgrade(void* ctx, event_t* e) {
  updater_status_t st;
  (void)ctx;
  (void)e;
  updater_get_status(&st);
  if (st.state == UPDATER_READY) {
    int32_t others = updater_count_other_instances();
    if (others > 0) {
      ask_upgrade_with_others(others);
      return RET_STOP;
    }
    if (updater_start_apply()) {
      app_logf("步骤：升级包已就绪，启动升级助手并退出");
      main_loop_quit(main_loop());
      return RET_OK;
    }
  } else {
    updater_start_check();
  }
  about_update_refresh(s_about_dlg);
  return RET_OK;
}

static ret_t on_btn_about(void* ctx, event_t* e) {
  widget_t* dlg = open_dialog_no_fit("dlg_about");
  (void)ctx;
  (void)e;
  if (dlg != NULL) {
    widget_t* w = widget_lookup(dlg, "lb_info", TRUE);
    sb_t s;
    s_about_dlg = dlg;
    widget_on(dlg, EVT_DESTROY, on_about_dlg_destroy, NULL);
    sb_init(&s);
    sb_appendf(&s, "%s", TR("Contact: WeChat masterlivens  ·  Email masterlivens@gmail.com"));
    sb_appendf(&s, "\n\n%s: %s\n", TR("Sessions folder"), sessions_root_dir());
    sb_appendf(&s, "%s: %s\n", TR("Current project"), a.cwd == NULL ? TR("(none)") : a.cwd);
    sb_appendf(&s, "%s: %s\n", TR("How pi starts"),
               pi_last_error(a.pi) == NULL ? TR("(none)") : pi_last_error(a.pi));
    sb_appendf(&s, "%s: %s\n\n", TR("Log file (send this if it will not open)"), app_log_path());
    sb_appendf(&s, "%s\n%s\n%s\n%s\n%s\n%s\n%s\n%s\n\n", TR("Shortcuts:"),
               TR("  Enter sends (queued while a turn is running)"),
               TR("  Shift+Enter newline  ·  Esc stops"),
               TR("  Ctrl+V pastes attachments (files / screenshots)"),
               TR("  Ctrl+= / Ctrl+- / Ctrl+0 zoom the text"),
               TR("  The folder button (top of the left column) or Ctrl+O picks a project folder"),
               TR("  Left column, top to bottom: folder, rescan sessions, language, about"),
               TR("  Ctrl+N starts a new chat in the current project"),
               TR("  Sidebar: + on a project row = new chat in that folder; click a project name to collapse"));
#ifdef AWTK_WITH_BACKEND_PLUGINS
    {
      /* 渲染后端是运行时挑的，这里读已经加载的那一个（启动日志里同一行） */
      const awtk_backend_t* be = awtk_backend_current();
      if (be != NULL && be->name != NULL && strcmp(be->name, "soft") == 0) {
        sb_appendf(&s, "%s\n\n", TR("Rendering: software backend (awtk_be_soft.dll, CPU raster). Used when there is no GPU driver, on remote desktop or in a VM; the UI is the same (color emoji included). To force GPU: set AWTK_BACKEND=gl3."));
      } else {
        sb_appendf(&s, "%s\n\n", TR("Rendering: GPU backend (awtk_be_gl3.dll, OpenGL). Falls back to awtk_be_soft.dll (CPU) when OpenGL is not good enough. To force software: set PIGUI_SOFT=1."));
      }
    }
#else
    {
      /* 这份 AWTK 把渲染器编在 libawtk 里（只有 GPU 这一条），所以这里报本机探到的 OpenGL。
         能看到界面就说明启动时已经探过一次了，这里再探一次只为拿版本号写进这张表。 */
      int32_t gmaj = 0;
      int32_t gmin = 0;
      char rend[256];
      rend[0] = '\0';
      if (platform_get_gl_info(&gmaj, &gmin, rend, sizeof(rend))) {
        sb_appendf(&s, "%s OpenGL %d.%d (%s)\n\n",
                   TR("Rendering: GPU (compiled into libawtk; this build has no software fallback)."),
                   gmaj, gmin, rend);
      } else {
        sb_appendf(&s, "%s\n\n", TR("Rendering: GPU (compiled into libawtk), but this machine cannot create an OpenGL context."));
      }
    }
#endif
    {
      const fonts_info_t* fi = fonts_info();
      if (fi != NULL) {
        sb_appendf(&s, "%s\n  %s: %s\n  %s: %s%s%s\n  %s: %s\n  %s: %s\n  %s: %s\n  %s: %s\n",
                   TR("Fonts are read from the system font folders at runtime (no fonts are shipped); fallback per code point."),
                   TR("UI font"), fi->ui_file[0] != '\0' ? fi->ui_file : TR("(built-in default)"),
                   TR("Mono font"),
                   fi->mono_file[0] != '\0' ? fi->mono_file : TR("(built-in default)"),
                   fi->mono_cjk_file[0] != '\0' ? " + " : "",
                   fi->mono_cjk_file[0] != '\0' ? fi->mono_cjk_file : "",
                   TR("Bold font"),
                   fi->bold_file[0] != '\0' ? fi->bold_file : TR("(no Bold face on this system; titles are not bolded)"),
                   TR("Symbols font"), fi->sym_file[0] != '\0' ? fi->sym_file : "-",
                   TR("Mono emoji font"), fi->emoji_file[0] != '\0' ? fi->emoji_file : "-",
                   TR("Color emoji font"), ce_ready() ? ce_file() : TR("(none)"));
      }
    }
    sb_appendf(&s, "\n%s\n\n%s\n%s\n",
               TR("Keep scrolling with the mouse wheel to see the rest."),
               TR("Color emoji: Twemoji © X Inc., CC-BY 4.0 (github.com/mozilla/twemoji-colr)"),
               TR("Built-in fallback fonts: AWTK default.ttf / default_full.ttf"));
    if (w != NULL) {
      widget_set_text_utf8(w, sb_str(&s));
      /* mledit 设完文本会把光标到末尾、画面滚到最后一屏；关于页应该从头看起 */
      mledit_scroll_to_offset(w, 0);
    }
    sb_free(&s);
    {
      widget_t* sub = widget_lookup(dlg, "lb_about_sub", TRUE);
      if (sub != NULL) {
        char sbuf[256];
        tk_snprintf(sbuf, sizeof(sbuf), TR("piGui %s · Language: %s"), PIGUI_VERSION,
                    i18n_current_label());
        widget_set_text_utf8(sub, sbuf);
      }
    }
    widget_on(widget_lookup(dlg, "btn_ok", TRUE), EVT_CLICK, on_close_dialog, NULL);
    widget_on(widget_lookup(dlg, "btn_upgrade", TRUE), EVT_CLICK, on_btn_upgrade, NULL);
    about_update_refresh(dlg);
    widget_add_timer(dlg, about_update_tick, 150);
  }
  return RET_OK;
}

static ret_t on_key_shortcut(void* ctx, event_t* e) {
  key_event_t* evt = key_event_cast(e);
  (void)ctx;
  if (evt == NULL) return RET_OK;
  if (platform_env_get_bool("PIGUI_KEYDEBUG"))
    log_debug("piGui: 按键(窗口) key=%d ctrl=%d shift=%d alt=%d\n", evt->key, evt->ctrl, evt->shift,
              evt->alt);
  s_mod_ctrl = evt->ctrl;
  s_mod_shift = evt->shift; /* 鼠标点的时候要看这两个（pointer 事件不带） */
  if (evt->alt && !evt->ctrl && evt->key == TK_KEY_q) {
    if (queue_undo_withdraw()) return RET_STOP;
    return RET_OK;
  }
  if (evt->alt && !evt->ctrl && evt->key == TK_KEY_i) {
    if (queue_undo_promote()) return RET_STOP;
    return RET_OK;
  }
  if (evt->ctrl) {
    if (platform_env_get_bool("PIGUI_KEYDEBUG")) {
      widget_t* t = ui_focus_widget();
      log_debug("piGui: Ctrl+键 时焦点=%s / %s 打字中=%d\n", t == NULL ? "-" : widget_get_type(t),
                t == NULL ? "-" : t->name, (int)ui_is_typing());
    }
    switch (evt->key) {
      case TK_KEY_n:
        new_chat();
        return RET_STOP;
      case TK_KEY_o:
        add_folder_start();
        return RET_STOP;
      case TK_KEY_k:
        if (pi_is_alive(a.pi)) pi_send_simple(a.pi, "compact");
        return RET_STOP;
      case TK_KEY_r:
        catalog_rescan();
        return RET_STOP;
      case TK_KEY_d:
        new_chat();
        return RET_STOP;
      case TK_KEY_EQUAL:
      case TK_KEY_PLUS:
        scale_zoom(0.1f);
        return RET_STOP;
      case TK_KEY_MINUS:
        scale_zoom(-0.1f);
        return RET_STOP;
      case TK_KEY_0:
        scale_reset();
        return RET_STOP;
      case TK_KEY_z:
        /* 撤销最近一批删除（删不弹确认的代价就靠这个补回来） */
        if (s_undo_n > 0) {
          log_debug("piGui: Ctrl+Z 撤销刚才的删除（%d 个）\n", (int)s_undo_n);
          undo_last_delete();
          return RET_STOP;
        }
        log_debug("piGui: Ctrl+Z：没有可撤销的删除\n");
        return RET_OK;
      case TK_KEY_a:
        if (!ui_is_typing()) {
          char** list = NULL;
          int32_t n = sel_ordered_paths(&list, MAX_SEL), i;
          s_sel_mode = TRUE;
          for (i = 0; i < n; i++) sel_add(list[i]);
          TKMEM_FREE(list);
          log_debug("piGui: Ctrl+A 全选（%d 个）\n", (int)s_sel_n);
          sel_refresh();
          return RET_STOP;
        }
        break;
      case TK_KEY_c:
        /* 聊天区有选区才接管：焦点在输入框/过滤框时让 mledit/edit 自己复制它自己的选区 */
        if (!ui_is_typing() && chat_has_selection(&a.chat)) {
          if (chat_copy_selection(&a.chat)) {
            log_debug("piGui: Ctrl+C 已复制聊天选区\n");
            state_flash(TR("Copied to clipboard"));
          }
          return RET_STOP;
        }
        break;
      default:
        break;
    }
    return RET_OK;
  }

  /* 没摁 Ctrl 的列表键盘：Esc 退多选、Del 删、↑↓ 走焦点行。
     勾选/多选只靠鼠标（点复选框、Ctrl+点、Shift+点、右键菜单「多选…」）——
     空格不当多选开关：在列表里按下空格却把一整列变成勾选态，误触了还不知道怎么退。
     在输入框/过滤框里打字时不抢这些键。 */
  if (ui_is_typing()) return RET_OK;
  switch (evt->key) {
    case TK_KEY_ESCAPE:
      if (s_sel_mode) {
        log_debug("piGui: Esc：退出多选\n");
        s_sel_mode = FALSE;
        sel_clear();
        sel_refresh();
        return RET_STOP;
      }
      if (s_wUndo != NULL && s_wUndo->visible) {
        undo_bar_hide();
        return RET_STOP;
      }
      if (chat_has_selection(&a.chat)) {
        log_debug("piGui: Esc：清掉聊天区选区\n");
        chat_clear_selection();
        if (a.sv_chat != NULL) widget_invalidate_force(a.sv_chat, NULL);
        return RET_STOP;
      }
      return RET_OK;
    case TK_KEY_DELETE:
      if (s_sel_n > 0) {
        log_debug("piGui: Del：删所勾选 %d 个\n", (int)s_sel_n);
        delete_or_ask(s_sel, s_sel_n);
        return RET_STOP;
      }
      if (s_focus_path[0] != '\0') {
        char* one[1];
        one[0] = s_focus_path;
        log_debug("piGui: Del：删焦点行\n");
        delete_or_ask(one, 1);
        return RET_STOP;
      }
      return RET_OK;
    case TK_KEY_F2:
      if (s_focus_path[0] != '\0') {
        rename_session_open(s_focus_path);
        return RET_STOP;
      }
      return RET_OK;
    case TK_KEY_UP:
    case TK_KEY_DOWN:
      focus_row_move(evt->key == TK_KEY_DOWN ? 1 : -1);
      return RET_OK;
    default:
      break;
  }
  return RET_OK;
}

/* 抬键也要镜像修饰键：松开 Ctrl 后掩码里就没它了，不然 Ctrl+点会一直有 Ctrl */
static ret_t on_key_mod(void* ctx, event_t* e) {
  key_event_t* evt = key_event_cast(e);
  (void)ctx;
  if (evt == NULL) return RET_OK;
  s_mod_ctrl = evt->ctrl;
  s_mod_shift = evt->shift;
  return RET_OK;
}

/* 窗口去后台了（Alt+Tab 走）修饰键可能是错的：清掉 */
static ret_t on_win_bg(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  s_mod_ctrl = FALSE;
  s_mod_shift = FALSE;
  return RET_OK;
}

/* 界面上正在打字吗（输入框/过滤框）：在打字就别抢方向键/Delete */
/* “正在打字”看哪个控件在接文字：IME 目标（点输入框只会设它，不会设 key_target）。
   光看 a.win->key_target 会错：实测点在输入框上，key_target 是个 view，
   于是“在框里 Ctrl+A”被当成“全选会话”。 */
static widget_t* ui_focus_widget(void) {
  input_method_t* im = input_method();
  widget_t* t = (im != NULL) ? im->widget : NULL;
  if (t == NULL && a.win != NULL) t = a.win->key_target;
  return t;
}

static bool_t ui_is_typing(void) {
  widget_t* t = ui_focus_widget();
  const char* type;
  if (t == NULL) return FALSE;
  if (t == a.input) return TRUE;
  /* 输入框之外还可能落在别的可打字控件上（过滤框、下拉框里的编辑区）：
     那些地方 Ctrl+A/C 这类键得留给控件自己，不然“在框里全选”会变成“全选会话”。 */
  type = widget_get_type(t);
  if (type != NULL && (tk_str_eq(type, WIDGET_TYPE_EDIT) || tk_str_eq(type, WIDGET_TYPE_MLEDIT) ||
                       tk_str_eq(type, WIDGET_TYPE_EDIT_EX) ||
                       tk_str_eq(type, WIDGET_TYPE_COMBO_BOX) ||
                       tk_str_eq(type, WIDGET_TYPE_COMBO_BOX_EX) ||
                       tk_str_eq(type, WIDGET_TYPE_SPIN_BOX))) {
    return TRUE;
  }
  return FALSE;
}

/* ↑↓ 移动焦点行（不需要控件焦点：窗口层接键，自己记路径） */
static void focus_row_move(int32_t dir) {
  char** list = NULL;
  int32_t n = sel_ordered_paths(&list, MAX_SEL * 4), i, at = -1;
  if (n <= 0) return;
  for (i = 0; i < n; i++) {
    if (list[i] != NULL && path_same(list[i], s_focus_path)) at = i;
  }
  if (at < 0) at = dir > 0 ? -1 : 0;
  at = tk_max(0, tk_min(n - 1, at + dir));
  tk_snprintf(s_focus_path, sizeof(s_focus_path), "%s", list[at] == NULL ? "" : list[at]);
  TKMEM_FREE(list);
  log_debug("piGui: 焦点行 -> %s\n", s_focus_path);
  refresh_sidebar_now();
}

#if 1 /* 只在 PIGUI_WHEEL_DEBUG=1 时才注册，留着方便查滚轮问题 */
static ret_t on_wheel_debug(void* ctx, event_t* e) {
  wheel_event_t* w = (wheel_event_t*)e;
  log_debug("piGui: 滚轮事件 dy=%d x=%d y=%d target=%p\n", w->dy, (int)w->x, (int)w->y,
            (void*)w->e.target);
  return RET_OK;
}

static ret_t on_wheel_before_debug(void* ctx, event_t* e) {
  wheel_event_t* w = (wheel_event_t*)e;
  log_debug("piGui: 到达聊天滚动视图 dy=%d x=%d y=%d\n", w->dy, (int)w->x, (int)w->y);
  return RET_OK;
}

static ret_t on_pointer_move_debug(void* ctx, event_t* e) {
  pointer_event_t* p = (pointer_event_t*)e;
  log_debug("piGui: 指针 x=%d y=%d\n", (int)p->x, (int)p->y);
  return RET_OK;
}
#endif /* PIGUI_DEBUG_BUILD */

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_WHEEL=N 从 3s 起每 400ms 往窗口管理器注入一个滚轮事件（先上后下交替），
 * 走的是和真实滚轮一样的路由（window_manager_dispatch_input_event），
 * 用来验证 scroll_bar / 滚动视图那条链路，不依赖系统前台。 */
static int32_t s_test_wheel_left = 0;
static int32_t s_test_wheel_dir = -1;

static ret_t wheel_test_timer(const timer_info_t* timer) {
  wheel_event_t evt;
  event_t* e;
  int32_t cx = 0;
  int32_t cy = 0;
  (void)timer;
  if (a.sv_chat != NULL) {
    widget_t* p = a.sv_chat;
    while (p != NULL && p != a.win) {
      cx += p->x;
      cy += p->y;
      p = p->parent;
    }
    cx += a.sv_chat->w / 2;
    cy += a.sv_chat->h / 2;
  } else {
    cx = 500;
    cy = 300;
  }
  if (s_test_wheel_left <= 0) return RET_REMOVE;
  s_test_wheel_left--;
  /* PIGUI_WHEEL_DIR=1 才向下滚（默认向上，验证“看前面的历史”） */
  {
    char* d = platform_get_env("PIGUI_WHEEL_DIR");
    if (d != NULL) {
      s_test_wheel_dir = atoi(d) > 0 ? 1 : -1;
      TKMEM_FREE(d);
    }
  }
  {
    /* 先“动一下鼠标”：input_device_status 会把滚轮事件的 x/y 改成最后一次指针位置，
     * 不先给指针事件的话滚轮会落到 (0,0) 那个控件上，测出来就是“滚轮没用”。 */
    pointer_event_t pe;
    event_t* p = pointer_event_init(&pe, EVT_POINTER_MOVE, a.win, cx, cy);
    if (p != NULL) window_manager_dispatch_input_event(window_manager(), p);
  }
  e = wheel_event_init(&evt, EVT_WHEEL, window_manager(), s_test_wheel_dir * 120);
  if (e == NULL) return RET_REMOVE;
  evt.x = cx;
  evt.y = cy;
  log_debug("piGui: 注入滚轮 dy=%d x=%d y=%d\n", evt.dy, (int)evt.x, (int)evt.y);
  window_manager_dispatch_input_event(window_manager(), e);
  log_debug("piGui: 注入后 dy=%d x=%d y=%d yoff=%d virtual=%d\n", evt.dy, (int)evt.x, (int)evt.y, a.sv_chat == NULL ? -1 : (int32_t)SCROLL_VIEW(a.sv_chat)->yoffset,
            a.sv_chat == NULL ? -1 : (int32_t)SCROLL_VIEW(a.sv_chat)->virtual_h);
  return s_test_wheel_left > 0 ? RET_REPEAT : RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (wheel 注入测试钩子) */

/* 滚轮兜底：AWTK 里滚轮是靠 scroll_bar 在父控件上注册的 EVT_WHEEL_BEFORE_CHILDREN 处理
 * （scroll_bar_m 那个 mobile 变体压根没注册），实测某些情况下事件到了滚动视图也没滚。
 * 这里自己接一层：scroll_bar 已经处理过会返回 RET_STOP，我们的处理器就不会被调到，
 * 只有它没接住时才由我们滚，避免重复滚动。 */
static ret_t on_scroll_view_wheel(void* ctx, event_t* e) {
  wheel_event_t* w = (wheel_event_t*)e;
  widget_t* sv = WIDGET(ctx);
  int32_t step = tk_max(24, (int32_t)(90 * s_scale));
  int32_t off = 0;
  int32_t max_off = 0;
  if (sv == NULL || w == NULL || w->dy == 0) return RET_OK;
  if (w->ctrl || w->alt || w->shift) return RET_OK; /* 带修饰键留给别处用 */
  max_off = tk_max(0, (int32_t)SCROLL_VIEW(sv)->virtual_h - sv->h);
  if (max_off <= 0) return RET_OK;
  off = (int32_t)SCROLL_VIEW(sv)->yoffset;
  off += (w->dy > 0 ? -step : step);
  off = tk_max(0, tk_min(off, max_off));
  if (off == (int32_t)SCROLL_VIEW(sv)->yoffset) return RET_STOP; /* 到头了，别再冒泡 */
  log_debug("piGui: 滚轮兜底 dy=%d -> yoff=%d/%d\n", w->dy, off, max_off);
  scroll_view_set_offset(sv, 0, off);
  if (sv == a.sv_chat) chat_follow_note(); /* 往上滚了就别再自动跟底部（滑块由 EVT_PAGE_CHANGING 补） */
  return RET_STOP;
}

static ret_t on_chat_scroll(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  chat_follow_note(); /* 拖内容滚的那条路：EVT_SCROLL 会发，跟追底部一起更新 */
  log_debug("piGui: 滚动 yoff=%d total=%d follow=%d\n", (int32_t)SCROLL_VIEW(a.sv_chat)->yoffset,
            a.chat.total_h, (int)a.chat.follow);
  return RET_OK;
}

/* AWTK 的 x/y 表达式只支持 c/m/r/b 与绝对值，不支持 "r-76" 这类偏移；
 * 主窗口的动态布局统一在这里按当前窗口尺寸算。 */
/* 左侧竖栏的宽：那四个都是通用图标（不写字），所以不用跟着语言拉长。 */
#define RAIL_W ((int32_t)(56 * app_scale()))
#define HEADER_H ((int32_t)(52 * app_scale()))
#define COMPOSER_H ((int32_t)(132 * app_scale()))
#define PAD_X ((int32_t)(24 * app_scale()))

static widget_t* s_wRail = NULL;
static widget_t* s_wContent = NULL;
static widget_t* s_wHeader = NULL;
static widget_t* s_btnAbout = NULL;
static widget_t* s_edFilter = NULL;
static widget_t* s_btnStop = NULL;
static widget_t* s_lbJump = NULL;
static widget_t* s_btnFolder = NULL;
static widget_t* s_btnRefresh = NULL;
static widget_t* s_btnLang = NULL;
static widget_t* s_btnRemote = NULL;
static widget_t* s_lbSideTitle = NULL;

static void cache_layout_widgets(void) {
  if (a.win == NULL) return;
  s_wRail = widget_lookup(a.win, "rail", TRUE);
  s_wSidebar = widget_lookup(a.win, "sidebar", TRUE);
  s_wContent = widget_lookup(a.win, "content", TRUE);
  s_wHeader = widget_lookup(a.win, "header", TRUE);
  s_wComposer = widget_lookup(a.win, "composer", TRUE);
  s_btnAbout = widget_lookup(a.win, "btn_about", TRUE);
  s_btnFolder = widget_lookup(a.win, "btn_folder", TRUE);
  s_btnRefresh = widget_lookup(a.win, "btn_refresh", TRUE);
  s_btnLang = widget_lookup(a.win, "btn_lang", TRUE);
  s_btnRemote = widget_lookup(a.win, "btn_remote", TRUE);
  s_lbSideTitle = widget_lookup(a.win, "lb_side_title", TRUE);
  s_edFilter = widget_lookup(a.win, "filter", TRUE);
  if (a.sv_sessions != NULL) {
    /* 右键侧栏空白处 = 一个通用菜单（进多选 / 删选中的） */
    widget_on(a.sv_sessions, EVT_CONTEXT_MENU, on_side_context, NULL);
  }
  s_btnStop = widget_lookup(a.win, "btn_stop", TRUE);
  s_btnClip = widget_lookup(a.win, "btn_clip", TRUE);
  s_btnClipX = widget_lookup(a.win, "btn_clip_x", TRUE);
  s_lbAttach = widget_lookup(a.win, "lb_attach", TRUE);
  s_lbJump = widget_lookup(a.win, "lb_jump", TRUE);
  if (s_lbJump != NULL) {
    /* 按下就响应（浮动按钮手感），抬起那发也接一次：两条路哪条先到都算。
       重复触发无害——on_jump_to_bottom 就是“滚到底 + 重新跟底”。 */
    widget_on(s_lbJump, EVT_POINTER_DOWN, on_jump_to_bottom, NULL);
    widget_on(s_lbJump, EVT_CLICK, on_jump_to_bottom, NULL);
  }
}

/* “回到底部”那颗：以前只是显示/隐藏，没人接点击，看着能点其实点了没反应。 */
static ret_t on_jump_to_bottom(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (a.sv_chat == NULL) return RET_OK;
  a.chat.follow = TRUE;
  chat_scroll_to_bottom(&(a.chat));
  update_jump_hint();
  log_debug("piGui: 点了回到底部\n");
  return RET_STOP;
}

/* 滚动条是 XML 建的子控件，改变滚动区大小后它不会跟着走（会跑到左边把图标栏压住） */
static void relayout_scroll_bar(widget_t* sv) {
  widget_t* bar = sv_bar_of(sv);
  if (sv == NULL || bar == NULL) return;
  if (bar->parent == sv) {
    widget_move_resize(bar, sv->w - bar->w, 0, bar->w, sv->h);
  } else {
    /* 条子在 scroll_view 的父容器里：贴右边、高度跟滚动区一致 */
    widget_move_resize(bar, sv->x + sv->w - bar->w, sv->y, bar->w, sv->h);
  }
  /* 高度变了滑块尺寸也要重算（sv_sync_bar 顺带把 virtual_size 写回去） */
  sv_sync_bar(sv, (int32_t)SCROLL_VIEW(sv)->virtual_h);
}

/* ---------- 滚动条：自己接线 ----------
 * AWTK 里普通 scroll_view 和它身上的 scroll_bar 之间没有线：全库只有 list_view /
 * mledit / rich_text_view 会去 scroll_bar_set_params 并监听它的 EVT_VALUE_CHANGED。
 * 聊天区/侧栅那个 scroll_bar_d 因此 virtual_size 一直是 0：滑块撑满整条、拖了没反应
 * （scroll_bar.c:254/306：virtual_size 不超过控件高就算不出滑块、也不吃滚轮），能滚
 * 全靠我们自己那层 on_scroll_view_wheel。这里把线接上：
 *   · 内容或偏移一变 → sv_sync_bar 把 virtual_size 和滑块位置写回去
 *   · 拖滑块 → EVT_VALUE_CHANGED → 换算成 yoffset 写回滚动视图
 *   · 滑块自己的滚轮关掉（scroll_bar_set_wheel_scroll FALSE），滚轮只走
 *     on_scroll_view_wheel 那一层，免得一次滚轮滚两下。
 * value 域是 0..virtual_size，yoffset 域是 0..virtual_size-h，换算照 mledit
 * （mledit.c:1144 与 mledit.c:1177）：value = off*vh/(vh-h)、off = value*(vh-h)/vh。 */
static int32_t sv_wheel_step(void) {
  return tk_max(24, (int32_t)(90 * app_scale()));
}

static widget_t* sv_bar_of(widget_t* sv) {
  const char* name = NULL;
  if (sv == NULL) return NULL;
  if (sv == a.sv_chat) name = "bar_chat";
  else if (sv == a.sv_sessions) name = "bar_sessions";
  else if (sv->name != NULL && tk_str_eq(sv->name, "rf_list")) name = "bar_rf";
  if (name != NULL && sv->parent != NULL) {
    widget_t* bar = widget_child(sv->parent, name);
    if (bar != NULL) return bar;
  }
  /* 老结构（条子挂在 scroll_view 里面）还认，免得哪里没改到直接空指针 */
  return widget_lookup(sv, "scroll_bar", FALSE);
}

static void sv_sync_bar(widget_t* sv, int32_t virtual_h) {
  widget_t* bar = sv_bar_of(sv);
  int32_t vh = 0;
  int32_t off = 0;
  if (sv == NULL || bar == NULL) return;
  vh = tk_max(virtual_h, sv->h);
  scroll_bar_set_params(bar, vh, sv_wheel_step());
  if (vh <= sv->h) {
    scroll_bar_set_value_only(bar, 0);
  } else {
    off = (int32_t)SCROLL_VIEW(sv)->yoffset;
    off = tk_max(0, tk_min(off, vh - sv->h));
    scroll_bar_set_value_only(bar, (int32_t)(((int64_t)off * vh) / (vh - sv->h)));
  }
  widget_invalidate_force(bar, NULL);
}

/* 偏移一变（滚轮、拖内容、拖滑块、程序设的）就把滑块补一遍。
 * scroll_view_set_yoffset 在发这个事件前已经把 yoffset 写好了，读得到新值。 */
static ret_t on_sv_offset_changed(void* ctx, event_t* e) {
  widget_t* sv = WIDGET(ctx);
  (void)e;
  sv_sync_bar(sv, (int32_t)SCROLL_VIEW(sv)->virtual_h);
  return RET_OK;
}

/* 拖滑块 → 写回 yoffset。我们自己走的是 set_value_only（不发事件），所以不会来回打架。 */
static ret_t on_sv_bar_value(void* ctx, event_t* e) {
  widget_t* sv = WIDGET(ctx);
  widget_t* bar = (e == NULL || e->target == NULL) ? NULL : WIDGET(e->target);
  int32_t vh = 0;
  int32_t value = 0;
  int64_t off = 0;
  if (sv == NULL || bar == NULL) return RET_OK;
  vh = tk_max((int32_t)SCROLL_VIEW(sv)->virtual_h, sv->h);
  if (vh <= sv->h) return RET_OK;
  value = widget_get_value_int(bar);
  off = ((int64_t)(vh - sv->h) * (int64_t)value) / (int64_t)vh;
  off = tk_max(0, tk_min(off, (int64_t)(vh - sv->h)));
  if ((int32_t)off == (int32_t)SCROLL_VIEW(sv)->yoffset) return RET_OK;
  scroll_view_set_offset(sv, 0, (int32_t)off);
  if (platform_env_get_bool("PIGUI_DEBUG"))
    log_debug("piGui: 拖滚动条 value=%d/%d -> %s yoff=%d\n", value, vh, sv->name, (int32_t)off);
  if (sv == a.sv_chat) chat_follow_note();
  return RET_OK;
}

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_BARDRAG=0.5 八秒后把聊天滚动条的 value 设到中间（等价于用户把滑块拖到中间），
   用来验证“拖滑块 -> 滚动视图跟着走”这条路（真鼠标注入在这台机器上被安全软件挡了，点不进去）。 */
static ret_t bar_drag_test_timer(const timer_info_t* timer) {
  widget_t* bar = sv_bar_of(a.sv_chat);
  char* v = platform_get_env("PIGUI_BARDRAG");
  int32_t vh = a.sv_chat == NULL ? 0 : (int32_t)SCROLL_VIEW(a.sv_chat)->virtual_h;
  if (bar != NULL && v != NULL && vh > 0) {
    double f = atof(v);
    int32_t value = (int32_t)(vh * f);
    log_debug("piGui: 测试拖滑块：value=%d/%d\n", value, vh);
    widget_set_value_int(bar, value);
  }
  if (v != NULL) TKMEM_FREE(v); /* env_get 返新串，早退也要释放 */
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (bar_drag 测试钩子) */

static void sv_wire(widget_t* sv) {
  widget_t* bar = sv_bar_of(sv);
  if (sv == NULL) return;
  widget_on(sv, EVT_PAGE_CHANGING, on_sv_offset_changed, sv);
  if (bar != NULL) {
    scroll_bar_set_wheel_scroll(bar, FALSE); /* 滚轮只走 on_scroll_view_wheel，别双滚 */
    widget_on(bar, EVT_VALUE_CHANGED, on_sv_bar_value, sv);
    scroll_bar_set_params(bar, tk_max((int32_t)SCROLL_VIEW(sv)->virtual_h, sv->h),
                          sv_wheel_step());
  }
}

/* 用户手动往上滚了还剩不跟底部。
 * 不能只靠 on_chat_scroll：这个 AWTK 里 scroll_view_set_offset() 不发 EVT_SCROLL
 * （只有拖内容和 set_prop("yoffset") 才发，scroll_view.c:454/736/742），而滚轮、
 * 加载历史、缩放都是我们直接调 set_offset 的 → follow 一直停在 TRUE，会话在跑时
 * 每 30ms 一次 chat_layout 都把视图拽回底部（chat.c:1201），看上去就是“往上滚不动”。 */
static void chat_follow_note(void) {
  a.chat.follow = chat_at_bottom(&(a.chat));
  update_jump_hint();
}

/* 不在底部就飘“回到底部”（XML 里默认 hidden，以前从来没人把它打开） */
static void update_jump_hint(void) {
  if (s_lbJump == NULL || a.sv_chat == NULL) return;
  widget_set_visible(s_lbJump, (!a.chat.follow && a.chat.total_h > a.sv_chat->h) ? TRUE : FALSE);
}

static void relayout_window(void) {
  int32_t ww = a.win == NULL ? 0 : a.win->w;
  int32_t wh = a.win == NULL ? 0 : a.win->h;
  int32_t side_w;
  int32_t cx;
  int32_t cw;
  int32_t comp_w;
  int32_t comp_h;
  int32_t comp_y;
  int32_t row_y;
  int32_t in_w;
  int32_t model_w;
  int32_t send_x;
  int32_t stop_x;
  int32_t btn_w;
  int32_t btn_h;
  int32_t state_w = SC(110);
  int32_t usage_w;

  if (ww <= 0 || wh <= 0) return;

  side_w = (ww < SC(1100)) ? SC(240) : SC(300);
  if (side_w > ww / 3) side_w = tk_max(SC(170), ww / 3);

  if (s_wRail != NULL) widget_move_resize(s_wRail, 0, 0, RAIL_W, wh);
  if (s_btnAbout != NULL) widget_move_resize(s_btnAbout, SC(8), wh - SC(46), SC(40), SC(32));
  {
    /* 左侧图标栏的按钮也按比例排（XML 里是固定像素） */
    int32_t b_x = SC(8);
    int32_t b_w = RAIL_W - SC(16);
    int32_t b_h = SC(32);
    int32_t gap = SC(6);
    int32_t b_y = SC(14);
    if (s_btnFolder != NULL) widget_move_resize(s_btnFolder, b_x, b_y, b_w, b_h);
    if (s_btnRefresh != NULL) widget_move_resize(s_btnRefresh, b_x, b_y + (b_h + gap), b_w, b_h);
    if (s_btnLang != NULL) widget_move_resize(s_btnLang, b_x, b_y + (b_h + gap) * 2, b_w, b_h);
    if (s_btnRemote != NULL) widget_move_resize(s_btnRemote, b_x, b_y + (b_h + gap) * 3, b_w, b_h);
  }
  if (s_lbSideTitle != NULL)
    widget_move_resize(s_lbSideTitle, SC(16), SC(10), side_w - SC(32), SC(28));

  if (s_wSidebar != NULL) widget_move_resize(s_wSidebar, RAIL_W, 0, side_w, wh);
  if (s_edFilter != NULL)
    widget_move_resize(s_edFilter, SC(14), SC(46), side_w - SC(28), SC(34));
  {
    /* 多选模式才露出来的那条（几个已选 + 删除 + 好了），会话列表跟着往下摊 */
    int32_t barH = 0;
    if (s_wSelBar != NULL && s_sel_mode) {
      int32_t gap = SC(6);
      int32_t inner = side_w - SC(28);
      int32_t wd = btn_pref_w(s_btnSelDel, SC(56));
      int32_t wn = btn_pref_w(s_btnSelDone, SC(48));
      int32_t ws = btn_pref_w(s_btnSelStop, SC(48));
      int32_t group;
      int32_t x, lab_w;
      barH = SC(34);
      /* 三颗等宽（按最长那句定宽），整排右端对齐行的右边界；
       * 宽到装不下就等比降到三等分，这样哪一档缩放、哪种语言都不会顶出侧栅。 */
      wd = tk_max(wd, tk_max(wn, ws));
      group = wd * 3 + gap + gap;
      if (group > inner) {
        wd = (inner - gap - gap) / 3;
        if (wd < SC(28)) wd = SC(28);
        group = wd * 3 + gap + gap;
      }
      widget_set_visible(s_wSelBar, TRUE);
      widget_move_resize(s_wSelBar, SC(14), SC(86), inner, barH);
      /* 从右往左排：删除 → 好了 → 停止（删除是危项，留在最右） */
      x = inner;
      if (s_btnSelDel != NULL) {
        widget_move_resize(s_btnSelDel, x - wd, SC(3), wd, barH - SC(6));
        x -= wd + gap;
      }
      if (s_btnSelDone != NULL) {
        widget_move_resize(s_btnSelDone, x - wd, SC(3), wd, barH - SC(6));
        x -= wd + gap;
      }
      if (s_btnSelStop != NULL) {
        widget_move_resize(s_btnSelStop, x - wd, SC(3), wd, barH - SC(6));
        x -= wd;
      }
      /* “已选 N 项”只占剩下的那段；连两个字都放不下就不显示，别叠在按钮底下 */
      lab_w = x - gap;
      if (s_lbSelCount != NULL) {
        s_sel_lab_fit = lab_w >= SC(44);
        widget_set_visible(s_lbSelCount, s_sel_lab_fit);
        widget_move_resize(s_lbSelCount, 0, 0, tk_max(0, lab_w), barH);
      }
      sel_bar_text();
      widget_invalidate_force(s_wSelBar, NULL);
    }
    if (a.sv_sessions != NULL) {
      widget_move_resize(a.sv_sessions, 0, SC(90) + barH, side_w,
                         tk_max(SC(60), wh - SC(90) - barH - SC(52)));
      relayout_scroll_bar(a.sv_sessions);
    }
  }
  if (a.lb_side_foot != NULL)
    widget_move_resize(a.lb_side_foot, SC(16), wh - SC(30), tk_max(SC(60), side_w - SC(32)),
                       SC(24));

  cx = RAIL_W + side_w;
  cw = tk_max(360, ww - cx);
  if (s_wContent != NULL) widget_move_resize(s_wContent, cx, 0, cw, wh);

  usage_w = tk_min(400, tk_max(120, cw / 3));
  if (s_wHeader != NULL) widget_move_resize(s_wHeader, 0, 0, cw, HEADER_H);
  if (a.lb_project != NULL)
    widget_move_resize(a.lb_project, 18, 0, tk_min(SC(220), cw), HEADER_H);
  if (a.lb_state != NULL) widget_move_resize(a.lb_state, cw - PAD_X - state_w, 0, state_w, HEADER_H);
  if (a.lb_usage != NULL)
    widget_move_resize(a.lb_usage, cw - PAD_X - state_w - 12 - usage_w, 0, usage_w, HEADER_H);
  if (a.lb_session != NULL)
    widget_move_resize(a.lb_session, SC(236), 0,
                       tk_max(60, cw - SC(236) - PAD_X - state_w - 12 - usage_w - 12), HEADER_H);

  comp_w = tk_max(320, cw - 2 * PAD_X);
  in_w = comp_w - 2 * SC(12);

  /* 底下那一排（模型/思考/附件/清除/附件名）在窗口窄或缩放大的时候会钻到“停止/发送”
     底下（1280 宽 + 1.4 倍缩放就撞上了，2.0 倍连模型+思考都塞不下一排）。
     塞不下就拆排：模型/思考搬到上头自己的排（这一排再塞不下就换行），
     附件那一排和停止/发送同排；composer 按排数加高，输入框高度不变。 */
  {
    int32_t btn_w0 = SC(76);
    int32_t limit0 = comp_w - SC(12) - btn_w0 - (SC(8) + btn_w0) - SC(22);
    int32_t think_w0 = tk_max(SC(70), tk_min(SC(120), in_w / 8));
    int32_t model_w0 = tk_min(SC(300), in_w / 3);
    int32_t need = model_w0 + SC(8) + think_w0 + SC(8) + SC(64) + SC(6) + SC(64);
    bool_t two = (SC(12) + need > limit0) ? TRUE : FALSE;
    int32_t lines = 1;
    if (two && model_w0 + SC(8) + think_w0 > in_w) lines = 2;
    if (two != s_comp_two_row && platform_env_get_bool("PIGUI_LAYOUT_DEBUG"))
      log_debug("piGui: 排版：按钮排%s（一排可用 %d 需要 %d 模型思考占 %d 排 缩放=%.2f）\n",
                two ? "拆成多排" : "一排放得下", (int)(limit0 - SC(12)), (int)need, lines,
                app_scale());
    s_comp_two_row = two;
    s_comp_lines_a = lines;
  }
  {
    bool_t q_mine = (s_q_owner != NULL && s_q_owner == a.pi) ? TRUE : FALSE;
    int32_t queued_h = (s_q_armed && q_mine) ? SC(28) : 0;
    int32_t att_h = (a.n_attach > 0) ? (SC(ATT_CHIP_BASE) + SC(10)) : 0;
    comp_h = (s_comp_two_row ? (SC(130) + s_comp_lines_a * SC(38)) : COMPOSER_H) + att_h + queued_h;
    comp_y = tk_max(HEADER_H + 80, wh - PAD_X - comp_h);
    if (s_wComposer != NULL) widget_move_resize(s_wComposer, PAD_X, comp_y, comp_w, comp_h);
    row_y = comp_h - SC(46);
    if (a.input != NULL)
      widget_move_resize(a.input, SC(12), SC(8) + queued_h + att_h, in_w,
                         tk_max(SC(40), comp_h - SC(8) - SC(46) - SC(6) - queued_h - att_h -
                                                    (s_comp_two_row ? s_comp_lines_a * SC(38) : 0)));
    queue_bar_ensure();
    if (s_lbQueued != NULL) {
      if (queued_h > 0) {
        bool_t icon_on = (s_btnQueuedSteer != NULL && s_btnQueuedSteer->visible);
        int32_t icon_w = icon_on ? SC(26) : 0;
        int32_t gap = icon_on ? SC(4) : 0;
        int32_t max_lw = tk_max(SC(40), in_w - icon_w - gap);
        int32_t lw = max_lw;
        if (s_lbQueued->text.str != NULL) {
          float_t tw = widget_measure_text(s_lbQueued, s_lbQueued->text.str);
          if (tw > 0 && tw < (float_t)max_lw) lw = (int32_t)tw + SC(2);
        }
        widget_move_resize(s_lbQueued, SC(12), SC(3), lw, SC(22));
        widget_set_sensitive(s_lbQueued, FALSE);
        widget_set_visible(s_lbQueued, TRUE);
        if (icon_on) {
          widget_move_resize(s_btnQueuedSteer, SC(12) + lw + gap, SC(3), icon_w, SC(22));
        }
      } else {
        widget_set_visible(s_lbQueued, FALSE);
        widget_set_sensitive(s_lbQueued, FALSE);
        if (s_btnQueuedSteer != NULL) {
          widget_set_visible(s_btnQueuedSteer, FALSE);
          widget_set_sensitive(s_btnQueuedSteer, FALSE);
        }
      }
    }
    att_bar_ensure();
    if (s_attBar != NULL) {
      if (s_att_built_gen != s_att_gen || s_att_built_chip != SC(ATT_CHIP_BASE)) {
        att_bar_rebuild();
        s_att_built_gen = s_att_gen;
        s_att_built_chip = SC(ATT_CHIP_BASE);
      }
      if (a.n_attach <= 0) {
        widget_set_sensitive(s_attBar, FALSE);
        if (s_attBar->visible) {
          widget_set_visible(s_attBar, FALSE);
          if (s_wComposer != NULL) widget_invalidate_force(s_wComposer, NULL);
        }
      } else {
        widget_move_resize(s_attBar, SC(12), SC(7) + queued_h, in_w, SC(ATT_CHIP_BASE));
        widget_set_sensitive(s_attBar, TRUE);
        widget_set_visible(s_attBar, TRUE);
        att_bar_relayout();
      }
    }
  }
  btn_w = SC(76);
  btn_h = SC(38);
  send_x = comp_w - SC(12) - btn_w;
  stop_x = send_x - SC(8) - btn_w;
  if (a.btn_send != NULL) widget_move_resize(a.btn_send, send_x, row_y, btn_w, btn_h);
  if (s_btnStop != NULL) widget_move_resize(s_btnStop, stop_x, row_y, btn_w, btn_h);

  /* 刚删完飘那条「撤销」（F02）：坐在输入框上方，不推会话流（浮着） */
  if (s_wUndo != NULL) {
    int32_t uh = SC(38);
    int32_t bw = btn_pref_w(s_btnUndo, SC(76));
    int32_t max_bw = comp_w - SC(24) - SC(12) - SC(80); /* 给文案留够地方 */
    if (max_bw > 0 && bw > max_bw) bw = max_bw;
    widget_move_resize(s_wUndo, PAD_X, comp_y - uh - SC(8), comp_w, uh);
    if (s_btnUndo != NULL) widget_move_resize(s_btnUndo, comp_w - SC(12) - bw, SC(3), bw, uh - SC(6));
    if (s_lbUndo != NULL)
      widget_move_resize(s_lbUndo, SC(12), 0,
                         tk_max(SC(80), comp_w - SC(24) - bw - SC(12)), uh);
    if (s_wUndo->visible) widget_invalidate_force(s_wUndo, NULL);
  }

  /* 未检测到 pi 时浮在输入框上方的「一键安装 pi」横条 */
  if (s_wInstallBar != NULL) {
    int32_t ih = SC(44);
    int32_t bw = btn_pref_w(s_btnInstall, SC(104));
    int32_t max_bw = comp_w - SC(24) - SC(12) - SC(100);
    if (max_bw > 0 && bw > max_bw) bw = max_bw;
    widget_move_resize(s_wInstallBar, PAD_X, comp_y - ih - SC(8), comp_w, ih);
    if (s_btnInstall != NULL)
      widget_move_resize(s_btnInstall, comp_w - SC(12) - bw, SC(5), bw, ih - SC(10));
    if (s_lbInstall != NULL)
      widget_move_resize(s_lbInstall, SC(12), 0,
                         tk_max(SC(80), comp_w - SC(24) - bw - SC(12)), ih);
    if (s_wInstallBar->visible) widget_invalidate_force(s_wInstallBar, NULL);
  }

  {
    /* a_*：模型/思考那一排；b_*：和停止/发送同排的附件那一排 */
    int32_t b_limit = stop_x - SC(22);
    int32_t a_limit = s_comp_two_row ? (comp_w - SC(12)) : b_limit;
    int32_t chip_y = s_comp_two_row ? (row_y - s_comp_lines_a * SC(38)) : (row_y + SC(4));
    int32_t think_w = tk_max(SC(70), tk_min(SC(120), in_w / 8));
    int32_t clip_w = SC(64);
    int32_t clipx_w = SC(64);
    int32_t think_x, think_y, clip_x, clipx_x, mode_x, mode_w;
    int32_t show_clear = TRUE;

    model_w = tk_min(SC(300), in_w / 3);
    if (model_w > a_limit - SC(12)) model_w = a_limit - SC(12);
    if (model_w < SC(60)) model_w = SC(60);
    if (s_comp_lines_a == 2) {
      /* 模型一排、思考一排 */
      think_x = SC(12);
      think_y = chip_y + SC(38);
      think_w = tk_min(think_w, a_limit - think_x);
    } else {
      think_x = SC(12) + model_w + SC(8);
      think_y = chip_y;
      think_w = tk_min(think_w, a_limit - think_x);
    }

    clip_x = s_comp_two_row ? SC(12) : (think_x + think_w + SC(8));
    clipx_x = clip_x + clip_w + SC(6);
    if (clipx_x + clipx_w > b_limit) {
      clip_w = SC(48);
      clipx_w = SC(48);
      clipx_x = clip_x + clip_w + SC(6);
    }
    if (clipx_x + clipx_w > b_limit) show_clear = FALSE; /* 窄到两个按钮塞不下：只留“附件” */
    mode_x = clipx_x + clipx_w + SC(10);
    mode_w = b_limit - mode_x;

    if (a.cb_model != NULL) widget_move_resize(a.cb_model, SC(12), chip_y, model_w, SC(32));
    if (a.cb_thinking != NULL)
      widget_move_resize(a.cb_thinking, think_x, think_y, think_w, SC(32));
    if (s_btnClip != NULL) {
      if (clip_x + clip_w > b_limit) {
        widget_set_visible(s_btnClip, FALSE);
      } else {
        widget_move_resize(s_btnClip, clip_x, row_y + SC(4), clip_w, SC(32));
        widget_set_visible(s_btnClip, TRUE);
      }
    }
    if (s_btnClipX != NULL) {
      if (!show_clear || clipx_x + clipx_w > b_limit || a.n_attach == 0) {
        widget_set_visible(s_btnClipX, FALSE);
      } else {
        widget_move_resize(s_btnClipX, clipx_x, row_y + SC(4), clipx_w, SC(32));
        widget_set_visible(s_btnClipX, TRUE);
      }
    }
    if (s_lbAttach != NULL) widget_set_visible(s_lbAttach, FALSE);
    if (a.lb_mode != NULL) {
      if (mode_w < SC(60)) {
        widget_set_visible(a.lb_mode, FALSE);
      } else {
        widget_set_visible(a.lb_mode, TRUE);
        widget_move_resize(a.lb_mode, mode_x, row_y + SC(6), mode_w, SC(26));
      }
    }
  }

  if (a.sv_chat != NULL) {
    widget_move_resize(a.sv_chat, 0, HEADER_H, cw, tk_max(80, comp_y - HEADER_H - PAD_X));
    relayout_scroll_bar(a.sv_chat);
  }
  if (s_lbJump != NULL)
    widget_move_resize(s_lbJump, tk_max(0, cw - 174),
                       tk_max(HEADER_H + 8, comp_y - PAD_X - 44), 150, 30);
  mention_relayout();
}

static ret_t on_window_resize(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  relayout_window();
  if (a.sv_chat != NULL) chat_set_width(&(a.chat), a.sv_chat->w);
  if (a.sv_sessions != NULL) mark_sidebar_dirty();
  mark_chat_dirty();
  return RET_OK;
}

/* ------------------------------------------------------------ 定时泵 */

#ifdef PIGUI_DEMO_BUILT
static void demo_fill(void) {
  item_t* it;

  it = add_item(IT_USER, NULL);
  sb_set(&(it->text), "把 chat.c 里的行高缓存改成可配置的，然后确认编译和测试都没问题。");
  it->settled = TRUE;

  it = add_item(IT_ASSISTANT, NULL);
  sb_set(&(it->text),
         "先看一下现在的行高是从哪里来的，再决定参数放在哪一层。\n\n"
         "计划：\n"
         "1. 把行高放到 chat_view_t 里，按样式区分正文和代码\n"
         "2. 测量函数只读这个字段，不再自己猜\n"
         "3. 重新编译，确认没有回归\n\n"
         "改动大概是这样：\n\n"
         "```c\n"
         "static int32_t line_h(chat_view_t* cv, style_t kind)\n"
         "{\n"
         "    int32_t n = (kind == ST_CODE) ? cv->code_line_h : cv->line_h;\n"
         "    return n > 0 ? n : 18;\n"
         "}\n"
         "```\n\n"
         "以后要调行距只需要改一个地方。");
  it->settled = TRUE;

  it = add_item(IT_THINKING, NULL);
  sb_set(&(it->text), "他说的“行高缓存”应该是指 measure_text 每行都调一次 fk_text_measure_to_width 的开销……");
  it->settled = TRUE;

  it = add_item(IT_TOOL, "tc-1");
  it->tool = xstrdup("read");
  sb_set(&(it->meta), "D:/Work/piGui/src/chat.c");
  sb_set(&(it->args), "{\"path\":\"D:/Work/piGui/src/chat.c\",\"offset\":120,\"limit\":40}");
  sb_set(&(it->result),
         "static int32_t measure_text(widget_t* w, const char* text, int32_t wmax)\n"
         "{\n"
         "    fk_text_measure_to_width(context, text, wmax, &info);\n"
         "    return info.height;\n"
         "}\n");
  it->status = ST_DONE;
  it->start_ms = now_ms() - 1200;
  it->end_ms = it->start_ms + 1200;
  it->settled = TRUE;

  it = add_item(IT_TOOL, "tc-2");
  it->tool = xstrdup("bash");
  sb_set(&(it->meta), "cmake --build build");
  sb_set(&(it->result),
         "ninja: build stopped: subcommand failed.\n"
         "src/chat.c:325:13: error: 'widget_t' has no member named 'yoffset'");
  it->status = ST_ERROR;
  it->start_ms = now_ms() - 3500;
  it->end_ms = it->start_ms + 3500;
  it->settled = TRUE;

  it = add_item(IT_ASSISTANT, NULL);
  sb_set(&(it->text),
         "编译错误在 325 行：`yoffset` 不是 `widget_t` 的成员，要改成 `SCROLL_VIEW(sv)->yoffset`。"
         "改完重新编译通过，测试全绿。");
  it->settled = TRUE;

  add_system_item_f(TR("Compacted context: %dk -> about %dk"), 38, 12);
  a.streaming = FALSE;
}
#endif /*PIGUI_DEMO_BUILT*/

static bool_t s_no_max = FALSE;
static int32_t s_max_tries = 0;

static ret_t maximize_timer(const timer_info_t* timer) {
  if (s_no_max || s_max_tries >= 10) return RET_REMOVE;
  s_max_tries++;
  if (platform_maximize_window()) {
    mark_chat_dirty();
    mark_sidebar_dirty();
    return RET_REMOVE;
  }
  return RET_REPEAT;
}

static const char* s_pump_stage = "idle";
static int64_t s_pump_last_ms = 0;

static ret_t pump_timer(const timer_info_t* timer) {
  int64_t pump_now = now_ms();
  if (s_pump_last_ms > 0 && pump_now - s_pump_last_ms > 2000) {
    log_warn("piGui: 主循环停顿 %lldms（上一轮停在 %s 之后）\n",
             (long long)(pump_now - s_pump_last_ms), s_pump_stage);
  }
  s_pump_last_ms = pump_now;
  if (platform_is_terminated()) {
    /* kill / timeout / Ctrl+C：退出，但走正常关窗（app_close 会 pi_stop 收掉 pi 子进程），
       别把子进程和没写完的日志丢在那儿。 */
    app_logf("步骤：收到终止信号，按正常关窗流程退出");
    app_log_flush();
    main_loop_quit(main_loop());
    return RET_REMOVE;
  }
  s_pump_stage = "install_poll";
  install_poll_step();
  s_pump_stage = "mention_poll";
  mention_poll_scan();
  s_pump_stage = "pi_pump";
  if (a.pi != NULL) pi_pump(a.pi, 400);
  s_pump_stage = "bg_pump";
  pump_bg_processes();
  s_pump_stage = "catalog_ensure";
  {
    /* 前台和所有后台进程新建的会话文件都要补进侧栏（函数内部限流）：
       降后台之后 a.session_path 已经是别的会话了，只查前台会漏掉正在跑的那个 */
    int32_t wi;
    for (wi = 0; wi < s_wk_n; wi++) {
      if (s_wk[wi].pi != NULL && pi_is_alive(s_wk[wi].pi)) catalog_ensure_session(s_wk[wi].session_path);
    }
  }
  s_pump_stage = "pending_send";
  if (a.pending_send != NULL && a.state_ready && pi_is_alive(a.pi)) {
    log_debug("piGui: 自动发送提示词\n");
    send_current_text(a.pending_send);
    fflush(stdout);
    TKMEM_FREE(a.pending_send);
  }
  {
    static int32_t last_win_w = 0;
    static int32_t last_win_h = 0;
    if (a.win != NULL && (a.win->w != last_win_w || a.win->h != last_win_h)) {
      last_win_w = a.win->w;
      last_win_h = a.win->h;
      s_pump_stage = "relayout_window";
      relayout_window();
    }
  }
  s_pump_stage = "anim_tick";
  /* 运行中/等待首字时的轻量动态提示（约 250ms 刷新一次，空闲时 0 开销） */
  {
    static int64_t s_anim_ms = 0;
    static int32_t s_anim_f = 0;
    bool_t active = (a.streaming || a.chat.waiting || s_pi_inst != NULL || a.tr.pending > 0);
    if (active) {
      int64_t t = now_ms();
      if (t - s_anim_ms >= 250) {
        s_anim_ms = t;
        s_anim_f = (s_anim_f + 1) & 3;
        if ((a.streaming || a.chat.waiting) && s_pi_inst == NULL) {
          static const char* kDots[4] = {"● · ·", "· ● ·", "· · ●", "· ● ·"};
          const char* phase = TR("waiting");
          int64_t ref_ms = a.run_started_ms > 0 ? a.run_started_ms : t;
          int32_t ti;
          for (ti = a.tr.n - 1; ti >= 0; ti--) {
            item_t* it = a.tr.v[ti];
            if (it == NULL) continue;
            if (it->type == IT_USER) break;
            if (it->type == IT_TOOL && it->status == ST_RUNNING) {
              phase = TR("running tool");
              if (it->start_ms > 0) ref_ms = it->start_ms;
              break;
            }
            if (it->type == IT_THINKING && !it->settled && it->status == ST_RUNNING) {
              phase = TR("thinking");
              if (it->start_ms > 0) ref_ms = it->start_ms;
              break;
            }
            if (it->type == IT_QUESTION && it->status == ST_RUNNING) {
              phase = TR("waiting for you");
              if (it->start_ms > 0) ref_ms = it->start_ms;
              break;
            }
            if (it->type == IT_ASSISTANT && it->streaming && it->text.len > 0) {
              phase = TR("writing");
              break;
            }
          }
          {
            int64_t el = t - ref_ms;
            char sbuf[128];
            if (el < 0) el = 0;
            tk_snprintf(sbuf, sizeof(sbuf), "%s %s %llds", kDots[s_anim_f], phase,
                        (long long)(el / 1000));
            if (s_state_flash[0] == '\0') set_text_safe(a.lb_state, sbuf);
          }
        }
        chat_tick_live(&(a.chat), a.streaming || a.chat.waiting, a.run_started_ms, s_anim_f);
      }
    }
  }
  if (a.chat_dirty) {
    s_pump_stage = "chat_layout";
    if (a.sv_chat != NULL) chat_set_width(&(a.chat), a.sv_chat->w);
    chat_layout(&(a.chat));
    a.chat_dirty = FALSE;
    /* 内容长高了但偏移没变时不会有 EVT_PAGE_CHANGING，这里补一次滑块；
       顺便把“回到底部”的显隐跟上（追底部时新消息多出来也不算打断阅读） */
    sv_sync_bar(a.sv_chat, a.chat.total_h);
    update_jump_hint();
  }
  /* 缩放攒了一会儿没人再按了，才真去重排（见 scale_apply） */
  if (s_scale_pending && get_time_ms64() >= s_scale_at) {
    s_scale_pending = FALSE;
    scale_apply_now();
  }
  /* 滚到顶且还有更早的消息：自动加载下一页（加载后会把手位置往下推，不会连续触发） */
  if (a.sv_chat != NULL && a.msg_start > 0 && !a.streaming &&
      a.chat.total_h > a.sv_chat->h + 40 && SCROLL_VIEW(a.sv_chat)->yoffset <= 2) {
    load_earlier();
  }
  if (a.sidebar_dirty) {
    s_pump_stage = "sidebar_refresh";
    refresh_sidebar_now();
  }
  s_pump_stage = "idle";
  (void)timer;
  return RET_REPEAT;
}

/* ------------------------------------------------------------ 入口 */

/* ------------------------------------------------------------ 字号缩放 */

/* 以前这里是"把 default.xml 按比例改写成 pis<N> 主题、再 assets_managers_set_theme()"。
 * 别再走那条路：换主题会 clear_all_cache（样式数据被释放、字体还 unload_all），
 * 活着的控件手里的旧样式指针全成野指针，连续缩放必崩。缩放走 style_scale.h。 */


static bool_t is_name_ch(char c) {
  return ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')
             ? TRUE
             : FALSE;
}


static char* scale_dir(void) {
  return app_state_dir();
}

static int32_t scale_percent_read_file(void) {
  char* dir = scale_dir();
  char* f = NULL;
  int32_t pct = 0;
  if (dir == NULL) return 0;
  f = path_join(dir, "scale.txt");
  if (f != NULL) {
    char* text = read_file_all(f, NULL);
    if (text != NULL) {
      if (sscanf(text, "%d", &pct) != 1) pct = 0;
      TKMEM_FREE(text);
    }
    TKMEM_FREE(f);
  }
  TKMEM_FREE(dir);
  return pct;
}

static void scale_percent_write_file(int32_t pct) {
  char* dir = scale_dir();
  char* f = NULL;
  if (dir == NULL) return;
  path_ensure_dir(dir);
  f = path_join(dir, "scale.txt");
  if (f != NULL) {
    char buf[32];
    int32_t n = tk_snprintf(buf, sizeof(buf), "%d\n", pct);
    if (n > 0) write_file_all(f, buf, (size_t)n);
    TKMEM_FREE(f);
  }
  TKMEM_FREE(dir);
}

/* 字号不写死像素：XML 和代码里的字号一律是磅（point），磅→像素由 AWTK 拿下面这个 DPI 换算：
 *   font_scale = (屏幕 DPI ÷ 96) × 用户倍数 × 系统“文本大小”倍数
 * DPI 从系统取（platform_get_window_dpi，不写死 96），用户放大倍数和系统“文本大小”倍数打包进去：
 * 所以 XML 里那套像素字号是固定的，换屏幕 / 按 Ctrl+= / 在系统里调大文本都只改这一个值。
 * PIGUI_FONT_DPI 是给回归测试用的（当成“这台屏的 DPI 是多少”，折算进比例）。 */
static float scale_dpi_override(void) {
  char* v = platform_get_env("PIGUI_FONT_DPI");
  float dpi = 0;
  if (v != NULL) {
    dpi = (float)atof(v);
    TKMEM_FREE(v);
  }
  /* 96 DPI == 1.0 倍：回归脚本用 PIGUI_FONT_DPI=96/144/192 就能把比例定死。 */
  return dpi > 0 ? (dpi / 96.0f) : 0.0f;
}

/* 系统“文本大小”（Win：设置→辅助功能→让文本更大，注册表 TextScaleFactor）。
 * 显示缩放（DPI）早就跟着走了，这条是另一个滑杆，GetDpiForWindow 里看不出来。
 * PIGUI_TEXT_SCALE=1.25 强制指定；PIGUI_NO_TEXT_SCALE=1 完全不跟（回归测试用固定值）。 */
static float text_scale_get(void) {
  float v = 0;
  char* e = platform_get_env("PIGUI_TEXT_SCALE");
  if (e != NULL) {
    v = (float)atof(e);
    TKMEM_FREE(e);
  }
  if (v > 0) return v;
  if (platform_env_get_bool("PIGUI_NO_TEXT_SCALE")) return 1.0f;
  v = platform_get_text_scale();
  return v < 1.0f ? 1.0f : v;
}

/* 字号不写死当前屏像素：比例 = 当前屏 DPI × 用户倍数 × 系统文本倍数。
 * 同一个值既驱动布局 SC()，也交给 AWTK 的 font_scale，字和框才不会对不上。跳屏后重算。 */
static void scale_compute(void) {
  float ov = scale_dpi_override();
  s_dpi = (ov > 0.0f) ? ov : (a.win != NULL ? platform_get_window_dpi_scale() : platform_get_dpi_scale());
  if (s_dpi < 0.5f) s_dpi = 1.0f;
  s_text_scale = text_scale_get();
  s_scale = s_dpi * s_user_zoom * s_text_scale;
  if (s_scale < 0.5f) s_scale = 0.5f;
  if (s_scale > 2.5f) s_scale = 2.5f; /* 再大布局就摆不下了 */
  /* 字号缩放只有这一个口子（AWTK 原生 font_scale）：canvas_set_font 里
   * 像素 = round(基准像素 × font_scale)，控件里的字号一律不自己改。 */
  system_info_set_font_scale(system_info(), s_scale);
}

static void scale_init(void) {
  float s = 0;
  char* v = platform_get_env("PIGUI_SCALE");
  if (v != NULL) {
    s = (float)atof(v);
    TKMEM_FREE(v);
  }
  if (s <= 0) {
    int32_t pct = scale_percent_read_file();
    if (pct >= 50 && pct <= 400) s = pct / 100.0f;
  }
  if (s <= 0) s = 1.0f; /* 用户默认倍数：主题里的字号就是调好的，屏幕比例另算 */
  s_user_zoom = s;
  scale_compute();
  log_debug("piGui: DPI=%.2f 用户倍数=%.2f 系统文本倍数=%.2f 比例=%.2f font_scale=%.2f（%d像素→%d像素）\n",
            s_dpi, s_user_zoom, s_text_scale, s_scale, system_info()->font_scale,
            (int32_t)TK_DEFAULT_FONT_SIZE,
            (int32_t)(system_info()->font_scale * (float_t)TK_DEFAULT_FONT_SIZE + 0.5f));
}

/* 对话框是运行时才建的（开机那次扫不到）：字号按当前比例盖，几何尺寸也一起放大。
 * XML 里的相对写法（w="-48"、h="-104"、x="m"）在开窗时已经按设计尺寸算成像素了，
 * 而这些写法对尺寸是线性的，所以整体乘比例 == 按缩放后的设计尺寸重算一遍，结果一致。 */
/* 弹窗里某个控件的 x/y/w/h 由代码说了算：改完把 XML 那套布局参数标成「n」（= 未定义），
 * 不然下一次 relayout 又按 XML 里写死的数字排回去，控件会跳回（甚至跳出）窗口外。
 * 「未定义」时 AWTK 就保持现在的值，而且不会再往哪个基准上叠偏移，重复排也不漂。 */
static void dlg_pin(widget_t* w, int32_t x, int32_t y, int32_t cw, int32_t ch) {
  if (w == NULL) return;
  widget_move_resize(w, x, y, cw, ch);
  if (w->self_layout != NULL) widget_set_self_layout_params(w, "n", "n", "n", "n");
}

typedef struct _dlg_geom_scale {
  widget_t* root;
  float k;
} dlg_geom_scale_t;

static ret_t dlg_scale_geom_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  const dlg_geom_scale_t* g = (const dlg_geom_scale_t*)ctx;
  if (w == NULL || g == NULL || w == g->root) return RET_OK; /* 根窗口单独放大，别放大两遍 */
  w->x = (int32_t)((float)w->x * g->k + 0.5f);
  w->y = (int32_t)((float)w->y * g->k + 0.5f);
  w->w = (int32_t)((float)w->w * g->k + 0.5f);
  w->h = (int32_t)((float)w->h * g->k + 0.5f);
  if (w->self_layout != NULL) widget_set_self_layout_params(w, "n", "n", "n", "n");
  return RET_OK;
}

static ret_t pos_visit(void* ctx, const void* data);
static ret_t pos_dlg_timer(const timer_info_t* timer);
#ifdef PIGUI_ENABLE_TEST_HOOKS
static ret_t lang_pick_test_timer(const timer_info_t* timer);
#endif

/* 弹窗里的部件按名字重排一遍。
 * XML 里那些坐标是写死的（按钮在右下角某个像素上），语言一变文案变长、字号一放大、
 * 屏幕一小，「关闭 / 确定」就跑到窗口外面去了（实测：关于框、删会话的框都这样）。
 * 规则很简单：lb_title 顶上一条，btn_ok / btn_cancel 排在右下角一排，
 * 剩下的（正文 lb_msg、lb_info、输入 ed_value、列表 options、过滤框 filter）填满中间，
 * 其中 mledit / scroll_view 是“能拉长”的那几个，别的按自己原来的高度。 */
static bool_t dlg_is_grow(const widget_t* w) {
  const char* t = (w != NULL && w->vt != NULL) ? w->vt->type : NULL;
  if (t == NULL) return FALSE;
  return (tk_str_eq(t, WIDGET_TYPE_MLEDIT) || tk_str_eq(t, WIDGET_TYPE_SCROLL_VIEW)) ? TRUE
                                                                                    : FALSE;
}

typedef struct _dlg_parts {
  widget_t* owner;
  widget_t* title;
  widget_t* btns[3];
  int32_t nbtn;
  widget_t* mid[6];
  int32_t nmid;
} dlg_parts_t;

static ret_t dlg_part_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  dlg_parts_t* p = (dlg_parts_t*)ctx;
  if (w == NULL || p == NULL || w->parent != p->owner) return RET_OK; /* 只看直系子控件 */
  if (!w->visible || w->name == NULL) return RET_OK;
  if (tk_str_eq(w->name, "lb_title")) {
    p->title = w;
  } else if (tk_str_eq(w->name, "btn_ok") || tk_str_eq(w->name, "btn_cancel") ||
             tk_str_eq(w->name, "btn_yes")) {
    if (p->nbtn < 3) p->btns[p->nbtn++] = w;
  } else if (tk_str_eq(w->name, "scroll_bar")) {
    return RET_OK; /* 滚动条跟着 scroll_view 走，不单独排 */
  } else {
    if (p->nmid < 6) p->mid[p->nmid++] = w;
  }
  return RET_OK;
}

static void dlg_fit(widget_t* dlg) {
  int32_t k = 0;
  int32_t pad = SC(20);
  int32_t gap = SC(10);
  int32_t btn_h = SC(38);
  int32_t btn_w = SC(112);
  int32_t top = pad;
  int32_t bottom = 0;
  int32_t row_y = 0;
  int32_t x = 0;
  int32_t avail = 0;
  int32_t fixed = 0;
  int32_t ngrow = 0;
  int32_t gh = 0;
  int32_t yy = 0;
  dlg_parts_t parts;

  if (dlg == NULL) return;
  memset(&parts, 0, sizeof(parts));
  parts.owner = dlg;

  /* 1) 窗口本身先收进父窗口（弹窗的父是窗口管理器，也就是屏幕）里。
        尺寸走布局参数写进去：只改字段会被 XML 里的值打回去。 */
  if (dlg->parent != NULL) {
    int32_t pw = dlg->parent->w;
    int32_t ph = dlg->parent->h;
    char wb[24], hb[24];
    if (pw > SC(40) && dlg->w > pw - SC(24)) dlg->w = tk_max(SC(260), pw - SC(24));
    if (ph > SC(40) && dlg->h > ph - SC(24)) dlg->h = tk_max(SC(150), ph - SC(24));
    tk_snprintf(wb, sizeof(wb), "%d", (int)dlg->w);
    tk_snprintf(hb, sizeof(hb), "%d", (int)dlg->h);
    widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
  }

  /* 2) 分部件（按名字认） */
  widget_foreach(dlg, dlg_part_visit, &parts);

  /* 3) 标题 */
  if (parts.title != NULL) {
    int32_t th = tk_max(SC(26), parts.title->h);
    dlg_pin(parts.title, pad, pad, tk_max(SC(60), dlg->w - 2 * pad), th);
    top = parts.title->y + th + gap;
  }

  /* 4) 按钮：确定在最右，其它按钮往左排 */
  if (parts.nbtn > 0) {
    row_y = tk_max(top, dlg->h - pad - btn_h);
    x = dlg->w - pad - btn_w;
    for (k = 0; k < parts.nbtn; k++) {
      if (!parts.btns[k]->visible) continue; /* 藏起来的按钮不报名位 */
      if (!tk_str_eq(parts.btns[k]->name, "btn_ok")) continue;
      dlg_pin(parts.btns[k], x, row_y, btn_w, btn_h);
      x -= (btn_w + gap);
    }
    for (k = 0; k < parts.nbtn; k++) {
      if (!parts.btns[k]->visible) continue;
      if (tk_str_eq(parts.btns[k]->name, "btn_ok")) continue;
      dlg_pin(parts.btns[k], x, row_y, btn_w, btn_h);
      x -= (btn_w + gap);
    }
    bottom = row_y - gap;
  } else {
    bottom = dlg->h - pad;
  }

  /* 5) 中间那几块填满「标题下面 ~ 按钮上面」 */
  avail = bottom - top;
  for (k = 0; k < parts.nmid; k++) {
    if (dlg_is_grow(parts.mid[k])) ngrow++;
    else fixed += parts.mid[k]->h + gap;
  }
  gh = ngrow > 0 ? (avail - fixed) / ngrow : 0;
  if (gh < SC(28)) gh = SC(28);
  yy = top;
  for (k = 0; k < parts.nmid; k++) {
    int32_t h = dlg_is_grow(parts.mid[k]) ? gh : parts.mid[k]->h;
    if (h < SC(20)) h = SC(20);
    dlg_pin(parts.mid[k], pad, yy, tk_max(SC(60), dlg->w - 2 * pad), h);
    if (tk_str_eq(parts.mid[k]->vt->type, WIDGET_TYPE_SCROLL_VIEW)) {
      relayout_scroll_bar(parts.mid[k]);
    }
    yy += h + gap;
  }
  widget_invalidate_force(dlg, NULL);
}

static widget_t* open_dialog_ex(const char* name, bool_t auto_fit) {
  widget_t* dlg;
  marquee_stop();
  dlg = window_open(name);
  if (dlg != NULL) {
    i18n_apply_tree(dlg); /* XML 里的英文 key -> 当前语言 */
    {
      /* dlg_confirm 现在有三个按钮位（取消 / 只停止 / 挪到回收），
         「只停止」只有 M02（批量删）用得上，别的确认框默认藏起来且设为不敏感
         （AWTK 命中测试不会跳过仅 visible=FALSE 的控件，会挡住底下的 btn_cancel）。 */
      widget_t* bs = widget_lookup(dlg, "btn_stop", TRUE);
      if (bs != NULL) {
        widget_set_visible(bs, FALSE);
        widget_set_sensitive(bs, FALSE);
      }
    }
    style_scale_apply_tree(dlg);
    if (s_scale > 0.01f && s_scale != 1.0f) {
      dlg_geom_scale_t g;
      g.root = dlg;
      g.k = s_scale;
      widget_foreach(dlg, dlg_scale_geom_visit, &g);
      {
        int32_t dw = (int32_t)((float)dlg->w * s_scale + 0.5f);
        int32_t dh = (int32_t)((float)dlg->h * s_scale + 0.5f);
        char wb[24], hb[24];
        tk_snprintf(wb, sizeof(wb), "%d", dw);
        tk_snprintf(hb, sizeof(hb), "%d", dh);
        /* 窗口自己的尺寸也得写进布局参数：只改 w/h 字段的话，
           下一次 relayout 会按 XML 里那个 680x600 打回去，里面多出来的部分就掉到窗口外 */
        widget_set_self_layout_params(dlg, NULL, NULL, wb, hb);
        dlg->w = dw;
        dlg->h = dh;
      }
    }
    if (auto_fit) dlg_fit(dlg); /* 按钮按窗口大小重排（不重排就会掉到窗口外面） */
    widget_invalidate_force(dlg, NULL);
    /* 开发用：PIGUI_POS=1 也把弹窗的位上打一遍（真鼠标测需等布局算完） */
    if (platform_env_get_bool("PIGUI_POS")) widget_add_timer(dlg, pos_dlg_timer, 80);
  }
  return dlg;
}

static widget_t* open_dialog(const char* name) {
  return open_dialog_ex(name, TRUE);
}

/* 看图器自己排版，不走 dlg_fit */
static widget_t* open_dialog_no_fit(const char* name) {
  return open_dialog_ex(name, FALSE);
}

static void image_viewer_report_error(const char* path) {
  add_system_item_f(TR("Cannot open image: %s"), path);
}

static const image_viewer_host_t s_image_viewer_host = {
    open_dialog_no_fit,
    dlg_pin,
    set_text_safe,
    image_viewer_report_error,
    app_scale
};

/* 重算尺标 + 改字号 + 重绘现有界面（不用重启）。
 * 千万别换主题：assets_manager_set_theme() 会 clear_all_cache（样式数据被释放、
 * font_manager 还 unload_all 把回退链摘掉），活着控件手里的旧样式指针全成野指针，
 * 实测连续缩放二十来次必崩。这里只往控件身上覆盖字号（见 style_scale.h）。 */
/* 缩放一挡到底卡在哪：分两段量——重排（销毁重建全部消息行）和重绘（新字号的字模光栅）。
 * 窗口自己的 EVT_AFTER_PAINT 在子控件都画完之后发，所以重绘那段量的是真的“界面不能动”。 */
static int64_t s_zoom_paint_from = 0;
static int64_t s_zoom_t_end = 0;
static bool_t s_zoom_paint_wait = FALSE;

static ret_t on_win_after_paint(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (s_zoom_paint_wait) {
    int64_t t = now_ms();
    s_zoom_paint_wait = FALSE;
    log_debug("piGui: 缩放耗时：重排=%lldms 重绘=%lldms\n", (long long)(s_zoom_t_end - s_zoom_paint_from),
              (long long)(t - s_zoom_t_end));
  }
  return RET_OK;
}

static void scale_apply_now(void) {
  static bool_t s_in_apply = FALSE;
  widget_t* sv = a.sv_chat;
  int32_t old_total = a.chat.total_h;
  int32_t old_off = sv != NULL ? (int32_t)SCROLL_VIEW(sv)->yoffset : 0;
  const bool_t zdbg = platform_env_get_bool("PIGUI_DEBUG");
  int64_t t0 = now_ms(), t1 = t0, t2 = t0, t3 = t0;
  bool_t old_follow = a.chat.follow;

  if (s_in_apply) return; /* 快捷键和 DPI 轮询可能碰一起，不可重入 */
  s_in_apply = TRUE;

  if (a.win == NULL) {
    style_scale_set(s_scale);
    s_in_apply = FALSE;
    return;
  }
  style_scale_set(s_scale);
  if (a.win != NULL) style_scale_dump(a.win);
  if (zdbg) {
    log_debug("piGui: 缩放生效 比例=%.2f font_scale=%.2f（%d像素→%d像素）\n", s_scale,
              system_info()->font_scale, (int32_t)TK_DEFAULT_FONT_SIZE,
              (int32_t)(system_info()->font_scale * (float_t)TK_DEFAULT_FONT_SIZE + 0.5f));
  }
  if (sv != NULL) chat_destroy_rows(sv);
  chat_set_scale(s_scale);
  if (a.sv_chat != NULL) chat_set_width(&(a.chat), a.sv_chat->w);
  chat_rebuild(&(a.chat));
  t1 = now_ms();
  /* 保持原来的阅读位置（按比例），不要一律跳到底 */
  if (old_follow) {
    /* 缩放前就在底部：直接贴回底部。按比例换算在取整误差下往往不等于
       new_total - sv->h，会把跟底意外断开。 */
    chat_scroll_to_bottom(&(a.chat));
    a.chat.follow = TRUE;
    update_jump_hint();
  } else {
    if (sv != NULL && old_total > 0 && a.chat.total_h > 0) {
      int32_t off = (int32_t)(((int64_t)old_off * a.chat.total_h) / old_total);
      scroll_view_set_offset(sv, 0, off);
    }
    a.chat.follow = FALSE; /* chat_rebuild 中间一律跳到底过（chat.c），在读历史得还回去 */
    update_jump_hint();
  }
  refresh_sidebar_now();
  relayout_window();
  update_side_foot();
  update_header();
  t2 = now_ms();
  /* 动态建的控件已经按新比例盖过了，这里把静态控件（按钮、输入框、标题…）也盖一遍 */
  style_scale_apply_tree(a.win);
  if (a.win != NULL) style_scale_dump(a.win);
  widget_invalidate_force(a.win, NULL);
  t3 = now_ms();
  if (zdbg) {
    /* 重建聊天行（Markdown 重新排版 + 建控件）几乎都是大头；字模光栅在下一步的重绘里 */
    log_debug("piGui: 缩放阶段：重建聊天行=%lldms 侧栅+排版=%lldms 样式=%lldms 小计=%lldms\n",
              (long long)(t1 - t0), (long long)(t2 - t1), (long long)(t3 - t2),
              (long long)(t3 - t0));
    s_zoom_paint_from = t0;
    s_zoom_t_end = t3;
    s_zoom_paint_wait = TRUE;
  }
  {
    static int32_t s_n = 0;
    char tag[40];
    s_n++;
    tk_snprintf(tag, sizeof(tag), "第%d次缩放后", s_n);
    platform_mem_probe(tag); /* PIGUI_MEM=1：看不停缩放是不是一路涨 */
  }
  s_in_apply = FALSE;
}

/* 重活（销毁重建全部消息行）不在按键栈里干：记个待办，泵里等手停了再做。
 * 连按 Ctrl+= 时只重排一次，不然每按一次都要把几百行重新排一遍，手都点不动。 */
static void scale_apply(void) {
  if (a.win == NULL) {
    style_scale_set(s_scale);
    return;
  }
  style_scale_set(s_scale);
  chat_set_scale(s_scale);
  s_scale_pending = TRUE;
  s_scale_at = get_time_ms64() + 150;
}

/* 刚开窗时样式还没解析，读回来的字号是 0（原始值就记不上，那些控件永远不会缩放）。
 * 画过一遍之后再扫一次树补上，一次就够。 */
static ret_t scale_fixup_timer(const timer_info_t* timer) {
  (void)timer;
  if (a.win != NULL) {
    style_scale_apply_tree(a.win);
    if (a.sv_chat != NULL) style_scale_apply_tree(a.sv_chat);
    if (a.sv_sessions != NULL) style_scale_apply_tree(a.sv_sessions);
    widget_invalidate_force(a.win, NULL);
  }
  return RET_REMOVE;
}

static void scale_zoom(float delta) {
  int32_t pct;
  if (delta == 0) return;
  s_user_zoom = s_user_zoom + delta;
  if (s_user_zoom < 0.6f) s_user_zoom = 0.6f;
  if (s_user_zoom > 2.0f) s_user_zoom = 2.0f;
  scale_compute();
  pct = (int32_t)(s_user_zoom * 100.0f + 0.5f);
  scale_percent_write_file(pct);
  scale_apply();
  add_system_item_f(TR("Font size %d%% (screen DPI %d%%)"), pct, (int32_t)(s_dpi * 100.0f + 0.5f));
}

static void scale_reset(void) {
  int32_t pct;
  s_user_zoom = 1.0f;
  scale_compute();
  pct = (int32_t)(s_user_zoom * 100.0f + 0.5f);
  scale_percent_write_file(pct);
  scale_apply();
  add_system_item_f(TR("Font size reset: %d%% (screen DPI %d%%)"), pct, (int32_t)(s_dpi * 100.0f + 0.5f));
}

/* 跳屏 / 改系统缩放：DPI 变了就重算比例并重绘；重新最大化让客户区适配新屏 */
static ret_t dpi_timer(const timer_info_t* info) {
  float d = a.win != NULL ? platform_get_window_dpi_scale() : 0;
  (void)info;
  if (d > 0.5f && (d - s_dpi > 0.01f || s_dpi - d > 0.01f)) {
    log_debug("piGui: 屏幕 DPI 变 %.2f -> %.2f\n", s_dpi, d);
    scale_compute();
    scale_apply();
    platform_maximize_window();
  }
  return RET_REPEAT;
}

/* 把缩放后的主题写到 res/assets/pis<N>/raw/styles/default.xml，并切到该主题 */



#ifdef PIGUI_ENABLE_TEST_HOOKS
/* ==================== 以下全部是开发用自动点击/自动删除测试钩子 ==========
 * 只在 -DPIGUI_TEST_HOOKS=ON 的开发者构建里编译；发布版不带（PIGUI_DELTEST
 * 会跳过确认框直接删会话，绝不能随发布二进制分发）。 */

/* 开发用：PIGUI_SEND2=文本 + PIGUI_SEND2_MS=毫秒：隔一会儿再发一条，
 * 用来验证「上一轮还在跑时提交 → 排队，不打断」 */
static char* s_pending_send2 = NULL;

static ret_t send2_timer(const timer_info_t* timer) {
  (void)timer;
  if (s_pending_send2 != NULL && a.input != NULL) {
    widget_set_text_utf8(a.input, s_pending_send2);
    log_debug("piGui: 测试：第二条提交（正在跑=%d）\n", (int)a.streaming);
    on_send_click(NULL, NULL);
    TKMEM_FREE(s_pending_send2);
    s_pending_send2 = NULL;
  }
  return RET_REMOVE;
}

/* 开发用：PIGUI_CLICK=N 自动“点击”侧栏第 N 个会话行，验证打开历史会话链路 */
static int32_t s_test_click = -1;

static ret_t click_test_cb(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  int32_t* idx = (int32_t*)ctx;
  (void)w;
  if (w->name != NULL && tk_str_eq(w->name, "srow")) {
    if (*idx <= 0) {
      /* 呯真点击：向行控件发按下/抬起，list_item 会在“按下且未拖动”时发 EVT_CLICK */
      pointer_event_t pe;
      log_debug("piGui: 测试点击 srow\n");
      pointer_event_init(&pe, EVT_POINTER_DOWN, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      pointer_event_init(&pe, EVT_POINTER_UP, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      return RET_STOP;
    }
    {
      widget_t* lb = widget_lookup(w, "label", FALSE);
      char txt[96] = {0};
      if (lb != NULL) widget_get_text_utf8(lb, txt, sizeof(txt));
      /* 行里那颗标题控件没起名，widget_lookup("label") 认不到；直接看行身上的 spath */
      log_debug("piGui: 测试跳过第 %d 行 srow：%s | %s\n", *idx, txt,
                widget_get_prop_str(w, "spath", "?"));
    }
    (*idx)--;
  }
  return RET_OK;
}

static ret_t about_test_timer(const timer_info_t* timer) {
  (void)timer;
  on_btn_about(NULL, NULL);
  return RET_REMOVE;
}

/* 开发用：PIGUI_SELTEST=会话路径子串。复现用户报的那个：“会话列表很长，多选勾一条，
 * 列表刷新一下还跳回开头”。做法：先把侧栏滚到中间，记下 yoff，再对目标行发一发点击
 * （走 on_session_row_click -> sel_toggle -> sel_refresh 这条真路），最后把前后 yoff 打出来。 */
/* 开发用：PIGUI_JUMPTEST=1 给“回到底部”那颗发一发点击，验证它真接上了。 */
static ret_t jump_test_timer(const timer_info_t* timer) {
  (void)timer;
  if (s_lbJump != NULL) {
    pointer_event_t pe;
    widget_set_visible(s_lbJump, TRUE);
    log_debug("piGui: 测试点“回到底部” visible=%d sensitive=%d clickable=%d\n",
              s_lbJump->visible, s_lbJump->sensitive, s_lbJump->enable);
    pointer_event_init(&pe, EVT_POINTER_DOWN, s_lbJump, s_lbJump->w / 2, s_lbJump->h / 2);
    pe.e.size = sizeof(pointer_event_t);
    widget_dispatch(s_lbJump, &pe.e);
    pointer_event_init(&pe, EVT_POINTER_UP, s_lbJump, s_lbJump->w / 2, s_lbJump->h / 2);
    pe.e.size = sizeof(pointer_event_t);
    widget_dispatch(s_lbJump, &pe.e);
  }
  return RET_REMOVE;
}

/* 开发用：PIGUI_DELTEST=路径子串。把 catalog 里路径含这个子串的会话全勾上，然后直接
 * do_delete（跳过确认框），用来测“删一批 → 列表要更新 → 再点剩下的行不能崩”。
 * 只在测试用的一次性会话目录上跑，别在真会话上用。 */
static ret_t del_test_timer(const timer_info_t* timer) {
  char* needle = platform_get_env("PIGUI_DELTEST");
  int32_t i, j, n = 0;
  (void)timer;
  if (needle == NULL) return RET_REMOVE;
  sel_clear();
  s_sel_mode = TRUE;
  for (i = 0; i < a.catalog.n; i++) {
    project_t* pj = a.catalog.v[i];
    if (pj == NULL) continue;
    for (j = 0; j < pj->n; j++) {
      session_info_t* sess = pj->items[j];
      if (sess != NULL && sess->path != NULL && strstr(sess->path, needle) != NULL && n < MAX_SEL) {
        s_sel[n++] = xstrdup(sess->path);
        s_sel_n = n;
      }
    }
  }
  log_debug("piGui: 删除测试：勾了 %d 个（关键字=%s）\n", (int)n, needle);
  if (n > 0) do_delete(s_sel, n);
  log_debug("piGui: 删除测试：catalog 现在 %d 个项目 / %d 个会话\n", (int)a.catalog.n,
            (int)a.catalog.total);
  TKMEM_FREE(needle);
  return RET_REMOVE;
}

static ret_t sel_test_visit(void* ctx, const void* data) {
  widget_t* w = WIDGET(data);
  const char* needle = (const char*)ctx;
  if (w->name != NULL && tk_str_eq(w->name, "srow")) {
    const char* sp = widget_get_prop_str(w, "spath", NULL);
    if (sp != NULL && strstr(sp, needle) != NULL) {
      pointer_event_t pe;
      log_debug("piGui: 多选测试：点行 %s y=%d\n", sp, w->y);
      pointer_event_init(&pe, EVT_POINTER_DOWN, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      pointer_event_init(&pe, EVT_POINTER_UP, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      return RET_STOP;
    }
  }
  return RET_OK;
}

static ret_t sel_test_timer(const timer_info_t* timer) {
  widget_t* sv = a.sv_sessions;
  char* needle = platform_get_env("PIGUI_SELTEST");
  int32_t before = 0;
  int32_t after = 0;
  (void)timer;
  if (needle == NULL) return RET_REMOVE;
  if (sv == NULL) {
    TKMEM_FREE(needle); /* env_get 返新串，早退也要释放 */
    return RET_REMOVE;
  }
  s_sel_mode = TRUE; /* 多选模式里点行 = 勾选，不是打开会话 */
  scroll_view_set_offset(sv, 0, 400);
  before = (int32_t)SCROLL_VIEW(sv)->yoffset;
  widget_foreach(sv, sel_test_visit, (void*)needle);
  after = (int32_t)SCROLL_VIEW(sv)->yoffset;
  log_debug("piGui: 多选测试 yoff %d -> %d（虚拟高=%d 勾了=%d）\n", before, after,
            (int32_t)SCROLL_VIEW(sv)->virtual_h, (int)s_sel_n);
  TKMEM_FREE(needle);
  return RET_REMOVE;
}

/* 开发用：PIGUI_CLICK_TEXT=子串（默认 13 秒后）按标题点会话行
 * （验证"点回正在后台跑的会话 = 接回它自己的进程"） */
static char s_test_click_text[128] = {0};

static ret_t click_text_visit(void* ctx, const void* data) {
  widget_t* w = WIDGET(data);
  const char* needle = (const char*)ctx;
  if (w->name != NULL && tk_str_eq(w->name, "srow")) {
    widget_t* lb = widget_get_child(w, 0);
    char txt[256] = {0};
    const char* sp = widget_get_prop_str(w, "spath", NULL);
    if (lb != NULL) widget_get_text_utf8(lb, txt, sizeof(txt));
    if (platform_env_get_bool("PIGUI_ROWS"))
      log_debug("piGui: 测试找标题：孩子=%s 文本=[%s] 路径=%s\n", lb == NULL ? "(无)" : lb->name, txt,
                sp == NULL ? "?" : sp);
    /* 也按会话文件路径匹：环境变量递中文会被系统码页弄乱（PowerShell/GBK），
       测试脚本拿 ASCII 路径子串（如 2026-12-07T12-05）点行更靠谱。 */
    if (sp != NULL && strstr(sp, needle) != NULL) {
      pointer_event_t pe;
      log_debug("piGui: 测试按路径点击：%s\n", sp);
      pointer_event_init(&pe, EVT_POINTER_DOWN, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      pointer_event_init(&pe, EVT_POINTER_UP, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      return RET_STOP;
    }
    if (txt[0] != '\0' && strstr(txt, needle) != NULL) {
      pointer_event_t pe;
      log_debug("piGui: 测试按标题点击：%s\n", txt);
      pointer_event_init(&pe, EVT_POINTER_DOWN, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      pointer_event_init(&pe, EVT_POINTER_UP, w, 10, w->h / 2);
      pe.e.size = sizeof(pointer_event_t);
      widget_dispatch(w, &pe.e);
      return RET_STOP;
    }
  }
  return RET_OK;
}

static int32_t s_test_click_b = -1; /* PIGUI_CLICK2 用（第二个点击） */

static ret_t click2_test_timer(const timer_info_t* timer) {
  if (a.sv_sessions != NULL && (s_test_click_b >= 0 || s_test_click_text[0] != '\0')) {
    if (s_test_click_text[0] != '\0') {
      widget_foreach(a.sv_sessions, click_text_visit, s_test_click_text);
      s_test_click_text[0] = '\0';
    } else {
      int32_t idx = s_test_click_b;
      log_debug("piGui: 测试第二次点击 idx=%d\n", idx);
      widget_foreach(a.sv_sessions, click_test_cb, &idx);
      s_test_click_b = -1;
    }
  }
  (void)timer;
  return RET_REMOVE;
}

/* 开发用：PIGUI_CLICK_MANY=2,3,5,7,9 每 4 秒按编号点一个会话行（压进程池） */
static int32_t s_many[16];
static int32_t s_many_n = 0;
static int32_t s_many_i = 0;

static ret_t click_many_timer(const timer_info_t* timer) {
  if (s_many_i < s_many_n && a.sv_sessions != NULL) {
    int32_t idx = s_many[s_many_i++];
    log_debug("piGui: 测试连点 %d/%d idx=%d\n", s_many_i, s_many_n, idx);
    widget_foreach(a.sv_sessions, click_test_cb, &idx);
    return RET_REPEAT;
  }
  log_debug("piGui: 连点结束，活着的进程数=%d\n", (int)worker_alive_count());
  fflush(stdout);
  (void)timer;
  return RET_REMOVE;
}

static ret_t click_test_timer(const timer_info_t* timer) {
  if (s_test_click >= 0 && a.sv_sessions != NULL) {
    int32_t idx = s_test_click;
    widget_foreach(a.sv_sessions, click_test_cb, &idx);
    s_test_click = -1;
  }
  (void)timer;
  return RET_REMOVE;
}

/* 开发用：PIGUI_CLICK_PLUS=N 或 "0,1,0"：隔 PIGUI_CLICK_PLUS_MS（默认 2.5s）点一个项目行右边的「+」
 * （从窗口层发按下/抬起，走完整命中测试：子按钮拿到事件、list_item 不会顺手折叠） */
static int32_t s_plus[16];
static int32_t s_plus_n = 0;
static int32_t s_plus_i = 0;

static ret_t click_plus_visit(void* ctx, const void* data) {
  widget_t* w = WIDGET(data);
  int32_t* idx = (int32_t*)ctx;
  if (w->name != NULL && tk_str_eq(w->name, "pnew")) {
    if (*idx <= 0) {
      widget_t* row = w->parent;
      widget_t* root = a.win;
      if (row != NULL && root != NULL) {
        pointer_event_t pe;
        point_t p = {w->w / 2, w->h / 2};
        widget_to_global(w, &p); /* 指针事件的坐标在顶层（窗口）空间 */
        log_debug("piGui: 测试点项目行「+」 x=%d y=%d\n", p.x, p.y);
        pointer_event_init(&pe, EVT_POINTER_DOWN, root, p.x, p.y);
        pe.pressed = TRUE;
        widget_on_pointer_down(root, &pe);
        pointer_event_init(&pe, EVT_POINTER_UP, root, p.x, p.y);
        pe.pressed = TRUE;
        widget_on_pointer_up(root, &pe);
      }
      return RET_STOP;
    }
    (*idx)--;
  }
  return RET_OK;
}

static ret_t click_plus_test_timer(const timer_info_t* timer) {
  if (s_plus_i < s_plus_n && a.sv_sessions != NULL) {
    int32_t idx = s_plus[s_plus_i++];
    log_debug("piGui: 测试点「+」 %d/%d idx=%d 活进程=%d\n", s_plus_i, s_plus_n, idx,
              (int)worker_alive_count());
    widget_foreach(a.sv_sessions, click_plus_visit, &idx);
    return RET_REPEAT;
  }
  (void)timer;
  return RET_REMOVE;
}

/* 开发用：PIGUI_PICK=1 自动按「打开」（弹选文件夹框）。原生模态框会停住主循环，
 * 所以只能外部（SendKeys / 鼠标）把它关掉，适合同时截图看框子。 */
static ret_t pick_test_timer(const timer_info_t* timer) {
  (void)timer;
  log_debug("piGui: 测试：弹选文件夹框\n");
  on_btn_folder(NULL, NULL);
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (send2/click/del/sel/pick 一族自动钩子) */

/* （PIGUI_POS 控件树打印不是自动操作，不隔离） */

/* 开发用：PIGUI_POS=1 打控件树（名字/类型/中心坐标），坐标就是 --clickwin 能用的那种。
 * 用真鼠标测的时候不用猜位置（侧栏行是动态建的，只能这样拿）。 */
/* 文案也带上（测的时候要靠文案认出是哪一行 —— 侧栏行、菜单项都没有名字）；
 * 只截前 60 字节，并且别把一个 UTF-8 字符切一半。 */
static void pos_text(widget_t* w, char* out, size_t size) {
  char raw[256];
  size_t i, n;
  out[0] = '\0';
  if (w == NULL) return;
  raw[0] = '\0';
  widget_get_text_utf8(w, raw, sizeof(raw));
  n = strlen(raw);
  if (n == 0) return;
  if (n > 60) {
    n = 60;
    while (n > 0 && ((unsigned char)raw[n - 1] & 0xC0) == 0x80) n--; /* 砍掉断开的续字节 */
    if (n > 0 && (unsigned char)raw[n - 1] >= 0xC0) n--;             /* 还有半个头字节也砍掉 */
  }
  for (i = 0; i < n && i + 1 < size; i++) out[i] = (raw[i] == '\n' || raw[i] == '\r') ? ' ' : raw[i];
  out[i] = '\0';
}

static ret_t pos_visit(void* ctx, const void* data) {
  widget_t* w = (widget_t*)data;
  point_t p;
  char txt[80];
  (void)ctx;
  if (w == NULL || !w->visible) return RET_OK;
  p.x = w->w / 2;
  p.y = w->h / 2;
  widget_to_global(w, &p);
  pos_text(w, txt, sizeof(txt));
  log_debug("piGui: 位置 %s type=%s 中心=%d,%d 尺=%dx%d 可见=%d%s%s\n", w->name == NULL ? "?" : w->name,
            (w->vt != NULL && w->vt->type != NULL) ? w->vt->type : "?", p.x, p.y, w->w, w->h,
            (int)w->visible, txt[0] == '\0' ? "" : " text=", txt);
  return RET_OK;
}

static ret_t pos_test_timer(const timer_info_t* timer) {
  (void)timer;
  if (a.win != NULL) {
    log_debug("piGui: 测试：打控件树位置\n");
    widget_foreach(a.win, pos_visit, NULL);
  }
  /* PIGUI_POSLOOP=1 就一直打（两秒一遍）：界面上多了/挪了东西（多选那条、右键菜单）
     也能拿到新坐标，测的时候不用猜。 */
  return platform_env_get_bool("PIGUI_POSLOOP") ? RET_REPEAT : RET_REMOVE;
}

/* 开发用：弹窗也打一遍位（--clickwin 可以直接拿这些坐标点） */
static ret_t pos_dlg_timer(const timer_info_t* timer) {
  widget_t* dlg = timer == NULL ? NULL : (widget_t*)timer->ctx;
  if (dlg != NULL) {
    log_debug("piGui: 测试：打弹窗控件树位置 %s\n", dlg->name == NULL ? "?" : dlg->name);
    widget_foreach(dlg, pos_visit, NULL);
  }
  return RET_REMOVE;
}

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_LANG_PICK=xx 几秒后换成那门语言（走与点列表项同一条路，不存盘） */
static ret_t lang_pick_test_timer(const timer_info_t* timer) {
  char* code = platform_get_env("PIGUI_LANG_PICK");
  (void)timer;
  if (code == NULL || code[0] == '\0') return RET_REMOVE;
  log_debug("piGui: 测试：换语言 %s\n", code);
  if (i18n_set_lang(code)) {
    i18n_refresh_ui();
  } else {
    log_warn("piGui: 测试：换语言 %s 没换成\n", code);
  }
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (lang_pick) */

static void app_mark_chat_dirty_hook(void) {
  mark_chat_dirty();
}

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_TOP=1 几秒后把聊天区滚到顶，验证“自动加载更早消息” */
static ret_t scroll_top_test_timer(const timer_info_t* timer) {
  if (a.sv_chat != NULL) {
    log_debug("piGui: 测试：滚到顶\n");
    scroll_view_set_offset(a.sv_chat, 0, 0);
    a.chat.follow = FALSE; /* 真实滚轮滚动会走 EVT_SCROLL 更新 follow，这里模拟一下 */
  }
  (void)timer;
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (scroll_top) */

/* on_jump_click 已合并进 on_jump_to_bottom（cache_layout_widgets 里统一绑） */

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：PIGUI_ZOOM=N 从 3s 起每 1.2s 缩放一次，方叫一正一负来回切，用于复现即时缩放问题 */
static int32_t s_test_zoom_left = 0;
static int32_t s_test_zoom_sign = 1;

/* 开发用：PIGUI_ZOOM_AT=<百分数> 在 2.5s 后把用户倍数一次到位，用来核对“运行时字号真的变了没” */
static int32_t s_test_zoom_at = 0;

static ret_t zoom_at_timer(const timer_info_t* timer) {
  int32_t pct = s_test_zoom_at;
  int32_t cur = (int32_t)(s_user_zoom * 100.0f + 0.5f);
  float delta = (pct - cur) / 100.0f;
  if (delta != 0) scale_zoom(delta);
  scale_percent_write_file(100); /* 测完恢复默认，别污染环境 */
  (void)timer;
  return RET_REMOVE;
}

static ret_t zoom_test_timer(const timer_info_t* timer) {
  if (s_test_zoom_left > 0) {
    float before = s_user_zoom;
    /* 整个区间来回扫（和真人一直按 Ctrl+= 到底再往回一样），不是 1.0/1.1 来回切 */
    scale_zoom(0.1f * s_test_zoom_sign);
    if (s_user_zoom == before) s_test_zoom_sign = -s_test_zoom_sign;
    s_test_zoom_left--;
    if (s_test_zoom_left == 0) scale_percent_write_file(100); /* 测完把设置恢复，别污染环境 */
    return RET_REPEAT;
  }
  (void)timer;
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (zoom) */

#ifdef PIGUI_ENABLE_TEST_HOOKS
/* 开发用：测试准备关窗时，往 PIGUI_QUIT_TRIGGER 指向的文件写点东西，
 * 定时器看到后走真实关窗事件 EVT_REQUEST_QUIT_APP（验证退出保留服务提示）。 */
static char s_quit_trigger_fired = 0;
static ret_t quit_trigger_timer(const timer_info_t* timer) {
  char* p = platform_get_env("PIGUI_QUIT_TRIGGER");
  bool_t exists = FALSE;
  (void)timer;
  if (p == NULL || p[0] == '\0') {
    TKMEM_FREE(p);
    return RET_REMOVE;
  }
  exists = path_exists(p);
  TKMEM_FREE(p);
  if (!exists) return RET_REPEAT;
  if (s_quit_trigger_fired) return RET_REMOVE;
  s_quit_trigger_fired = 1;
  {
    event_t e = event_init(EVT_REQUEST_QUIT_APP, NULL);
    widget_dispatch(window_manager(), &e);
  }
  return RET_REMOVE;
}
#endif /* PIGUI_ENABLE_TEST_HOOKS (quit trigger) */

/* 主输入框获得焦点时主动把输入法目标指过来（Linux 的 SDL_TEXTINPUT / 中文输入法
 * 依赖 SDL_StartTextInput；AWTK 的 open_im_when_focused 只会延迟到 idle 里请求）。 */
static ret_t on_input_focus_im(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (a.input != NULL) input_method_request(input_method(), a.input);
  return RET_OK;
}

ret_t app_open(int argc, char* argv[]) {
  const char* env_project = NULL;
  (void)argc;
  (void)argv;
  memset(&a, 0, sizeof(a));
  platform_mem_probe("tk_init 之后");
  app_logf("步骤：开始准备字体和会话目录（资源目录 %s）",
           s_res_root == NULL ? "(没找到)" : s_res_root);
  clip_clean_temp(7); /* 粘贴图片用的临时目录，超过 7 天的自动清 */
  scale_init();
  /* 先检测内置字体缺不缺字形，缺就从系统字体目录注册一个覆盖更全的（名字 sys），
   * 这一步必须在生成主题前，样式里的 font_name 才能改指到它 */
  fonts_install(s_res_root);
  {
    /* 开发用：PIGUI_PROBE="乱码文本" 把每个字的覆盖情况打出来，方便定位缺哪个字体 */
    char* probe = platform_get_env("PIGUI_PROBE");
    if (probe != NULL) {
      fonts_probe(probe);
      TKMEM_FREE(probe);
    }
  }
  platform_mem_probe("字体加载完");
  app_logf("步骤：字体准备完（系统字体里拿到的字体名会在上面几行里）");
  chat_set_scale(s_scale);
  s_app_started_ms = now_ms();
  tr_init(&(a.tr));
  catalog_init(&(a.catalog));
  {
    int32_t i;
    for (i = 0; i < 16; i++) sb_init(&(a.blocks[i]));
  }

  a.win = window_open("main");
  if (a.win == NULL) {
    log_error("无法打开主窗口 main.xml");
    app_logf("步骤：main.xml 打不开（res\\assets\\default\\raw\\ui\\main.xml 是不是没带齐？）");
    return RET_FAIL;
  }

  a.sv_chat = widget_lookup(a.win, "chat", TRUE);
  a.sv_sessions = widget_lookup(a.win, "sessions", TRUE);
  a.input = widget_lookup(a.win, "input", TRUE);
  a.cb_model = widget_lookup(a.win, "model", TRUE);
  a.cb_thinking = widget_lookup(a.win, "thinking", TRUE);
  a.btn_send = widget_lookup(a.win, "btn_send", TRUE);
  a.lb_state = widget_lookup(a.win, "lb_state", TRUE);
  a.lb_project = widget_lookup(a.win, "lb_project", TRUE);
  a.lb_session = widget_lookup(a.win, "lb_session", TRUE);
  a.lb_usage = widget_lookup(a.win, "lb_usage", TRUE);
  a.lb_mode = widget_lookup(a.win, "lb_mode", TRUE);
  a.lb_side_foot = widget_lookup(a.win, "lb_side_foot", TRUE);

  platform_mem_probe("窗口打开");
  cache_layout_widgets();
  i18n_apply_tree(a.win); /* XML 里的英文 key -> 当前语言（只要一次） */
  rail_apply_icons(a.win);
  rail_icon_fonts(a.win); /* 左栅图标字号（15 磅）：表情符号比文字小，要大一号才看得清 */
  style_scale_set(s_scale);
  style_scale_apply_tree(a.win); /* 把样式里的行距按比例盖好（字号已由 AWTK 按 DPI 换算） */
  widget_add_timer(a.win, scale_fixup_timer, 150); /* 画过一遍之后再补一次（见函数注释） */
  widget_add_timer(a.win, remote_catalog_tick, 150);
  widget_add_timer(a.win, remote_probe_tick, 100);
  relayout_window();
  chat_init(&(a.chat), a.sv_chat, &(a.tr));
  if (a.sv_chat != NULL) widget_on(a.sv_chat, EVT_CONTEXT_MENU, on_chat_context, NULL);
  chat_set_dirty_hook(app_mark_chat_dirty_hook);
  chat_set_question_hook(on_chat_question_click);
  image_viewer_init(&s_image_viewer_host);
  chat_set_image_open_hook(image_viewer_open);
  chat_set_fork_hook(on_chat_fork);
  chat_set_width(&(a.chat), a.sv_chat == NULL ? 600 : a.sv_chat->w);

  widget_on(window_manager(), EVT_REQUEST_QUIT_APP, on_request_quit_app, NULL);
  widget_on(a.win, EVT_KEY_DOWN_BEFORE_CHILDREN, on_key_shortcut, NULL);
  widget_on(a.win, EVT_KEY_UP_BEFORE_CHILDREN, on_key_mod, NULL);
  widget_on(a.win, EVT_WINDOW_TO_BACKGROUND, on_win_bg, NULL);
  widget_on(a.win, EVT_MOVE_RESIZE, on_window_resize, NULL);
  widget_on(a.win, EVT_DROP_FILE, on_drop_file, NULL);
  widget_on(a.win, EVT_AFTER_PAINT, on_win_after_paint, NULL);
  if (s_btnClip != NULL) widget_on(s_btnClip, EVT_CLICK, on_btn_clip, NULL);
  if (s_btnClipX != NULL) widget_on(s_btnClipX, EVT_CLICK, on_btn_clip_clear, NULL);
  if (a.input != NULL) {
    widget_on(a.input, EVT_KEY_DOWN_BEFORE_CHILDREN, on_input_key, NULL);
    widget_on(a.input, EVT_VALUE_CHANGED, on_input_value_changed, NULL);
    widget_on(a.input, EVT_VALUE_CHANGING, on_input_value_changed, NULL);
    widget_on(a.input, EVT_KEY_UP, on_input_key_up_mention, NULL);
    widget_on(a.input, EVT_FOCUS, on_input_focus_im, NULL);
    mledit_set_open_im_when_focused(a.input, TRUE);
    if (a.input->focused) input_method_request(input_method(), a.input);
  }
  if (a.btn_send != NULL) widget_on(a.btn_send, EVT_CLICK, on_send_click, NULL);
  if (a.cb_model != NULL) widget_on(a.cb_model, EVT_CLICK, on_btn_model, NULL);
  if (a.cb_thinking != NULL) widget_on(a.cb_thinking, EVT_CLICK, on_btn_thinking, NULL);
  if (a.sv_chat != NULL) widget_on(a.sv_chat, EVT_SCROLL, on_chat_scroll, NULL);
  if (a.sv_chat != NULL) widget_on(a.sv_chat, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, a.sv_chat);
  if (a.sv_sessions != NULL)
    widget_on(a.sv_sessions, EVT_WHEEL_BEFORE_CHILDREN, on_scroll_view_wheel, a.sv_sessions);
  /* 滚动条与滚动视图之间那条线 AWTK 没接（见 sv_wire），自己接：滑块能拖、位置准 */
  sv_wire(a.sv_chat);
  sv_wire(a.sv_sessions);
#ifdef PIGUI_ENABLE_TEST_HOOKS
  {
    char* qt = platform_get_env("PIGUI_QUIT_TRIGGER");
    if (qt != NULL && qt[0] != '\0') widget_add_timer(a.win, quit_trigger_timer, 200);
    TKMEM_FREE(qt);
  }
  if (platform_env_exist("PIGUI_BARDRAG")) {
    widget_add_timer(a.win, bar_drag_test_timer, 8000);
  }
  {
    char* s = platform_get_env("PIGUI_WHEEL");
    if (s != NULL) {
      s_test_wheel_left = tk_max(1, atoi(s));
      TKMEM_FREE(s);
      widget_add_timer(a.win, wheel_test_timer, 3000);
    }
  }
#endif /* PIGUI_ENABLE_TEST_HOOKS (bar_drag/wheel 注册) */
  if (platform_env_exist("PIGUI_WHEEL_DEBUG")) {
    widget_on(window_manager(), EVT_WHEEL, on_wheel_debug, NULL);
    widget_on(window_manager(), EVT_POINTER_MOVE, on_pointer_move_debug, NULL);
    if (a.sv_chat != NULL) {
      widget_t* bar = sv_bar_of(a.sv_chat); /* 滚动条已移出 scroll_view，按名字查会永远 (无) */
      widget_on(a.sv_chat, EVT_WHEEL_BEFORE_CHILDREN, on_wheel_before_debug, NULL);
      log_debug("piGui: 聊天滚动条 type=%s enable=%d sensitive=%d\n",
                bar == NULL ? "(无)" : widget_get_type(bar), bar == NULL ? -1 : (int)bar->enable,
                bar == NULL ? -1 : (int)bar->sensitive);
    }
  }
  /* lb_jump 的点击在 cache_layout_widgets 里绑（on_jump_to_bottom），这里别再绑一遍 */
  {
    widget_t* b = widget_lookup(a.win, "btn_refresh", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_btn_refresh, NULL);
    b = widget_lookup(a.win, "btn_folder", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_btn_folder, NULL);
    b = widget_lookup(a.win, "btn_stop", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_btn_stop, NULL);
    b = widget_lookup(a.win, "filter", TRUE);
    if (b != NULL) widget_on(b, EVT_VALUE_CHANGED, on_filter_changed, NULL);
    b = widget_lookup(a.win, "btn_about", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_btn_about, NULL);
    b = widget_lookup(a.win, "btn_lang", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_btn_lang, NULL);
    b = widget_lookup(a.win, "btn_remote", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_btn_remote, NULL);
  }
  /* 诊断用：PIGUI_FPS=1 打开 AWTK 自带 FPS 显示（右上角）；PIGUI_MAX_FPS=N 限制最大帧率 */
  {
    char* v = platform_get_env("PIGUI_FPS");
    if (v != NULL && v[0] != '\0' && atoi(v) != 0) {
      window_manager_set_show_fps(window_manager(), TRUE);
      if (a.win != NULL && a.win->w > 160) {
        window_manager_set_show_fps_position(window_manager(), (xy_t)(a.win->w - 74), 6);
      }
      log_warn("piGui: FPS 显示已打开（PIGUI_FPS=1）\n");
    }
    TKMEM_FREE(v);
    v = platform_get_env("PIGUI_MAX_FPS");
    if (v != NULL && atoi(v) > 0) {
      uint32_t mf = (uint32_t)atoi(v);
      window_manager_set_max_fps(window_manager(), mf);
      log_warn("piGui: 最大帧率限制 = %u（PIGUI_MAX_FPS）\n", mf);
    }
    TKMEM_FREE(v);
  }
  widget_add_timer(a.win, pump_timer, PUMP_INTERVAL);
  widget_add_timer(a.win, undo_tick, 300); /* 撤销条的 10 秒（鼠标在上面会暂停） */
  widget_add_timer(a.win, maximize_timer, 120);
  /* 轮询窗口 DPI：拖到另一块不同缩放的屏上时重算字号并重绘 */
  widget_add_timer(a.win, dpi_timer, 800);
  app_logf("步骤：主窗口控件/事件/定时器都接好了");
#ifdef PIGUI_ENABLE_TEST_HOOKS
  if (platform_env_get_bool("PIGUI_CRASH_TEST")) {
    /* 开发者用：看看崩了时日志里能不能留下现场（只有设了这个环境变量才会故意崩） */
    volatile int* p = NULL;
    app_logf("步骤：PIGUI_CRASH_TEST：故意崩一下，看日志里的现场");
    app_log_flush();
    *p = 1;
  }
#endif /* PIGUI_ENABLE_TEST_HOOKS (crash) */
  update_attach_ui();
#ifdef PIGUI_ENABLE_TEST_HOOKS
  {
    /* 开发用：自动打开“关于”，看字体来源与署名行 */
    char* s = platform_get_env("PIGUI_ABOUT");
    if (s != NULL) {
      TKMEM_FREE(s);
      widget_add_timer(a.win, about_test_timer, 2500);
    }
  }
  {
    char* s = platform_get_env("PIGUI_CLICK2");
    char* tx = platform_get_env("PIGUI_CLICK_TEXT");
    if (s != NULL || tx != NULL) {
      char* ms = platform_get_env("PIGUI_CLICK2_MS");
      int32_t d = ms == NULL ? 9000 : (int32_t)atoi(ms);
      TKMEM_FREE(ms);
      if (s != NULL) {
        s_test_click_b = (int32_t)atoi(s);
        TKMEM_FREE(s);
      }
      if (tx != NULL) {
        tk_strncpy(s_test_click_text, tx, sizeof(s_test_click_text) - 1);
        TKMEM_FREE(tx);
      }
      widget_add_timer(a.win, click2_test_timer, d < 200 ? 200 : d);
    }
  }
  {
    char* s = platform_get_env("PIGUI_JUMPTEST");
    if (s != NULL) {
      TKMEM_FREE(s);
      widget_add_timer(a.win, jump_test_timer, 8000);
    }
  }
  {
    char* s = platform_get_env("PIGUI_DELTEST");
    if (s != NULL) {
      TKMEM_FREE(s);
      widget_add_timer(a.win, del_test_timer, 6000);
    }
  }
  {
    char* s = platform_get_env("PIGUI_SELTEST");
    if (s != NULL) {
      TKMEM_FREE(s);
      widget_add_timer(a.win, sel_test_timer, 9500);
    }
  }
  {
    char* s = platform_get_env("PIGUI_SEND2");
    if (s != NULL) {
      char* ms = platform_get_env("PIGUI_SEND2_MS");
      int32_t d = ms == NULL ? 6000 : (int32_t)atoi(ms);
      TKMEM_FREE(ms);
      s_pending_send2 = s; /* 本函数接管 */
      widget_add_timer(a.win, send2_timer, d < 200 ? 200 : d);
    }
  }
  {
    if (platform_env_get_bool("PIGUI_PASTE")) widget_add_timer(a.win, paste_test_timer, 3000);
  }
  {
    char* s = platform_get_env("PIGUI_KEY");
    if (s != NULL) {
      tk_strncpy(s_key_seq, s, sizeof(s_key_seq) - 1);
      TKMEM_FREE(s);
      log_debug("piGui: 测试钩子 按键序列=%s\n", s_key_seq);
      widget_add_timer(a.win, key_seq_timer, 3000);
    }
  }
  {
    char* s = platform_get_env("PIGUI_CLICK_MANY");
    if (s != NULL) {
      char* tok = strtok(s, ",");
      while (tok != NULL && s_many_n < (int32_t)(sizeof(s_many) / sizeof(s_many[0]))) {
        s_many[s_many_n++] = (int32_t)atoi(tok);
        tok = strtok(NULL, ",");
      }
      TKMEM_FREE(s);
      if (s_many_n > 0) widget_add_timer(a.win, click_many_timer, 4000);
    }
  }
  {
    char* s = platform_get_env("PIGUI_CLICK");
    if (s != NULL) {
      s_test_click = (int32_t)atoi(s);
      log_debug("piGui: 测试钩子 idx=%d\n", s_test_click);
      TKMEM_FREE(s);
      widget_add_timer(a.win, click_test_timer, 2500);
    }
  }
#endif /* PIGUI_ENABLE_TEST_HOOKS (about/click2/jump/del/sel/send2/paste/key/many/click 注册) */
  {
    /* 开发用：PIGUI_POS=1 隔两秒打控件树位置（配合 tools/typeit.exe --clickwin） */
    if (platform_env_get_bool("PIGUI_POS")) widget_add_timer(a.win, pos_test_timer, 2000);
  }
#ifdef PIGUI_ENABLE_TEST_HOOKS
  {
    /* 开发用：PIGUI_PICK=1 几秒后自动弹“选文件夹”（验证「新建/打开」那条链路） */
    if (platform_env_get_bool("PIGUI_PICK")) widget_add_timer(a.win, pick_test_timer, 2500);
    /* 开发用：PIGUI_LANG_PICK=de 几秒后换语言（验证换完界面会不会跟着变） */
    if (platform_env_exist("PIGUI_LANG_PICK")) widget_add_timer(a.win, lang_pick_test_timer, 2500);
  }
#else
  {
    char* s = platform_get_env("PIGUI_LANG_PICK");
    if (s != NULL) TKMEM_FREE(s);
  }
#endif
#ifdef PIGUI_ENABLE_TEST_HOOKS
  {
    /* 开发用：PIGUI_CLICK_PLUS=N 或 "0,1,0"：隔几秒真点项目行的「+」（验证新建会话、且不折叠） */
    char* s = platform_get_env("PIGUI_CLICK_PLUS");
    if (s != NULL) {
      char* ms = platform_get_env("PIGUI_CLICK_PLUS_MS");
      int32_t d = ms == NULL ? 2500 : (int32_t)atoi(ms);
      char* tok = strtok(s, ",");
      while (tok != NULL && s_plus_n < (int32_t)(sizeof(s_plus) / sizeof(s_plus[0]))) {
        s_plus[s_plus_n++] = (int32_t)atoi(tok);
        tok = strtok(NULL, ",");
      }
      TKMEM_FREE(s);
      TKMEM_FREE(ms);
      if (s_plus_n > 0) {
        log_debug("piGui: 测试钩子 项目行「+」 %d 次\n", (int)s_plus_n);
        widget_add_timer(a.win, click_plus_test_timer, d < 300 ? 300 : d);
      }
    }
  }
  {
    /* 开发用：直接加一个附件，验证图片/文件发送链路 */
    char* s = platform_get_env("PIGUI_ATTACH");
    if (s != NULL) {
      attach_add(s);
      TKMEM_FREE(s);
    }
  }
  if (platform_env_get_bool("PIGUI_TOP")) widget_add_timer(a.win, scroll_top_test_timer, 5000);
  {
    char* sat = platform_get_env("PIGUI_ZOOM_AT");
    if (sat != NULL) {
      int32_t pct = atoi(sat);
      TKMEM_FREE(sat);
      if (pct >= 60 && pct <= 200) {
        s_test_zoom_at = pct;
        widget_add_timer(a.win, zoom_at_timer, 2500);
      }
    }
    char* s = platform_get_env("PIGUI_ZOOM");
    if (s != NULL) {
      int32_t ms = 1200;
      char* sms = platform_get_env("PIGUI_ZOOM_MS");
      s_test_zoom_left = (int32_t)atoi(s);
      if (sms != NULL) {
        ms = (int32_t)atoi(sms);
        if (ms < 30) ms = 30;
        TKMEM_FREE(sms);
      }
      TKMEM_FREE(s);
      widget_add_timer(a.win, zoom_test_timer, (uint32_t)ms);
    }
  }
#endif /* PIGUI_ENABLE_TEST_HOOKS (about/click/del/sel/send2/paste/key/plus/attach/top/zoom 注册) */

  remote_global_init();
  updater_init();
  local_service_load();
  proj_collapse_load();
  catalog_scan(&(a.catalog));
  catalog_merge_remote_cache(&(a.catalog));
  remote_catalog_refresh_async();
  app_logf("步骤：会话目录 %s，找到 %d 个项目 / %d 个会话",
           a.catalog.root == NULL ? "(读不到用户目录)" : a.catalog.root, (int)a.catalog.n,
           (int)a.catalog.total);
  refresh_sidebar_now();
  add_system_item(
      TR("Click the folder button (top of the left column) to pick a project folder, or the reload button to rescan sessions."));
  update_header();

  /* 命令行：<项目目录> [--demo] [--no-max] */
  {
    const char* project = NULL;
    char* project_env = NULL;
    int32_t i;
    for (i = 1; i < argc; i++) {
      if (argv[i] == NULL) continue;
      if (tk_str_eq(argv[i], "--no-max")) {
        s_no_max = TRUE;
      } else if (tk_str_eq(argv[i], "--send") && i + 1 < argc) {
        a.pending_send = xstrdup(argv[++i]);
      } else if (argv[i][0] != '-' && project == NULL) {
        project = argv[i];
      }
    }
    if (a.pending_send == NULL) a.pending_send = platform_get_env("PIGUI_SEND");
    if (project == NULL) {
      project = project_env = platform_get_env("PIGUI_PROJECT");
    }
    if (project != NULL && *project != '\0') {
      app_logf("步骤：项目目录 = %s", project);
      if (str_ends_with(project, ".jsonl")) {
        session_info_t* s = session_info_load(project);
        if (s != NULL) {
          if (s->cwd != NULL) {
            catalog_add_project(&(a.catalog), s->cwd);
            start_process(s->cwd);
          }
          refresh_sidebar_now();
          open_session(s);
          session_info_destroy(s);
        }
      } else {
        catalog_add_project(&(a.catalog), project);
        start_process(project);
        refresh_sidebar_now();
      }
    }
    TKMEM_FREE(project_env);
    if (project == NULL || *project == '\0')
      app_logf("步骤：没给项目目录：点左边的「打开」选一个文件夹才会启动 pi");
  }

  /* 启动检测：先查 pi 是否已安装（已装 pi 且能直接运行就不再误报缺 Node.js / npm）；
   * 只有未安装 pi 时，才进一步检查是否缺 Node.js。 */
  if (!installer_pi_installed()) {
    if (!installer_has_node()) {
      app_logf("步骤：启动检测未发现 pi 与 Node.js，弹出安装提示条");
      if (s_wInstallBar == NULL || !s_wInstallBar->visible) {
        add_system_item(TR("Node.js is not installed (required by pi). Click Install Node.js first."));
        install_bar_show(a.cwd);
      }
    } else {
      app_logf("步骤：启动检测未发现 pi，弹出安装提示条");
      if (s_wInstallBar == NULL || !s_wInstallBar->visible) {
        add_system_item(TR("pi is not installed. Click Install to install it via npm."));
        install_bar_show(a.cwd);
      }
    }
  }

#ifdef PIGUI_DEMO_BUILT
  {
    bool_t demo = platform_env_get_bool("PIGUI_DEMO");
    int32_t i;
    for (i = 1; i < argc; i++) {
      if (argv[i] != NULL && tk_str_eq(argv[i], "--demo")) demo = TRUE;
    }
    if (demo) {
      log_info("piGui: demo transcript\n");
      demo_fill();
      chat_rebuild(&(a.chat));
    }
  }
#endif

  if (platform_env_get_bool("PIGUI_NO_MAX")) s_no_max = TRUE;

  return RET_OK;
}

void app_close(void) {
  mention_shutdown();
  local_agent_stop_all();
  remote_probe_shutdown();
  remote_catalog_shutdown();
  remote_disc_shutdown();
  updater_shutdown();
  remote_global_shutdown();
  if (s_pi_inst != NULL) {
    installer_close(s_pi_inst);
    s_pi_inst = NULL;
  }
  {
    int32_t i;
    for (i = 0; i < s_wk_n; i++) worker_close(s_wk + i);
    s_wk_n = 0;
  }
  if (a.pi != NULL) {
    pi_stop(a.pi);
    pi_destroy(a.pi);
    a.pi = NULL;
  }
  chat_destroy_rows(a.sv_sessions);
  tr_free(&(a.tr));
  models_free();
  levels_free();
  catalog_free(&(a.catalog));
  {
    int32_t i;
    for (i = 0; i < 16; i++) sb_free(&(a.blocks[i]));
  }
  TKMEM_FREE(a.cwd);
  TKMEM_FREE(a.session_path);
  TKMEM_FREE(a.session_host);
  TKMEM_FREE(a.session_name);
  TKMEM_FREE(a.last_dir);
  TKMEM_FREE(a.state_text);
  TKMEM_FREE(a.usage_text);
  TKMEM_FREE(a.model_label);
  TKMEM_FREE(a.filter_text);
  TKMEM_FREE(a.pending_send);
  TKMEM_FREE(a.thinking_level);
  TKMEM_FREE(a.msgs_json);
  TKMEM_FREE(s_fork_user_text);
  TKMEM_FREE(s_fork_name_pending);
  queue_undo_free_snapshot();
  pick_ctxs_free();
  image_viewer_close();
  q_cleanup();
  memset(&a, 0, sizeof(a));
}
