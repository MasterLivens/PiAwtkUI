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
#include "qrcode.h"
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
#include <sys/stat.h>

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
static int32_t dlg_btn_pref_w(widget_t* b, int32_t min_w);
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
static widget_t* s_btnStop = NULL;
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
  widget_t* lb_total;
  widget_t* lb_side_remote;
  widget_t* lb_mode;
  widget_t* lb_side_foot;

  char* cwd;
  char* session_path;
  char* session_host;
  char* session_name;
  char* last_dir;
  char* state_text;
  char* usage_text;
  char* usage_total_text;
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


/* ==================== 按功能拆分的应用模块（src/app/*.inc） ==================== */
#include "app/app_rpc.inc"
#include "app/app_workers.inc"
#include "app/app_sidebar.inc"
#include "app/app_install.inc"
#include "app/app_menus.inc"
#include "app/app_composer.inc"
#include "app/app_remote_ui.inc"
#include "app/app_layout.inc"
#include "app/app_hooks.inc"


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
  a.lb_total = widget_lookup(a.win, "lb_total", TRUE);
  a.lb_side_remote = widget_lookup(a.win, "lb_side_remote", TRUE);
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
  widget_add_timer(a.win, approval_poll_tick, 800);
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
    b = widget_lookup(a.win, "btn_group", TRUE);
    if (b != NULL) widget_on(b, EVT_CLICK, on_group_open, NULL);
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
  local_service_probe_startup_async();
  proj_collapse_load();
  catalog_scan(&(a.catalog));
  catalog_merge_remote_cache(&(a.catalog));
  remote_catalog_refresh_async();
  app_logf("步骤：会话目录 %s，找到 %d 个项目 / %d 个会话",
           a.catalog.root == NULL ? "(读不到用户目录)" : a.catalog.root, (int)a.catalog.n,
           (int)a.catalog.total);
  refresh_sidebar_now();
  update_header();
  empty_state_sync();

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
  remote_probe_shutdown();
  local_agent_stop_all();
  remote_img_shutdown();
  remote_catalog_shutdown();
  remote_disc_shutdown();
  updater_shutdown();
  remote_global_shutdown();
  if (s_pi_inst != NULL) {
    installer_close(s_pi_inst);
    s_pi_inst = NULL;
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
  TKMEM_FREE(a.usage_total_text);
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
