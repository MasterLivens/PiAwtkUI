/**
 * \file web_app.c
 * \brief piGui WASM 纯遥控客户端（宽屏桌面同款布局 + 窄屏手机自适应，基于 AWTK-WEB + tk_websocket_t + PIGUI2 加密）。
 *
 * 严格不包含任何本地 pi 启动、Node 查找、fork、mDNS、updater、installer 逻辑。
 * 所有历史、会话列表、模型/思考配置与输入均经加密 WebSocket 与 Session Hub 同步；
 * 渲染（复用桌面完整 chat.c + md4c + highlight.c + default.xml 主题）、折叠与滚动完全本地独立。
 */
#include "awtk.h"
#include "ext_widgets/ext_widgets.h"
#include "chat.h"
#include "i18n.h"
#include "imgview.h"
#include "mention.h"
#include "model.h"
#include "remote.h"
#include "style_scale.h"
#include "util.h"
#include "tkc/crypto.h"
#include <cJSON.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WEB_DESKTOP_MIN_W 840
#define WEB_MAX_MODELS 128
#define WEB_MAX_LEVELS 16
#define WEB_MAX_ATTACH 8
#define WEB_MAX_PENDING_Q 8
#define WEB_MENTION_SHOW_MAX 24

typedef enum _web_view_t {
  VIEW_CONNECT = 0,
  VIEW_SESSIONS = 1,
  VIEW_CHAT = 2,
} web_view_t;

typedef enum _web_picker_kind_t {
  WPICK_NONE = 0,
  WPICK_MODEL = 1,
  WPICK_THINKING = 2,
} web_picker_kind_t;

typedef struct _web_sess_item_t {
  char* host_id;
  char* cwd;
  char* path;
  char* title;
  char* proj;
  int32_t proj_idx;
  int64_t mtime_ms;
  bool_t damaged;
} web_sess_item_t;

typedef struct _web_proj_item_t {
  char* host_id;
  char* dir;
  char* name;
  bool_t collapsed;
} web_proj_item_t;

typedef struct _web_host_item_t {
  char* name;
  bool_t online;
  bool_t collapsed;
  char* err;
} web_host_item_t;

typedef struct _web_model_opt_t {
  char* provider;
  char* id;
  char* label;
} web_model_opt_t;

typedef struct _web_attach_t {
  char* name;
  char* mime;
  char* b64;
  char* remote_path;
  char* preview_key;
  bool_t is_image;
  int32_t state; /* 0=uploading, 1=ready, 2=failed */
  remote_async_t* conn;
} web_attach_t;

typedef struct _web_pending_q_t {
  char id[80];
  char method[16];
  char* title;
  char* body;
  char* options;
  bool_t pending;
} web_pending_q_t;

typedef struct _web_app_t {
  widget_t* win;

  /* 窄屏手机顶部栏 */
  widget_t* mobile_hdr;
  widget_t* hdr_title;
  widget_t* hdr_status;
  widget_t* btn_back;
  widget_t* btn_reconn;

  /* 宽屏桌面左侧图标栏 */
  widget_t* rail;
  widget_t* btn_rail_refresh;
  widget_t* btn_rail_hub;
  widget_t* btn_rail_reconn;

  /* 侧栏（宽屏常驻左栏；窄屏 VIEW_SESSIONS 铺满） */
  widget_t* sidebar;
  widget_t* lb_side_title;
  widget_t* ed_filter;
  widget_t* sv_sessions;
  widget_t* undo_bar;
  widget_t* lb_undo;
  widget_t* btn_undo;
  widget_t* lb_side_foot;

  /* 主内容区（宽屏右侧常驻；窄屏 VIEW_CHAT 铺满） */
  widget_t* content;
  widget_t* desk_hdr;
  widget_t* lb_project;
  widget_t* lb_session;
  widget_t* lb_usage;
  widget_t* lb_state;
  widget_t* btn_desk_reconn;
  widget_t* sv_chat;
  widget_t* composer;
  widget_t* att_bar;
  widget_t* ed_input;
  widget_t* btn_model;
  widget_t* btn_thinking;
  widget_t* btn_attach;
  widget_t* btn_copy_text;
  widget_t* lb_mode;
  widget_t* btn_send;
  widget_t* btn_stop;

  /* @ 文件补全浮层 */
  widget_t* mention_popup;
  widget_t* mention_sv;

  /* 连接配置浮层（宽屏居中卡片；窄屏 VIEW_CONNECT 全屏） */
  widget_t* panel_connect;
  widget_t* connect_card;
  widget_t* lb_conn_title;
  widget_t* lb_url;
  widget_t* ed_url;
  widget_t* lb_token;
  widget_t* ed_token;
  widget_t* btn_connect;
  widget_t* btn_scan_qr;
  widget_t* btn_conn_cancel;
  widget_t* lb_conn_err;

  /* 模型 / 思考深度选择浮层 */
  widget_t* panel_picker;
  widget_t* picker_card;
  widget_t* lb_picker_title;
  widget_t* sv_picker;
  widget_t* btn_picker_close;
  web_picker_kind_t picker_kind;

  web_view_t view;
  bool_t connect_modal_open;
  bool_t has_connected_once;
  bool_t last_is_desktop;
  int32_t last_win_w;
  int32_t last_win_h;
  char filter_text[128];

  char hub_url[512];
  char token[256];
  char client_id[64];
  char hub_hostname[128];
  char* cur_host_id;
  char* cur_cwd;
  char* cur_session;
  char* cur_title;
  char* cur_proj_name;
  char cur_model_label[160];
  char cur_thinking_level[48];
  char cur_usage_text[128];

  web_host_item_t* hosts;
  int32_t n_hosts;
  bool_t local_collapsed;
  bool_t remote_all_collapsed;
  web_proj_item_t* projects;
  int32_t n_projects;
  web_sess_item_t* sessions;
  int32_t n_sessions;

  web_model_opt_t models[WEB_MAX_MODELS];
  int32_t n_models;
  char* levels[WEB_MAX_LEVELS];
  int32_t n_levels;

  remote_async_t* list_conn;
  remote_async_t* sub_conn;
  int32_t list_seq;
  bool_t sub_hello_ok;
  bool_t streaming;
  bool_t last_need_resync;
  int64_t hub_seq;
  int32_t req_seq;
  int64_t turn_start_ms;
  int32_t anim_frame;
  int32_t anim_tick_div;

  transcript_t tr;
  chat_view_t chat;
  item_t* cur_assistant;
  sb_t blocks[16];
  bool_t chat_dirty;
  bool_t chat_need_rebuild;
  bool_t scroll_to_bottom;
  char* state_json_buf;

  /* 附件上传队列 */
  web_attach_t attaches[WEB_MAX_ATTACH];
  int32_t n_attaches;
  int32_t att_seq;

  /* Fork 状态 */
  bool_t fork_wait_msgs;
  char* fork_user_text;
  int32_t fork_users_after;

  /* Question 卡片 */
  web_pending_q_t qs[WEB_MAX_PENDING_Q];
  int32_t n_qs;

  /* 删除撤销条 */
  bool_t undo_visible;
  char* undo_host_id;
  char* undo_from;
  char* undo_to;
  char* undo_title;
  int64_t undo_until_ms;

  /* @ 文件补全 */
  mention_index_t mention_idx;
  char* mention_cwd;
  char* mention_host;
  remote_async_t* mention_conn;
  mention_token_t mention_tok;
  mention_suggestion_t mention_sugs[WEB_MENTION_SHOW_MAX];
  int32_t mention_sugs_n;
  int32_t mention_sel;
  bool_t mention_open;
  bool_t mention_updating;
} web_app_t;

static web_app_t g_web;

/* ==================== 工具函数 ==================== */

static const char* jstr(const cJSON* o, const char* k) {
  const cJSON* v = o == NULL ? NULL : cJSON_GetObjectItemCaseSensitive(o, k);
  return (cJSON_IsString(v) && v->valuestring != NULL) ? v->valuestring : NULL;
}

static bool_t jbool(const cJSON* o, const char* k) {
  const cJSON* v = o == NULL ? NULL : cJSON_GetObjectItemCaseSensitive(o, k);
  return cJSON_IsTrue(v) ? TRUE : FALSE;
}

static double jnum(const cJSON* o, const char* k, double dflt) {
  const cJSON* v = o == NULL ? NULL : cJSON_GetObjectItemCaseSensitive(o, k);
  return cJSON_IsNumber(v) ? v->valuedouble : dflt;
}

static void content_to_text(const cJSON* content, sb_t* out) {
  if (content == NULL || out == NULL) return;
  if (cJSON_IsString(content) && content->valuestring != NULL) {
    sb_append(out, content->valuestring);
  } else if (cJSON_IsArray(content)) {
    const cJSON* it = NULL;
    cJSON_ArrayForEach(it, content) {
      const char* t = jstr(it, "type");
      if (t != NULL && tk_str_eq(t, "text")) {
        const char* txt = jstr(it, "text");
        if (txt != NULL) sb_append(out, txt);
      }
    }
  }
}

static void content_to_thinking(const cJSON* content, sb_t* out) {
  const cJSON* it = NULL;
  if (!cJSON_IsArray(content) || out == NULL) return;
  cJSON_ArrayForEach(it, content) {
    const char* t = jstr(it, "type");
    if (t != NULL && tk_str_eq(t, "thinking")) {
      const char* txt = jstr(it, "thinking");
      if (txt != NULL && txt[0] != '\0') {
        if (out->len > 0) sb_append(out, "\n\n");
        sb_append(out, txt);
      }
    }
  }
}

static void set_label_text(widget_t* w, const char* utf8) {
  if (w == NULL) return;
  widget_set_text_utf8(w, utf8 == NULL ? "" : utf8);
}

static void style_bg(widget_t* w, const char* hex) {
  if (w == NULL || hex == NULL) return;
  widget_set_style_str(w, "normal:bg_color", hex);
  widget_set_style_str(w, "focused:bg_color", hex);
  widget_set_style_str(w, "over:bg_color", hex);
  widget_set_style_str(w, "pressed:bg_color", hex);
}

static void style_text(widget_t* w, const char* hex, int32_t font_size) {
  if (w == NULL) return;
  if (hex != NULL) {
    widget_set_style_str(w, "normal:text_color", hex);
    widget_set_style_str(w, "focused:text_color", hex);
    widget_set_style_str(w, "over:text_color", hex);
    widget_set_style_str(w, "pressed:text_color", hex);
  }
  if (font_size > 0) {
    widget_set_style_int(w, "normal:font_size", font_size);
    widget_set_style_int(w, "focused:font_size", font_size);
    widget_set_style_int(w, "over:font_size", font_size);
    widget_set_style_int(w, "pressed:font_size", font_size);
  }
}

static void style_btn(widget_t* b, const char* bg, const char* fg, int32_t radius, int32_t fsize) {
  if (b == NULL) return;
  style_bg(b, bg);
  style_text(b, fg, fsize);
  widget_set_style_int(b, "normal:round_radius", radius);
  widget_set_style_int(b, "pressed:round_radius", radius);
  widget_set_style_int(b, "over:round_radius", radius);
  widget_set_style_str(b, "normal:border_color", "#00000000");
}

static int32_t web_btn_pref_w(widget_t* b, int32_t min_w) {
  const wchar_t* ws = NULL;
  float_t mw = 0.0f;
  if (b == NULL) return min_w;
  ws = widget_get_text(b);
  if (ws == NULL || ws[0] == 0) return min_w;
  if (b->need_update_style) widget_update_style(b);
  mw = widget_measure_text(b, ws);
  return tk_max(min_w, (int32_t)(mw + 24.0f + 0.5f));
}

static void set_vis_sens(widget_t* w, bool_t on) {
  if (w == NULL) return;
  widget_set_visible(w, on);
  widget_set_sensitive(w, on);
}

static bool_t web_is_desktop(void) {
  int32_t w = (g_web.win != NULL && g_web.win->w > 0) ? g_web.win->w : 420;
  return w >= WEB_DESKTOP_MIN_W ? TRUE : FALSE;
}

static void gen_client_id(void) {
  uint8_t rnd[6];
  static const char* kHex = "0123456789abcdef";
  char hex[13];
  int32_t i;
  if (tk_crypto_random(rnd, sizeof(rnd)) == RET_OK) {
    for (i = 0; i < 6; i++) {
      hex[i * 2] = kHex[(rnd[i] >> 4) & 0xF];
      hex[i * 2 + 1] = kHex[rnd[i] & 0xF];
    }
    hex[12] = '\0';
    tk_snprintf(g_web.client_id, sizeof(g_web.client_id), "wasm-%s", hex);
  } else {
    tk_snprintf(g_web.client_id, sizeof(g_web.client_id), "wasm-%lld", (long long)now_epoch_ms());
  }
}

/* ==================== 浏览器 URL 参数与 localStorage ==================== */

static void web_read_js_param(const char* name, char* out, int32_t cap) {
  if (out == NULL || cap <= 0) return;
  out[0] = '\0';
#ifdef __EMSCRIPTEN__
  EM_ASM(
      {
        try {
          var key = UTF8ToString($0);
          function findInLoc(loc) {
            if (!loc) return null;
            var v = new URLSearchParams(loc.search || "").get(key);
            if (v === null || v === "") {
              var h = String(loc.hash || "").replace(/^#/, "");
              if (h) v = new URLSearchParams(h).get(key);
            }
            return v;
          }
          var v = findInLoc(window.location);
          if ((v === null || v === "") && window.parent && window.parent !== window) {
            try {
              v = findInLoc(window.parent.location);
            } catch (e2) {}
          }
          if (v !== null && v !== "") {
            stringToUTF8(v, $1, $2);
          }
        } catch (e) {}
      },
      name, out, cap);
#else
  (void)name;
#endif
}

static void web_read_storage(const char* name, char* out, int32_t cap) {
  if (out == NULL || cap <= 0) return;
  out[0] = '\0';
#ifdef __EMSCRIPTEN__
  EM_ASM(
      {
        try {
          var key = UTF8ToString($0);
          var v = window.localStorage.getItem(key);
          if (v) stringToUTF8(v, $1, $2);
        } catch (e) {}
      },
      name, out, cap);
#else
  (void)name;
#endif
}

static void web_write_storage(const char* name, const char* val) {
#ifdef __EMSCRIPTEN__
  EM_ASM(
      {
        try {
          window.localStorage.setItem(UTF8ToString($0), UTF8ToString($1));
        } catch (e) {}
      },
      name, val == NULL ? "" : val);
#else
  (void)name;
  (void)val;
#endif
}

static void web_default_hub_url(char* out, int32_t cap) {
  if (out == NULL || cap <= 0) return;
  tk_strncpy(out, "ws://127.0.0.1:8765/", (size_t)cap - 1);
#ifdef __EMSCRIPTEN__
  EM_ASM(
      {
        try {
          var loc = window.location;
          if (loc && loc.host) {
            var proto = (loc.protocol === 'https:') ? 'wss://' : 'ws://';
            stringToUTF8(proto + loc.host + '/', $0, $1);
          }
        } catch (e) {}
      },
      out, cap);
#endif
}

static void web_models_free(void) {
  int32_t i;
  for (i = 0; i < g_web.n_models; i++) {
    TKMEM_FREE(g_web.models[i].provider);
    TKMEM_FREE(g_web.models[i].id);
    TKMEM_FREE(g_web.models[i].label);
  }
  g_web.n_models = 0;
}

static void web_levels_free(void) {
  int32_t i;
  for (i = 0; i < g_web.n_levels; i++) {
    TKMEM_FREE(g_web.levels[i]);
  }
  g_web.n_levels = 0;
}

/* ==================== 前向声明 ==================== */

static void web_relayout(void);
static void web_rebuild_sessions_ui(void);
static void web_rebuild_chat(void);
static void web_subscribe_session(const char* cwd, const char* session_path, const char* title,
                                  const char* proj_name, const char* host_id, int64_t from_seq);
static void web_fetch_sessions(void);
static void web_picker_close(void);

/* ==================== 矢量单色线框图标（与桌面端同源视觉） ==================== */

enum {
  WICON_REFRESH = 1,
  WICON_MONITOR = 2,
  WICON_LINK = 3,
  WICON_SEARCH = 4,
  WICON_SERVER = 5,
  WICON_CLIP = 6,
  WICON_SEND = 7,
};

static void web_draw_icon(canvas_t* c, int32_t kind, float_t cx, float_t cy, float_t sz,
                          color_t col, float_t lw) {
  vgcanvas_t* vg = (c != NULL) ? canvas_get_vgcanvas(c) : NULL;
  float_t h = sz * 0.5f;
  if (vg == NULL) return;
  vgcanvas_save(vg);
  vgcanvas_translate(vg, (float_t)c->ox, (float_t)c->oy);
  vgcanvas_set_antialias(vg, TRUE);
  vgcanvas_set_stroke_color(vg, col);
  vgcanvas_set_fill_color(vg, col);
  vgcanvas_set_line_width(vg, lw);
  vgcanvas_set_line_cap(vg, "round");
  vgcanvas_set_line_join(vg, "round");
  switch (kind) {
    case WICON_REFRESH: {
      float_t r = h * 0.78f;
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx, cy, r, -2.55f, -0.35f, FALSE);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx + r * 0.96f, cy - r * 0.80f);
      vgcanvas_line_to(vg, cx + r * 0.94f, cy - r * 0.28f);
      vgcanvas_line_to(vg, cx + r * 0.44f, cy - r * 0.32f);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, cx, cy, r, 0.58f, 2.78f, FALSE);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx - r * 0.96f, cy + r * 0.80f);
      vgcanvas_line_to(vg, cx - r * 0.94f, cy + r * 0.28f);
      vgcanvas_line_to(vg, cx - r * 0.44f, cy + r * 0.32f);
      vgcanvas_stroke(vg);
      break;
    }
    case WICON_MONITOR: {
      float_t rw = sz * 0.88f, rh = sz * 0.58f;
      float_t x0 = cx - rw * 0.5f, y0 = cy - h * 0.72f;
      vgcanvas_begin_path(vg);
      vgcanvas_rounded_rect(vg, x0, y0, rw, rh, 2.0f);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx, y0 + rh);
      vgcanvas_line_to(vg, cx, cy + h * 0.76f);
      vgcanvas_move_to(vg, cx - h * 0.46f, cy + h * 0.76f);
      vgcanvas_line_to(vg, cx + h * 0.46f, cy + h * 0.76f);
      vgcanvas_stroke(vg);
      break;
    }
    case WICON_LINK: {
      float_t r = h * 0.36f;
      vgcanvas_save(vg);
      vgcanvas_translate(vg, cx, cy);
      vgcanvas_rotate(vg, -0.78f);
      vgcanvas_begin_path(vg);
      vgcanvas_rounded_rect(vg, -h * 0.92f, -r, h * 0.96f, r * 2.0f, r);
      vgcanvas_rounded_rect(vg, -h * 0.04f, -r, h * 0.96f, r * 2.0f, r);
      vgcanvas_stroke(vg);
      vgcanvas_restore(vg);
      break;
    }
    case WICON_SEARCH: {
      float_t r = h * 0.62f;
      float_t ox = cx - h * 0.14f, oy = cy - h * 0.14f;
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, ox, oy, r, 0.0f, 6.283185f, FALSE);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, ox + r * 0.72f, oy + r * 0.72f);
      vgcanvas_line_to(vg, cx + h * 0.78f, cy + h * 0.78f);
      vgcanvas_stroke(vg);
      break;
    }
    case WICON_SERVER: {
      float_t rw = sz * 0.86f, rh = sz * 0.36f;
      float_t x0 = cx - rw * 0.5f;
      float_t y0 = cy - rh - sz * 0.06f;
      float_t y1 = cy + sz * 0.06f;
      vgcanvas_begin_path(vg);
      vgcanvas_rounded_rect(vg, x0, y0, rw, rh, 1.8f);
      vgcanvas_rounded_rect(vg, x0, y1, rw, rh, 1.8f);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_arc(vg, x0 + rw * 0.24f, y0 + rh * 0.5f, 1.0f, 0.0f, 6.283185f, FALSE);
      vgcanvas_arc(vg, x0 + rw * 0.24f, y1 + rh * 0.5f, 1.0f, 0.0f, 6.283185f, FALSE);
      vgcanvas_fill(vg);
      break;
    }
    case WICON_CLIP: {
      float_t r = h * 0.34f;
      vgcanvas_save(vg);
      vgcanvas_translate(vg, cx, cy);
      vgcanvas_rotate(vg, -0.78f);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, -h * 0.55f, -r);
      vgcanvas_line_to(vg, h * 0.45f, -r);
      vgcanvas_arc(vg, h * 0.45f, 0.0f, r, -1.5708f, 1.5708f, FALSE);
      vgcanvas_line_to(vg, -h * 0.35f, r);
      vgcanvas_arc(vg, -h * 0.35f, r * 0.35f, r * 0.65f, 1.5708f, 4.7124f, FALSE);
      vgcanvas_line_to(vg, h * 0.25f, -r * 0.3f);
      vgcanvas_stroke(vg);
      vgcanvas_restore(vg);
      break;
    }
    case WICON_SEND: {
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx - h * 0.85f, cy - h * 0.62f);
      vgcanvas_line_to(vg, cx + h * 0.90f, cy);
      vgcanvas_line_to(vg, cx - h * 0.85f, cy + h * 0.62f);
      vgcanvas_line_to(vg, cx - h * 0.48f, cy);
      vgcanvas_close_path(vg);
      vgcanvas_stroke(vg);
      vgcanvas_begin_path(vg);
      vgcanvas_move_to(vg, cx - h * 0.48f, cy);
      vgcanvas_line_to(vg, cx + h * 0.25f, cy);
      vgcanvas_stroke(vg);
      break;
    }
    default:
      break;
  }
  vgcanvas_restore(vg);
}

static ret_t on_web_rail_icon_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  int32_t kind = (int32_t)(intptr_t)ctx;
  if (pe == NULL || pe->c == NULL || w == NULL) return RET_OK;
  {
    bool_t hot = (w->state != NULL && (tk_str_eq(w->state, WIDGET_STATE_OVER) ||
                                       tk_str_eq(w->state, WIDGET_STATE_PRESSED)));
    color_t col = hot ? color_init(0xF0, 0xF6, 0xFC, 0xFF) : color_init(0x8B, 0x94, 0x9E, 0xFF);
    web_draw_icon(pe->c, kind, (float_t)w->w * 0.5f, (float_t)w->h * 0.5f, 17.0f, col, 1.5f);
  }
  return RET_OK;
}

static ret_t on_web_filter_icon_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  (void)ctx;
  if (pe == NULL || pe->c == NULL || w == NULL) return RET_OK;
  web_draw_icon(pe->c, WICON_SEARCH, 15.0f, (float_t)w->h * 0.5f, 13.0f,
                color_init(0x6E, 0x76, 0x81, 0xFF), 1.35f);
  return RET_OK;
}

static ret_t on_web_server_icon_paint(void* ctx, event_t* e) {
  paint_event_t* pe = paint_event_cast(e);
  widget_t* w = (e != NULL) ? WIDGET(e->target) : NULL;
  bool_t online = ((intptr_t)ctx != 0) ? TRUE : FALSE;
  if (pe == NULL || pe->c == NULL || w == NULL) return RET_OK;
  web_draw_icon(pe->c, WICON_SERVER, (float_t)w->w * 0.5f, (float_t)w->h * 0.5f, 13.0f,
                online ? color_init(0x2D, 0xD4, 0xBF, 0xFF) : color_init(0xF8, 0x71, 0x71, 0xFF),
                1.25f);
  return RET_OK;
}

/* ==================== 状态同步与响应式布局 ==================== */

static void web_update_header(void) {
  char st[128];
  char mode_buf[96];
  char sess_hdr[280];
  const char* state_style = "hdr_pill_off";
  const char* sess_name =
      (g_web.cur_title != NULL && g_web.cur_title[0] != '\0')
          ? g_web.cur_title
          : ((g_web.cur_session != NULL && g_web.cur_session[0] != '\0')
                 ? dir_basename(g_web.cur_session)
                 : "");
  const char* proj_name =
      (g_web.cur_proj_name != NULL && g_web.cur_proj_name[0] != '\0')
          ? g_web.cur_proj_name
          : ((g_web.cur_cwd != NULL && g_web.cur_cwd[0] != '\0') ? dir_basename(g_web.cur_cwd)
                                                                 : "No session open");
  if (g_web.cur_host_id != NULL && g_web.cur_host_id[0] != '\0') {
    if (sess_name[0] != '\0') {
      tk_snprintf(sess_hdr, sizeof(sess_hdr), "\xe2\x80\xba  %s  \xe2\x80\xba  %s",
                  g_web.cur_host_id, sess_name);
    } else {
      tk_snprintf(sess_hdr, sizeof(sess_hdr), "\xe2\x80\xba  %s", g_web.cur_host_id);
    }
  } else if (sess_name[0] != '\0') {
    tk_snprintf(sess_hdr, sizeof(sess_hdr), "\xe2\x80\xba  %s", sess_name);
  } else {
    sess_hdr[0] = '\0';
  }

  /* 桌面顶栏文案与胶囊样式 */
  set_label_text(g_web.lb_project, proj_name);
  set_label_text(g_web.lb_session, sess_hdr);
  if (g_web.lb_usage != NULL) {
    widget_use_style(g_web.lb_usage, "hdr_pill");
    set_label_text(g_web.lb_usage, g_web.cur_usage_text);
  }
  if (g_web.sub_conn == NULL) {
    if (g_web.cur_session != NULL && g_web.cur_session[0] != '\0') {
      tk_snprintf(st, sizeof(st), "\xe2\x97\x8f Disconnected");
    } else {
      tk_snprintf(st, sizeof(st), "\xe2\x97\x8f Not connected");
    }
    state_style = "hdr_pill_off";
  } else if (!g_web.sub_hello_ok) {
    tk_snprintf(st, sizeof(st), "\xe2\x97\x8f Connecting...");
    state_style = "hdr_pill";
  } else if (g_web.streaming) {
    tk_snprintf(st, sizeof(st), "\xe2\x97\x8f running");
    state_style = "hdr_pill_run";
  } else {
    tk_snprintf(st, sizeof(st), "\xe2\x97\x8f ready");
    state_style = "hdr_pill_ready";
  }
  if (g_web.lb_state != NULL) {
    widget_use_style(g_web.lb_state, state_style);
    set_label_text(g_web.lb_state, st);
  }

  /* 桌面输入条底部 chip 文案 */
  set_label_text(g_web.btn_model,
                 g_web.cur_model_label[0] != '\0' ? g_web.cur_model_label : "Model");
  set_label_text(g_web.btn_thinking,
                 g_web.cur_thinking_level[0] != '\0' ? g_web.cur_thinking_level : "Thinking");
  if (g_web.sub_conn == NULL) {
    tk_snprintf(mode_buf, sizeof(mode_buf), "disconnected");
  } else if (g_web.streaming) {
    tk_snprintf(mode_buf, sizeof(mode_buf), "working · seq=%lld", (long long)g_web.hub_seq);
  } else {
    tk_snprintf(mode_buf, sizeof(mode_buf), "idle · seq=%lld", (long long)g_web.hub_seq);
  }
  set_label_text(g_web.lb_mode, mode_buf);

  /* 手机顶栏文案 */
  if (g_web.view == VIEW_CHAT) {
    const char* hpref =
        (g_web.cur_host_id != NULL && g_web.cur_host_id[0] != '\0') ? g_web.cur_host_id : NULL;
    set_label_text(g_web.hdr_title, sess_name[0] != '\0' ? sess_name : proj_name);
    if (g_web.sub_conn == NULL) {
      if (hpref != NULL)
        tk_snprintf(st, sizeof(st), "%s · disconnected (seq=%lld)", hpref, (long long)g_web.hub_seq);
      else
        tk_snprintf(st, sizeof(st), "disconnected (seq=%lld)", (long long)g_web.hub_seq);
    } else if (!g_web.sub_hello_ok) {
      if (hpref != NULL) tk_snprintf(st, sizeof(st), "%s · connecting...", hpref);
      else tk_snprintf(st, sizeof(st), "connecting...");
    } else if (g_web.streaming) {
      if (hpref != NULL)
        tk_snprintf(st, sizeof(st), "%s · working · seq=%lld", hpref, (long long)g_web.hub_seq);
      else
        tk_snprintf(st, sizeof(st), "working · seq=%lld", (long long)g_web.hub_seq);
    } else {
      if (hpref != NULL)
        tk_snprintf(st, sizeof(st), "%s · ready · seq=%lld", hpref, (long long)g_web.hub_seq);
      else
        tk_snprintf(st, sizeof(st), "ready · seq=%lld", (long long)g_web.hub_seq);
    }
    set_label_text(g_web.hdr_status, st);
  } else if (g_web.view == VIEW_SESSIONS) {
    set_label_text(g_web.hdr_title, "Sessions");
    set_label_text(g_web.hdr_status, g_web.hub_url);
  } else {
    set_label_text(g_web.hdr_title, "piGui Mobile (WASM)");
    set_label_text(g_web.hdr_status, "WebSocket + AES-256-GCM");
  }

  if (g_web.btn_reconn != NULL) {
    set_label_text(g_web.btn_reconn, g_web.view == VIEW_SESSIONS ? "Refresh" : "Reconnect");
  }
  if (g_web.btn_stop != NULL) {
    widget_set_enable(g_web.btn_stop, g_web.streaming);
    widget_set_sensitive(g_web.btn_stop, g_web.streaming);
    widget_set_visible(g_web.btn_stop, g_web.streaming);
  }
  if (g_web.btn_desk_reconn != NULL) {
    bool_t show_reconn = (g_web.cur_session != NULL && g_web.cur_session[0] != '\0' &&
                          g_web.sub_conn == NULL)
                             ? TRUE
                             : FALSE;
    set_vis_sens(g_web.btn_desk_reconn, show_reconn);
  }
  web_relayout();
}

static void web_set_view(web_view_t v) {
  g_web.view = v;
  if (v == VIEW_CONNECT) {
    g_web.connect_modal_open = TRUE;
  } else {
    g_web.connect_modal_open = FALSE;
  }
  if (input_method() != NULL) {
    input_method_request(input_method(), NULL);
  }
  web_update_header();
  if (g_web.win != NULL) widget_invalidate_force(g_web.win, NULL);
}

static void web_relayout(void) {
  int32_t w, h;
  bool_t desk;
  if (g_web.win == NULL) return;
  w = g_web.win->w > 0 ? g_web.win->w : 420;
  h = g_web.win->h > 0 ? g_web.win->h : 720;
  desk = (w >= WEB_DESKTOP_MIN_W) ? TRUE : FALSE;

  if (desk) {
    /* ==================== 宽屏桌面同款布局 ==================== */
    int32_t rail_w = 56;
    int32_t side_w = tk_max(270, tk_min(320, (w * 24) / 100));
    int32_t cw = tk_max(320, w - rail_w - side_w);
    int32_t hdr_h = 52;
    int32_t att_h = g_web.n_attaches > 0 ? 46 : 0;
    int32_t comp_h = 132 + att_h;
    int32_t comp_pad_x = 24;
    int32_t comp_w = tk_min(tk_max(320, cw - 2 * comp_pad_x), 1180);
    int32_t comp_x = (cw - comp_w) / 2;
    int32_t comp_y = h - comp_h - 12;
    int32_t undo_h = g_web.undo_visible ? 36 : 0;

    set_vis_sens(g_web.mobile_hdr, FALSE);
    set_vis_sens(g_web.rail, TRUE);
    set_vis_sens(g_web.sidebar, TRUE);
    set_vis_sens(g_web.content, TRUE);
    set_vis_sens(g_web.desk_hdr, TRUE);
    set_vis_sens(g_web.lb_side_title, TRUE);

    /* 左图标栏 */
    widget_move_resize(g_web.rail, 0, 0, rail_w, h);
    if (g_web.btn_rail_refresh != NULL) widget_move_resize(g_web.btn_rail_refresh, 8, 14, 40, 32);
    if (g_web.btn_rail_hub != NULL) widget_move_resize(g_web.btn_rail_hub, 8, 52, 40, 32);
    if (g_web.btn_rail_reconn != NULL)
      widget_move_resize(g_web.btn_rail_reconn, 8, tk_max(96, h - 46), 40, 32);

    /* 侧栏 */
    widget_move_resize(g_web.sidebar, rail_w, 0, side_w, h);
    if (g_web.lb_side_title != NULL) widget_move_resize(g_web.lb_side_title, 16, 14, side_w - 32, 28);
    if (g_web.ed_filter != NULL) widget_move_resize(g_web.ed_filter, 14, 50, side_w - 28, 34);
    if (g_web.sv_sessions != NULL)
      widget_move_resize(g_web.sv_sessions, 0, 94, side_w, tk_max(80, h - 122 - undo_h));
    if (g_web.undo_bar != NULL) {
      set_vis_sens(g_web.undo_bar, g_web.undo_visible);
      if (g_web.undo_visible) {
        int32_t uw = side_w - 20;
        widget_move_resize(g_web.undo_bar, 10, h - 26 - undo_h, uw, 32);
        if (g_web.btn_undo != NULL) widget_move_resize(g_web.btn_undo, uw - 62, 3, 56, 26);
        if (g_web.lb_undo != NULL) widget_move_resize(g_web.lb_undo, 8, 0, tk_max(40, uw - 74), 32);
      }
    }
    if (g_web.lb_side_foot != NULL) widget_move_resize(g_web.lb_side_foot, 16, h - 24, side_w - 32, 20);

    /* 右主内容区 */
    widget_move_resize(g_web.content, rail_w + side_w, 0, cw, h);
    widget_move_resize(g_web.desk_hdr, 0, 0, cw, hdr_h);
    {
      int32_t right_x = cw - 18;
      int32_t pill_h = 26;
      int32_t pill_y = (hdr_h - pill_h) / 2;
      int32_t state_w = tk_min(170, web_btn_pref_w(g_web.lb_state, 88) + 8);
      int32_t usage_w = (g_web.cur_usage_text[0] != '\0')
                            ? tk_min(240, web_btn_pref_w(g_web.lb_usage, 118) + 8)
                            : 0;
      int32_t proj_w = tk_min(220, web_btn_pref_w(g_web.lb_project, 88));
      if (g_web.btn_desk_reconn != NULL && g_web.btn_desk_reconn->visible) {
        int32_t rw = web_btn_pref_w(g_web.btn_desk_reconn, 84);
        right_x -= rw;
        widget_move_resize(g_web.btn_desk_reconn, right_x, (hdr_h - 28) / 2, rw, 28);
        right_x -= 8;
      }
      right_x -= state_w;
      if (g_web.lb_state != NULL) widget_move_resize(g_web.lb_state, right_x, pill_y, state_w, pill_h);
      if (usage_w > 0 && right_x - usage_w - 12 > 18 + proj_w + 40) {
        right_x -= usage_w + 8;
        set_vis_sens(g_web.lb_usage, TRUE);
        widget_move_resize(g_web.lb_usage, right_x, pill_y, usage_w, pill_h);
      } else {
        set_vis_sens(g_web.lb_usage, FALSE);
      }
      if (g_web.lb_project != NULL) widget_move_resize(g_web.lb_project, 18, 0, proj_w, hdr_h);
      if (g_web.lb_session != NULL) {
        int32_t sx = 18 + proj_w + 6;
        int32_t sw = right_x - sx - 10;
        if (sw > 40) {
          set_vis_sens(g_web.lb_session, TRUE);
          widget_move_resize(g_web.lb_session, sx, 0, sw, hdr_h);
        } else {
          set_vis_sens(g_web.lb_session, FALSE);
        }
      }
    }

    if (g_web.sv_chat != NULL) {
      scroll_view_set_yslidable(g_web.sv_chat, FALSE);
      widget_move_resize(g_web.sv_chat, 0, hdr_h, cw, tk_max(80, comp_y - hdr_h - 10));
    }

    /* 桌面同款输入卡片（可选附件条 + 多行输入 + Model + Thinking + Attach + 状态 + Stop + Send） */
    widget_use_style(g_web.composer, "composer");
    widget_move_resize(g_web.composer, comp_x, comp_y, comp_w, comp_h);
    if (g_web.att_bar != NULL) {
      set_vis_sens(g_web.att_bar, att_h > 0);
      if (att_h > 0) widget_move_resize(g_web.att_bar, 12, 8, comp_w - 24, 40);
    }
    if (g_web.ed_input != NULL) {
      widget_use_style(g_web.ed_input, "default");
      widget_set_style_str(g_web.ed_input, "normal:bg_color", "#00000000");
      widget_set_style_str(g_web.ed_input, "normal:border_color", "#00000000");
      widget_move_resize(g_web.ed_input, 12, 8 + att_h, comp_w - 24, 68);
      mledit_set_tips(g_web.ed_input, "Type a message  ·  Enter sends  ·  Shift+Enter newline");
    }
    {
      int32_t row_y = 86 + att_h;
      int32_t btn_w = tk_max(web_btn_pref_w(g_web.btn_send, 76), web_btn_pref_w(g_web.btn_stop, 76));
      int32_t send_x = comp_w - 12 - btn_w;
      int32_t stop_x = send_x - 8 - btn_w;
      int32_t left_lim = stop_x - 14;
      int32_t model_w = tk_min(260, tk_max(110, (comp_w - 24) / 3));
      int32_t think_w = tk_max(84, tk_min(132, web_btn_pref_w(g_web.btn_thinking, 88)));
      int32_t att_w = web_btn_pref_w(g_web.btn_attach, 68);
      int32_t think_x, att_x, mode_x, mode_w;
      if (model_w > left_lim - 12) model_w = tk_max(80, left_lim - 12);
      think_x = 12 + model_w + 8;
      if (think_x + think_w > left_lim) think_w = tk_max(60, left_lim - think_x);
      att_x = think_x + think_w + 8;
      mode_x = att_x + att_w + 10;
      mode_w = left_lim - mode_x;

      widget_move_resize(g_web.btn_send, send_x, row_y, btn_w, 38);
      widget_move_resize(g_web.btn_stop, stop_x, row_y, btn_w, 38);
      set_vis_sens(g_web.btn_model, TRUE);
      widget_move_resize(g_web.btn_model, 12, row_y + 3, model_w, 32);
      set_vis_sens(g_web.btn_thinking, think_w >= 60);
      if (think_w >= 60) widget_move_resize(g_web.btn_thinking, think_x, row_y + 3, think_w, 32);
      set_vis_sens(g_web.btn_attach, att_x + att_w <= left_lim + 6);
      if (att_x + att_w <= left_lim + 6) widget_move_resize(g_web.btn_attach, att_x, row_y + 3, att_w, 32);
      set_vis_sens(g_web.btn_copy_text, FALSE);
      set_vis_sens(g_web.lb_mode, mode_w >= 70);
      if (mode_w >= 70) widget_move_resize(g_web.lb_mode, mode_x, row_y + 6, mode_w, 26);
    }

    /* 连接浮层：桌面模式居中卡片（未连或用户点击 🖥 时弹出） */
    {
      bool_t show_conn = (g_web.connect_modal_open || (!g_web.has_connected_once && g_web.view == VIEW_CONNECT));
      set_vis_sens(g_web.panel_connect, show_conn);
      if (show_conn) {
        int32_t card_w = tk_min(460, w - 40);
        int32_t card_h = 356;
        int32_t card_x = (w - card_w) / 2;
        int32_t card_y = (h - card_h) / 2;
        int32_t fw = card_w - 40;
        widget_move_resize(g_web.panel_connect, 0, 0, w, h);
        style_bg(g_web.panel_connect, "#00000099");
        widget_move_resize(g_web.connect_card, card_x, card_y, card_w, card_h);
        widget_use_style(g_web.connect_card, "composer");
        set_vis_sens(g_web.lb_conn_title, TRUE);
        widget_move_resize(g_web.lb_conn_title, 20, 16, fw, 26);
        widget_move_resize(g_web.lb_url, 20, 52, fw, 20);
        widget_move_resize(g_web.ed_url, 20, 76, fw, 38);
        widget_move_resize(g_web.lb_token, 20, 124, fw, 20);
        widget_move_resize(g_web.ed_token, 20, 148, fw, 38);
        if (g_web.has_connected_once) {
          int32_t cancel_w = web_btn_pref_w(g_web.btn_conn_cancel, 92);
          int32_t conn_w = tk_max(140, fw - cancel_w - 10);
          set_vis_sens(g_web.btn_conn_cancel, TRUE);
          widget_move_resize(g_web.btn_conn_cancel, 20, 202, cancel_w, 40);
          widget_move_resize(g_web.btn_connect, 20 + cancel_w + 10, 202, conn_w, 40);
        } else {
          set_vis_sens(g_web.btn_conn_cancel, FALSE);
          widget_move_resize(g_web.btn_connect, 20, 202, fw, 40);
        }
        widget_move_resize(g_web.btn_scan_qr, 20, 252, fw, 38);
        widget_move_resize(g_web.lb_conn_err, 20, 298, fw, 46);
      }
    }
  } else {
    /* ==================== 窄屏手机自适应布局 ==================== */
    int32_t hdr_h = 52;
    int32_t bar_h = 96;
    int32_t title_x = 14;
    int32_t right_edge = w - 12;

    set_vis_sens(g_web.rail, FALSE);
    set_vis_sens(g_web.desk_hdr, FALSE);
    set_vis_sens(g_web.mobile_hdr, TRUE);
    set_vis_sens(g_web.lb_side_title, FALSE);
    set_vis_sens(g_web.lb_conn_title, FALSE);
    set_vis_sens(g_web.btn_conn_cancel, FALSE);

    widget_move_resize(g_web.mobile_hdr, 0, 0, w, hdr_h);
    {
      bool_t show_back = (g_web.view != VIEW_CONNECT);
      bool_t show_reconn = (g_web.view == VIEW_SESSIONS || g_web.view == VIEW_CHAT);
      set_vis_sens(g_web.btn_back, show_back);
      set_vis_sens(g_web.btn_reconn, show_reconn);
      if (show_back) {
        int32_t bw = web_btn_pref_w(g_web.btn_back, 68);
        widget_move_resize(g_web.btn_back, 8, 10, bw, 32);
        title_x = 8 + bw + 10;
      }
      if (show_reconn) {
        int32_t rw = web_btn_pref_w(g_web.btn_reconn, 76);
        widget_move_resize(g_web.btn_reconn, w - 8 - rw, 10, rw, 32);
        right_edge = w - 8 - rw - 8;
      }
      widget_move_resize(g_web.hdr_title, title_x, 4, tk_max(60, right_edge - title_x), 24);
      widget_move_resize(g_web.hdr_status, title_x, 27, tk_max(60, right_edge - title_x), 20);
    }

    /* VIEW_CONNECT */
    set_vis_sens(g_web.panel_connect, g_web.view == VIEW_CONNECT);
    if (g_web.view == VIEW_CONNECT) {
      int32_t body_h = tk_max(200, h - hdr_h);
      int32_t fw = tk_min(w - 36, 480);
      int32_t fx = (w - fw) / 2;
      if (fw < 200) {
        fw = tk_max(160, w - 20);
        fx = (w - fw) / 2;
      }
      widget_move_resize(g_web.panel_connect, 0, hdr_h, w, body_h);
      style_bg(g_web.panel_connect, "#0D1117");
      widget_move_resize(g_web.connect_card, 0, 0, w, body_h);
      style_bg(g_web.connect_card, "#0D1117");
      widget_set_style_str(g_web.connect_card, "normal:border_color", "#00000000");
      widget_move_resize(g_web.lb_url, fx, 24, fw, 22);
      widget_move_resize(g_web.ed_url, fx, 50, fw, 38);
      widget_move_resize(g_web.lb_token, fx, 104, fw, 22);
      widget_move_resize(g_web.ed_token, fx, 130, fw, 38);
      widget_move_resize(g_web.btn_connect, fx, 188, fw, 42);
      widget_move_resize(g_web.btn_scan_qr, fx, 242, fw, 40);
      widget_move_resize(g_web.lb_conn_err, fx, 294, fw, 52);
    }

    /* VIEW_SESSIONS */
    set_vis_sens(g_web.sidebar, g_web.view == VIEW_SESSIONS);
    if (g_web.view == VIEW_SESSIONS) {
      int32_t body_h = tk_max(120, h - hdr_h);
      int32_t undo_h = g_web.undo_visible ? 36 : 0;
      widget_move_resize(g_web.sidebar, 0, hdr_h, w, body_h);
      if (g_web.ed_filter != NULL) widget_move_resize(g_web.ed_filter, 12, 10, w - 24, 34);
      if (g_web.sv_sessions != NULL)
        widget_move_resize(g_web.sv_sessions, 0, 52, w, tk_max(60, body_h - 76 - undo_h));
      if (g_web.undo_bar != NULL) {
        set_vis_sens(g_web.undo_bar, g_web.undo_visible);
        if (g_web.undo_visible) {
          int32_t uw = w - 24;
          widget_move_resize(g_web.undo_bar, 12, body_h - 24 - undo_h, uw, 32);
          if (g_web.btn_undo != NULL) widget_move_resize(g_web.btn_undo, uw - 62, 3, 56, 26);
          if (g_web.lb_undo != NULL) widget_move_resize(g_web.lb_undo, 8, 0, tk_max(40, uw - 74), 32);
        }
      }
      if (g_web.lb_side_foot != NULL) widget_move_resize(g_web.lb_side_foot, 14, body_h - 22, w - 28, 18);
    }

    /* VIEW_CHAT */
    set_vis_sens(g_web.content, g_web.view == VIEW_CHAT);
    if (g_web.view == VIEW_CHAT) {
      int32_t att_h = g_web.n_attaches > 0 ? 44 : 0;
      int32_t total_bar_h = bar_h + att_h;
      int32_t body_h = tk_max(120, h - hdr_h);
      int32_t sv_h = tk_max(60, body_h - total_bar_h);
      int32_t stop_w = web_btn_pref_w(g_web.btn_stop, 54);
      int32_t send_w = web_btn_pref_w(g_web.btn_send, 62);
      int32_t stop_x = w - 8 - stop_w;
      int32_t send_x = stop_x - 6 - send_w;
      int32_t ed_w = tk_max(80, send_x - 8 - 8);
      int32_t copy_w = web_btn_pref_w(g_web.btn_copy_text, 54);
      int32_t att_bw = web_btn_pref_w(g_web.btn_attach, 54);
      int32_t think_w = tk_max(66, tk_min(96, web_btn_pref_w(g_web.btn_thinking, 70)));
      int32_t model_w = tk_max(72, w - 16 - 6 - think_w - 6 - att_bw - 6 - copy_w);
      widget_move_resize(g_web.content, 0, hdr_h, w, body_h);
      scroll_view_set_yslidable(g_web.sv_chat, TRUE);
      widget_move_resize(g_web.sv_chat, 0, 0, w, sv_h);
      widget_use_style(g_web.composer, "header");
      widget_move_resize(g_web.composer, 0, sv_h, w, total_bar_h);
      if (g_web.att_bar != NULL) {
        set_vis_sens(g_web.att_bar, att_h > 0);
        if (att_h > 0) widget_move_resize(g_web.att_bar, 8, 6, w - 16, 38);
      }
      /* 上排：Model + Thinking + Attach + Select */
      set_vis_sens(g_web.btn_model, TRUE);
      set_vis_sens(g_web.btn_thinking, TRUE);
      set_vis_sens(g_web.btn_attach, TRUE);
      set_vis_sens(g_web.btn_copy_text, TRUE);
      set_vis_sens(g_web.lb_mode, FALSE);
      widget_move_resize(g_web.btn_model, 8, 8 + att_h, model_w, 30);
      widget_move_resize(g_web.btn_thinking, 8 + model_w + 6, 8 + att_h, think_w, 30);
      widget_move_resize(g_web.btn_attach, 8 + model_w + 6 + think_w + 6, 8 + att_h, att_bw, 30);
      widget_move_resize(g_web.btn_copy_text, w - 8 - copy_w, 8 + att_h, copy_w, 30);
      /* 下排：输入框 + Send + Stop */
      style_bg(g_web.ed_input, "#0D1117");
      widget_set_style_str(g_web.ed_input, "normal:border_color", "#2B3648");
      widget_set_style_int(g_web.ed_input, "normal:round_radius", 6);
      widget_move_resize(g_web.ed_input, 8, 46 + att_h, ed_w, 38);
      mledit_set_tips(g_web.ed_input, "Message...");
      widget_move_resize(g_web.btn_send, send_x, 46 + att_h, send_w, 38);
      widget_move_resize(g_web.btn_stop, stop_x, 46 + att_h, stop_w, 38);
    }
  }

  /* @ 文件补全浮层定位在输入区正上方 */
  if (g_web.mention_popup != NULL) {
    set_vis_sens(g_web.mention_popup, g_web.mention_open && g_web.mention_sugs_n > 0);
    if (g_web.mention_open && g_web.mention_sugs_n > 0 && g_web.composer != NULL &&
        g_web.content != NULL) {
      int32_t rows = tk_min(7, g_web.mention_sugs_n);
      int32_t ph = rows * 30 + 8;
      int32_t pw = tk_min(460, tk_max(240, g_web.composer->w - 24));
      int32_t px = g_web.content->x + g_web.composer->x + 12;
      int32_t py = g_web.content->y + g_web.composer->y - ph - 6;
      if (py < 8) py = 8;
      if (px + pw > w - 8) px = tk_max(8, w - pw - 8);
      widget_move_resize(g_web.mention_popup, px, py, pw, ph);
      if (g_web.mention_sv != NULL) widget_move_resize(g_web.mention_sv, 4, 4, pw - 8, ph - 8);
    }
  }

  /* 模型 / 思考选择器浮层 */
  if (g_web.panel_picker != NULL && g_web.picker_kind != WPICK_NONE) {
    int32_t cw = tk_min(420, w - 32);
    int32_t ch = tk_min(420, h - 64);
    int32_t cx = (w - cw) / 2;
    int32_t cy = (h - ch) / 2;
    int32_t close_w = web_btn_pref_w(g_web.btn_picker_close, 88);
    widget_move_resize(g_web.panel_picker, 0, 0, w, h);
    widget_move_resize(g_web.picker_card, cx, cy, cw, ch);
    widget_move_resize(g_web.lb_picker_title, 18, 14, cw - 36, 26);
    widget_move_resize(g_web.sv_picker, 12, 48, cw - 24, ch - 104);
    widget_move_resize(g_web.btn_picker_close, cw - 16 - close_w, ch - 48, close_w, 34);
  }

  if (desk != g_web.last_is_desktop || w != g_web.last_win_w || h != g_web.last_win_h) {
    g_web.last_is_desktop = desk;
    g_web.last_win_w = w;
    g_web.last_win_h = h;
    if (g_web.sv_chat != NULL && g_web.sv_chat->w > 0) {
      chat_set_width(&(g_web.chat), g_web.sv_chat->w);
      g_web.chat_need_rebuild = TRUE;
      g_web.chat_dirty = TRUE;
    }
  }
}

static ret_t web_on_scroll_wheel(void* ctx, event_t* e) {
  wheel_event_t* w = (wheel_event_t*)e;
  widget_t* sv = WIDGET(ctx);
  int32_t step = 72;
  int32_t off = 0;
  int32_t max_off = 0;
  if (sv == NULL || w == NULL || w->dy == 0) return RET_OK;
  max_off = tk_max(0, (int32_t)SCROLL_VIEW(sv)->virtual_h - sv->h);
  if (max_off <= 0) return RET_OK;
  off = (int32_t)SCROLL_VIEW(sv)->yoffset;
  off += (w->dy > 0 ? -step : step);
  off = tk_max(0, tk_min(off, max_off));
  scroll_view_set_offset(sv, 0, off);
  if (sv == g_web.sv_chat) {
    g_web.chat.follow = (off >= max_off - 4) ? TRUE : FALSE;
  }
  widget_invalidate_force(sv, NULL);
  return RET_STOP;
}

static ret_t web_on_chat_scroll_end(void* ctx, event_t* e) {
  widget_t* sv = WIDGET(ctx);
  int32_t max_off;
  int32_t off;
  (void)e;
  if (sv == NULL) return RET_OK;
  max_off = tk_max(0, (int32_t)SCROLL_VIEW(sv)->virtual_h - sv->h);
  off = (int32_t)SCROLL_VIEW(sv)->yoffset;
  g_web.chat.follow = (off >= max_off - 4) ? TRUE : FALSE;
  return RET_OK;
}

/* ==================== 移动端长按选取文字 + 原生 HTML 选择复制浮层 ==================== */

static void web_open_text_overlay(const char* text) {
  if (text == NULL || text[0] == '\0') return;
#ifdef __EMSCRIPTEN__
  EM_ASM(
      {
        if (window.__piGuiTextSel && typeof window.__piGuiTextSel.open === 'function') {
          window.__piGuiTextSel.open(UTF8ToString($0));
        }
      },
      text);
#endif
}

static char* web_build_transcript_text(void) {
  sb_t out;
  int32_t i;
  char* res = NULL;
  sb_init(&out);
  for (i = 0; i < g_web.tr.n; i++) {
    item_t* it = g_web.tr.v[i];
    const char* txt;
    if (it == NULL) continue;
    txt = sb_str(&(it->text));
    if (txt[0] == '\0') continue;
    if (out.len > 0) sb_append(&out, "\n\n---\n\n");
    if (it->type == IT_USER) sb_append(&out, "[User]\n");
    else if (it->type == IT_ASSISTANT) sb_append(&out, "[Assistant]\n");
    else if (it->type == IT_THINKING) sb_append(&out, "[Thinking]\n");
    sb_append(&out, txt);
  }
  if (out.len > 0) res = xstrdup(sb_str(&out));
  sb_free(&out);
  return res;
}

static ret_t on_btn_copy_text(void* ctx, event_t* e) {
  char* txt = NULL;
  int32_t i;
  (void)ctx;
  (void)e;
  /* 优先打开最后一条有正文的消息，否则汇总全部会话文字 */
  for (i = g_web.tr.n - 1; i >= 0; i--) {
    item_t* it = g_web.tr.v[i];
    if (it != NULL && (it->type == IT_ASSISTANT || it->type == IT_USER) &&
        sb_str(&(it->text))[0] != '\0') {
      txt = xstrdup(sb_str(&(it->text)));
      break;
    }
  }
  if (txt == NULL) txt = web_build_transcript_text();
  if (txt != NULL) {
    web_open_text_overlay(txt);
    TKMEM_FREE(txt);
  }
  return RET_STOP;
}

static uint32_t s_lp_timer = TK_INVALID_ID;
static int32_t s_lp_x = 0;
static int32_t s_lp_y = 0;
static bool_t s_lp_active = FALSE;

static void lp_cancel(void) {
  s_lp_active = FALSE;
  if (s_lp_timer != TK_INVALID_ID) {
    timer_remove(s_lp_timer);
    s_lp_timer = TK_INVALID_ID;
  }
}

static ret_t lp_fire_timer(const timer_info_t* info) {
  char* txt;
  (void)info;
  s_lp_timer = TK_INVALID_ID;
  if (!s_lp_active) return RET_REMOVE;
  s_lp_active = FALSE;
  txt = chat_item_text_at(&(g_web.chat), s_lp_x, s_lp_y);
  if (txt == NULL) txt = web_build_transcript_text();
  if (txt != NULL) {
    web_open_text_overlay(txt);
    TKMEM_FREE(txt);
  }
  return RET_REMOVE;
}

static ret_t web_on_chat_lp_down(void* ctx, event_t* e) {
  pointer_event_t* pe = pointer_event_cast(e);
  (void)ctx;
  if (pe == NULL || g_web.sv_chat == NULL || !SCROLL_VIEW(g_web.sv_chat)->yslidable) {
    return RET_OK;
  }
  if ((g_web.panel_picker != NULL && g_web.picker_kind != WPICK_NONE) ||
      (g_web.panel_connect != NULL && g_web.panel_connect->visible)) {
    return RET_OK;
  }
  lp_cancel();
  s_lp_x = (int32_t)pe->x;
  s_lp_y = (int32_t)pe->y;
  s_lp_active = TRUE;
  s_lp_timer = timer_add(lp_fire_timer, NULL, 480);
  return RET_OK;
}

static ret_t web_on_chat_lp_move(void* ctx, event_t* e) {
  pointer_event_t* pe = pointer_event_cast(e);
  (void)ctx;
  if (!s_lp_active || pe == NULL) return RET_OK;
  {
    int32_t dx = (int32_t)pe->x - s_lp_x;
    int32_t dy = (int32_t)pe->y - s_lp_y;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    if (dx > 10 || dy > 10) lp_cancel();
  }
  return RET_OK;
}

static ret_t web_on_chat_lp_up(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  lp_cancel();
  return RET_OK;
}

static ret_t on_win_resize(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  web_relayout();
  web_rebuild_sessions_ui();
  if (g_web.sv_chat != NULL && g_web.sv_chat->w > 0) {
    chat_set_width(&(g_web.chat), g_web.sv_chat->w);
    g_web.chat_need_rebuild = TRUE;
    g_web.chat_dirty = TRUE;
  }
  return RET_OK;
}

/* ==================== 聊天渲染（桌面完整 chat.c 引擎） ==================== */

static void web_on_chat_dirty(void) {
  g_web.chat_dirty = TRUE;
}

static void web_rebuild_chat(void) {
  if (g_web.sv_chat == NULL) return;
  chat_set_width(&(g_web.chat), g_web.sv_chat->w > 0 ? g_web.sv_chat->w : 380);
  chat_rebuild(&(g_web.chat));
  if (g_web.scroll_to_bottom) {
    chat_scroll_to_bottom(&(g_web.chat));
    g_web.scroll_to_bottom = FALSE;
  }
  g_web.chat_need_rebuild = FALSE;
  g_web.chat_dirty = FALSE;
  widget_invalidate_force(g_web.sv_chat, NULL);
}

static ret_t on_card_toggle(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  if (idx >= 0 && idx < g_web.tr.n) {
    g_web.tr.v[idx]->expanded = !g_web.tr.v[idx]->expanded;
    g_web.tr.v[idx]->dirty = TRUE;
    g_web.chat.follow = FALSE;
    chat_layout(&(g_web.chat));
    g_web.chat_dirty = FALSE;
    widget_invalidate_force(g_web.sv_chat, NULL);
  }
  return RET_OK;
}

static ret_t web_chat_timer(const timer_info_t* info) {
  (void)info;
  if ((web_is_desktop() || g_web.view == VIEW_CHAT) && g_web.sv_chat != NULL) {
    if (g_web.chat_need_rebuild) {
      web_rebuild_chat();
    } else if (g_web.chat_dirty) {
      chat_set_width(&(g_web.chat), g_web.sv_chat->w > 0 ? g_web.sv_chat->w : 380);
      chat_layout(&(g_web.chat));
      if (g_web.scroll_to_bottom) {
        chat_scroll_to_bottom(&(g_web.chat));
        g_web.scroll_to_bottom = FALSE;
      }
      g_web.chat_dirty = FALSE;
    }
    if (g_web.streaming) {
      g_web.anim_tick_div++;
      if ((g_web.anim_tick_div & 3) == 0) {
        g_web.anim_frame++;
        chat_tick_live(&(g_web.chat), TRUE, g_web.turn_start_ms, g_web.anim_frame);
      }
    }
  }
  if (g_web.undo_visible && g_web.undo_until_ms > 0 && now_ms() >= g_web.undo_until_ms) {
    g_web.undo_visible = FALSE;
    g_web.undo_until_ms = 0;
    web_relayout();
    if (g_web.sidebar != NULL) widget_invalidate_force(g_web.sidebar, NULL);
  }
  return RET_REPEAT;
}

/* ==================== Hub 协议命令与事件处理 ==================== */

static void web_send_pi_cmd(cJSON* cmd, const char* id_prefix) {
  char* raw;
  char* wrapped;
  if (cmd == NULL) return;
  if (g_web.sub_conn == NULL || !remote_async_is_ready(g_web.sub_conn)) {
    cJSON_Delete(cmd);
    return;
  }
  if (id_prefix != NULL) {
    char id[64];
    tk_snprintf(id, sizeof(id), "%s-%d", id_prefix, ++g_web.req_seq);
    cJSON_DeleteItemFromObject(cmd, "id");
    cJSON_AddStringToObject(cmd, "id", id);
  }
  raw = cJSON_PrintUnformatted(cmd);
  cJSON_Delete(cmd);
  if (raw == NULL) return;
  wrapped = remote_hub_wrap_input(g_web.client_id, raw);
  cJSON_free(raw);
  if (wrapped == NULL) return;
  remote_async_send_json(g_web.sub_conn, wrapped);
  TKMEM_FREE(wrapped);
}

static void web_send_simple(const char* type, const char* id_prefix) {
  cJSON* cmd = cJSON_CreateObject();
  if (cmd == NULL) return;
  cJSON_AddStringToObject(cmd, "type", type);
  web_send_pi_cmd(cmd, id_prefix);
}

static void web_fetch_sessions(void);
static void web_rebuild_sessions_ui(void);
static void web_att_bar_rebuild(void);
static void web_mention_close(void);
static void web_mention_sync(void);
static void web_mention_fetch(const char* host_id, const char* cwd);
static bool_t host_id_eq(const char* a, const char* b);

/* ==================== Question 提问卡片交互（与桌面端同协议） ==================== */

static void web_q_respond_value(const char* id, const char* value) {
  cJSON* r = cJSON_CreateObject();
  if (r == NULL) return;
  cJSON_AddStringToObject(r, "type", "extension_ui_response");
  cJSON_AddStringToObject(r, "id", id != NULL ? id : "");
  if (value == NULL) {
    cJSON_AddBoolToObject(r, "cancelled", 1);
  } else {
    cJSON_AddStringToObject(r, "value", value);
  }
  web_send_pi_cmd(r, NULL);
}

static void web_q_respond_confirm(const char* id, bool_t confirmed) {
  cJSON* r = cJSON_CreateObject();
  if (r == NULL) return;
  cJSON_AddStringToObject(r, "type", "extension_ui_response");
  cJSON_AddStringToObject(r, "id", id != NULL ? id : "");
  if (confirmed) {
    cJSON_AddBoolToObject(r, "confirmed", 1);
  } else {
    cJSON_AddBoolToObject(r, "cancelled", 1);
  }
  web_send_pi_cmd(r, NULL);
}

static void web_q_release(web_pending_q_t* q) {
  if (q == NULL) return;
  TKMEM_FREE(q->title);
  TKMEM_FREE(q->body);
  TKMEM_FREE(q->options);
  memset(q, 0, sizeof(*q));
}

static void web_q_clear(void) {
  int32_t i;
  for (i = 0; i < WEB_MAX_PENDING_Q; i++) web_q_release(&g_web.qs[i]);
  g_web.n_qs = 0;
}

static web_pending_q_t* web_q_find(const char* id) {
  int32_t i;
  if (id == NULL || id[0] == '\0') return NULL;
  for (i = 0; i < g_web.n_qs; i++) {
    if (g_web.qs[i].pending && tk_str_eq(g_web.qs[i].id, id)) return &g_web.qs[i];
  }
  return NULL;
}

static void web_q_mark_done(web_pending_q_t* q, item_status_t st, const char* answer) {
  item_t* it;
  char id[sizeof(q->id)];
  if (q == NULL || !q->pending) return;
  tk_strncpy(id, q->id, sizeof(id) - 1);
  id[sizeof(id) - 1] = '\0';
  it = tr_find(&(g_web.tr), id);
  if (it != NULL && it->type == IT_QUESTION) {
    it->status = st;
    it->settled = TRUE;
    it->end_ms = now_ms();
    if (answer != NULL) sb_set(&(it->result), answer);
    it->dirty = TRUE;
    g_web.chat_dirty = TRUE;
  }
  web_q_release(q);
  while (g_web.n_qs > 0 && !g_web.qs[g_web.n_qs - 1].pending) g_web.n_qs--;
}

static void web_q_ask(const char* id, const char* method, const char* title, const char* body,
                      const char* options_json) {
  web_pending_q_t* q = NULL;
  item_t* it;
  int32_t i;
  if (id == NULL || method == NULL) return;
  for (i = 0; i < WEB_MAX_PENDING_Q; i++) {
    if (!g_web.qs[i].pending) {
      q = &g_web.qs[i];
      break;
    }
  }
  if (q == NULL) {
    if (tk_str_eq(method, "confirm"))
      web_q_respond_confirm(id, FALSE);
    else
      web_q_respond_value(id, NULL);
    return;
  }
  memset(q, 0, sizeof(*q));
  tk_strncpy(q->id, id, sizeof(q->id) - 1);
  tk_strncpy(q->method, method, sizeof(q->method) - 1);
  q->title = xstrdup(title != NULL ? title : "Question");
  q->body = body != NULL ? xstrdup(body) : NULL;
  q->options = options_json != NULL ? xstrdup(options_json) : NULL;
  q->pending = TRUE;
  if (g_web.n_qs < i + 1) g_web.n_qs = i + 1;
  it = tr_append(&(g_web.tr), IT_QUESTION, q->id);
  if (it != NULL) {
    it->tool = xstrdup(q->method);
    sb_set(&(it->text), q->title != NULL ? q->title : "Question");
    if (q->body != NULL) sb_set(&(it->meta), q->body);
    if (q->options != NULL) sb_set(&(it->args), q->options);
    it->status = ST_RUNNING;
    it->settled = FALSE;
    it->start_ms = now_ms();
    it->dirty = TRUE;
    g_web.chat_dirty = TRUE;
    g_web.scroll_to_bottom = TRUE;
  }
}

static void web_on_question_click(item_t* it, int32_t index, const char* text) {
  web_pending_q_t* q = web_q_find(it != NULL ? it->key : NULL);
  if (q == NULL) return;
  if (tk_str_eq(q->method, "confirm")) {
    bool_t yes = (index == 0) ? TRUE : FALSE;
    web_q_respond_confirm(q->id, yes);
    web_q_mark_done(q, ST_DONE, yes ? "Yes" : "No");
    return;
  }
  if (index < 0) {
    web_q_respond_value(q->id, NULL);
    web_q_mark_done(q, ST_ABORTED, NULL);
    return;
  }
  web_q_respond_value(q->id, text != NULL ? text : "");
  web_q_mark_done(q, ST_DONE, text != NULL ? text : "");
}

static int32_t web_q_try_answer_text(const char* text) {
  web_pending_q_t* q = NULL;
  int32_t i;
  if (text == NULL || text[0] == '\0') return 0;
  for (i = 0; i < g_web.n_qs; i++) {
    if (g_web.qs[i].pending) {
      q = &g_web.qs[i];
      break;
    }
  }
  if (q == NULL) return 0;
  if (tk_str_eq(q->method, "confirm")) {
    bool_t yes = (tk_str_ieq(text, "y") || tk_str_ieq(text, "yes") || tk_str_eq(text, "是") ||
                  tk_str_eq(text, "好") || tk_str_eq(text, "确认"));
    web_q_respond_confirm(q->id, yes);
    web_q_mark_done(q, ST_DONE, yes ? "Yes" : "No");
    return 1;
  }
  web_q_respond_value(q->id, text);
  web_q_mark_done(q, ST_DONE, text);
  return 1;
}

static void web_handle_ext_ui(const cJSON* rec) {
  const char* method = jstr(rec, "method");
  const char* id = jstr(rec, "id");
  const char* title = jstr(rec, "title");
  if (method == NULL) return;
  if (tk_str_eq(method, "notify")) {
    const char* msg = jstr(rec, "message");
    if (msg != NULL && msg[0] != '\0') {
      item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
      if (it != NULL) {
        sb_set(&(it->text), msg);
        it->settled = TRUE;
      }
      g_web.chat_dirty = TRUE;
    }
    return;
  }
  if (tk_str_eq(method, "set_editor_text") || tk_str_eq(method, "setEditorText")) {
    const char* text = jstr(rec, "text");
    if (g_web.ed_input != NULL && text != NULL) {
      widget_set_text_utf8(g_web.ed_input, text);
#ifdef __EMSCRIPTEN__
      EM_ASM({ if (typeof InputMethodWeb !== 'undefined' && InputMethodWeb.syncText) InputMethodWeb.syncText(UTF8ToString($0)); }, text);
#endif
    }
    return;
  }
  if (id == NULL || id[0] == '\0') return;
  if (tk_str_eq(method, "confirm")) {
    web_q_ask(id, "confirm", title != NULL ? title : "Confirm", jstr(rec, "message"), NULL);
  } else if (tk_str_eq(method, "input") || tk_str_eq(method, "editor")) {
    bool_t is_ed = tk_str_eq(method, "editor");
    web_q_ask(id, is_ed ? "editor" : "input", title != NULL ? title : "Question",
              jstr(rec, is_ed ? "prefill" : "placeholder"), NULL);
  } else if (tk_str_eq(method, "select")) {
    const cJSON* opts = cJSON_GetObjectItemCaseSensitive(rec, "options");
    char* json = cJSON_IsArray(opts) ? cJSON_PrintUnformatted(opts) : NULL;
    if (json == NULL || cJSON_GetArraySize(opts) == 0) {
      if (json != NULL) cJSON_free(json);
      web_q_respond_value(id, NULL);
      return;
    }
    web_q_ask(id, "select", title != NULL ? title : "Choose", NULL, json);
    cJSON_free(json);
  }
}

/* ==================== Fork 会话（与桌面端同逻辑） ==================== */

static bool_t web_fork_text_eq(const char* a, const char* b) {
  size_t la, lb;
  if (a == NULL) a = "";
  if (b == NULL) b = "";
  while (*a == ' ' || *a == '\t' || *a == '\r' || *a == '\n') a++;
  while (*b == ' ' || *b == '\t' || *b == '\r' || *b == '\n') b++;
  la = strlen(a);
  lb = strlen(b);
  while (la > 0 && (a[la - 1] == ' ' || a[la - 1] == '\t' || a[la - 1] == '\r' || a[la - 1] == '\n'))
    la--;
  while (lb > 0 && (b[lb - 1] == ' ' || b[lb - 1] == '\t' || b[lb - 1] == '\r' || b[lb - 1] == '\n'))
    lb--;
  return (la == lb && (la == 0 || memcmp(a, b, la) == 0)) ? TRUE : FALSE;
}

static void web_on_chat_fork(item_t* assistant_it) {
  int32_t i, idx = -1, ui = -1, users_after = 0;
  item_t* user = NULL;
  if (assistant_it == NULL || g_web.fork_wait_msgs) return;
  if (g_web.sub_conn == NULL || !g_web.sub_hello_ok) return;
  if (g_web.streaming) {
    item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
    if (it != NULL) sb_set(&(it->text), "Wait until the current turn finishes before forking");
    g_web.chat_dirty = TRUE;
    return;
  }
  for (i = 0; i < g_web.tr.n; i++) {
    if (g_web.tr.v[i] == assistant_it) {
      idx = i;
      break;
    }
  }
  if (idx < 0) return;
  for (i = idx + 1; i < g_web.tr.n; i++) {
    if (g_web.tr.v[i] != NULL && g_web.tr.v[i]->type == IT_USER) {
      ui = i;
      user = g_web.tr.v[i];
      break;
    }
  }
  if (user == NULL) {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd == NULL) return;
    cJSON_AddStringToObject(cmd, "type", "clone");
    web_send_pi_cmd(cmd, "clone");
    return;
  }
  for (i = ui + 1; i < g_web.tr.n; i++) {
    if (g_web.tr.v[i] != NULL && g_web.tr.v[i]->type == IT_USER) users_after++;
  }
  TKMEM_FREE(g_web.fork_user_text);
  g_web.fork_user_text = xstrdup(sb_str(&(user->text)));
  g_web.fork_users_after = users_after;
  g_web.fork_wait_msgs = TRUE;
  web_send_simple("get_fork_messages", "gfm");
}

static void web_fork_handle_messages(const cJSON* data) {
  const cJSON* msgs = data != NULL ? cJSON_GetObjectItemCaseSensitive(data, "messages") : NULL;
  int32_t n = cJSON_IsArray(msgs) ? cJSON_GetArraySize(msgs) : 0;
  int32_t want = n - 1 - g_web.fork_users_after;
  int32_t chosen = -1;
  int32_t i;
  const char* entry_id = NULL;
  if (!g_web.fork_wait_msgs) return;
  g_web.fork_wait_msgs = FALSE;
  if (n <= 0) return;
  if (want >= 0 && want < n) {
    const cJSON* m = cJSON_GetArrayItem(msgs, want);
    if (web_fork_text_eq(jstr(m, "text"), g_web.fork_user_text)) chosen = want;
  }
  if (chosen < 0) {
    int32_t from = (want >= 0 && want < n) ? want : n - 1;
    for (i = from; i >= 0; i--) {
      if (web_fork_text_eq(jstr(cJSON_GetArrayItem(msgs, i), "text"), g_web.fork_user_text)) {
        chosen = i;
        break;
      }
    }
    for (i = from + 1; chosen < 0 && i < n; i++) {
      if (web_fork_text_eq(jstr(cJSON_GetArrayItem(msgs, i), "text"), g_web.fork_user_text)) {
        chosen = i;
        break;
      }
    }
  }
  if (chosen < 0 && want >= 0 && want < n) chosen = want;
  if (chosen < 0) return;
  entry_id = jstr(cJSON_GetArrayItem(msgs, chosen), "entryId");
  if (entry_id == NULL || entry_id[0] == '\0') return;
  {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd == NULL) return;
    cJSON_AddStringToObject(cmd, "type", "fork");
    cJSON_AddStringToObject(cmd, "entryId", entry_id);
    web_send_pi_cmd(cmd, "fork");
  }
}

static void web_fork_handle_response(const cJSON* data) {
  const char* base;
  char fname[192];
  if (data != NULL && jbool(data, "cancelled")) {
    item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
    if (it != NULL) sb_set(&(it->text), "Fork cancelled");
    g_web.chat_dirty = TRUE;
    return;
  }
  base = (g_web.cur_title != NULL && g_web.cur_title[0] != '\0') ? g_web.cur_title : "session";
  tk_snprintf(fname, sizeof(fname), "fork_%s", base);
  {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd != NULL) {
      cJSON_AddStringToObject(cmd, "type", "set_session_name");
      cJSON_AddStringToObject(cmd, "name", fname);
      web_send_pi_cmd(cmd, "rename");
    }
  }
  TKMEM_FREE(g_web.cur_title);
  g_web.cur_title = xstrdup(fname);
  TKMEM_FREE(g_web.cur_session);
  g_web.cur_session = NULL;
  tr_clear(&(g_web.tr));
  g_web.cur_assistant = NULL;
  {
    item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
    if (it != NULL) sb_appendf(&(it->text), "Forked into new session: %s", fname);
  }
  g_web.chat_need_rebuild = TRUE;
  g_web.chat_dirty = TRUE;
  web_send_simple("get_entries", "ent");
  web_send_simple("get_state", "st");
  web_send_simple("get_available_models", "mods");
  web_send_simple("get_session_stats", "stats");
  web_fetch_sessions();
  web_update_header();
}

/* ==================== 网页端附件选择 / 粘贴图片二进制上传 ==================== */

typedef struct _web_att_ctx_t {
  int32_t att_idx;
  int32_t gen;
  remote_async_t* conn;
} web_att_ctx_t;

static void web_att_free_slot(web_attach_t* at) {
  if (at == NULL) return;
  if (at->conn != NULL) {
    remote_async_t* c = at->conn;
    at->conn = NULL;
    remote_async_close(c);
  }
  TKMEM_FREE(at->name);
  TKMEM_FREE(at->mime);
  TKMEM_FREE(at->b64);
  TKMEM_FREE(at->remote_path);
  TKMEM_FREE(at->preview_key);
  memset(at, 0, sizeof(*at));
}

static void web_att_clear(void) {
  int32_t i;
  for (i = 0; i < g_web.n_attaches; i++) web_att_free_slot(&g_web.attaches[i]);
  g_web.n_attaches = 0;
  web_att_bar_rebuild();
  web_relayout();
}

static void web_att_remove(int32_t idx) {
  int32_t i;
  if (idx < 0 || idx >= g_web.n_attaches) return;
  web_att_free_slot(&g_web.attaches[idx]);
  for (i = idx; i + 1 < g_web.n_attaches; i++) {
    g_web.attaches[i] = g_web.attaches[i + 1];
  }
  g_web.n_attaches--;
  memset(&g_web.attaches[g_web.n_attaches], 0, sizeof(g_web.attaches[0]));
  web_att_bar_rebuild();
  web_relayout();
}

static ret_t on_web_att_remove(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  web_att_remove(idx);
  return RET_STOP;
}

static ret_t on_web_att_chip_paint(void* ctx, event_t* e) {
  widget_t* w = WIDGET(e->target);
  paint_event_t* pe = paint_event_cast(e);
  const char* pkey = w != NULL ? widget_get_prop_str(w, "pkey", NULL) : NULL;
  (void)ctx;
  if (w == NULL || pe == NULL || pe->c == NULL || pkey == NULL) return RET_OK;
  {
    bitmap_t* bmp = img_file_bitmap(pkey, NULL, NULL);
    if (bmp != NULL) img_draw_fit(pe->c, bmp, 0, 0, w->w, w->h, FALSE);
  }
  return RET_OK;
}

static void web_att_bar_rebuild(void) {
  int32_t i, x = 0;
  if (g_web.att_bar == NULL) return;
  widget_destroy_children(g_web.att_bar);
  for (i = 0; i < g_web.n_attaches; i++) {
    web_attach_t* at = &g_web.attaches[i];
    int32_t cw = at->is_image ? 42 : 118;
    int32_t ch = 38;
    widget_t* chip = view_create(g_web.att_bar, x, 0, cw, ch);
    widget_t* bx;
    widget_use_style(chip, "att_chip");
    if (at->is_image && at->preview_key != NULL) {
      /* 把图片缩略图放在先创建的子视图里绘制，确保后创建的红 × 按钮始终叠在最上层（竖图也不会遮挡 ×） */
      widget_t* img_v = view_create(chip, 2, 2, cw - 4, ch - 4);
      widget_set_sensitive(img_v, FALSE);
      widget_set_prop_str(img_v, "pkey", at->preview_key);
      widget_on(img_v, EVT_AFTER_PAINT, on_web_att_chip_paint, NULL);
    } else {
      widget_t* lb = label_create(chip, 6, 0, cw - 24, ch);
      style_text(lb, at->state == 2 ? "#F85149" : "#D6E2F5", 11);
      widget_set_style_str(lb, "normal:text_align_h", "left");
      widget_set_prop_bool(lb, WIDGET_PROP_ELLIPSES, TRUE);
      widget_set_sensitive(lb, FALSE);
      set_label_text(lb, at->name != NULL ? at->name : "file");
    }
    if (at->state == 0 || at->state == 2) {
      widget_t* st = label_create(chip, 2, ch - 13, cw - 4, 12);
      style_text(st, at->state == 2 ? "#F85149" : "#58D1EB", 10);
      widget_set_sensitive(st, FALSE);
      set_label_text(st, at->state == 2 ? "ERR" : "...");
    }
    bx = button_create(chip, cw - 17, 1, 16, 16);
    style_btn(bx, "#C0392B", "#FFFFFF", 4, 11);
    set_label_text(bx, "\xc3\x97"); /* × */
    widget_on(bx, EVT_CLICK, on_web_att_remove, (void*)(intptr_t)i);
    x += cw + 6;
  }
  widget_invalidate_force(g_web.att_bar, NULL);
}

static void web_add_system_msg(const char* text) {
  item_t* it;
  if (text == NULL || text[0] == '\0') return;
  it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
  if (it != NULL) sb_set(&(it->text), text);
  g_web.chat_dirty = TRUE;
  g_web.scroll_to_bottom = TRUE;
}

static void web_att_on_ready(void* ctx, remote_async_t* c) {
  web_att_ctx_t* ac = (web_att_ctx_t*)ctx;
  cJSON* req;
  char* txt;
  int32_t i, slot = -1;
  (void)ac;
  for (i = 0; i < g_web.n_attaches; i++) {
    if (g_web.attaches[i].conn == c) {
      slot = i;
      break;
    }
  }
  if (slot < 0) return;
  req = cJSON_CreateObject();
  if (req == NULL) return;
  cJSON_AddStringToObject(req, "type", "__agent");
  cJSON_AddStringToObject(req, "action", "upload_attachment");
  cJSON_AddStringToObject(req, "name",
                          g_web.attaches[slot].name != NULL ? g_web.attaches[slot].name
                                                            : "attachment");
  cJSON_AddStringToObject(req, "mimeType",
                          g_web.attaches[slot].mime != NULL ? g_web.attaches[slot].mime
                                                            : "application/octet-stream");
  cJSON_AddStringToObject(req, "data",
                          g_web.attaches[slot].b64 != NULL ? g_web.attaches[slot].b64 : "");
  if (g_web.cur_host_id != NULL && g_web.cur_host_id[0] != '\0') {
    cJSON_AddStringToObject(req, "hostId", g_web.cur_host_id);
  }
  if (g_web.cur_cwd != NULL && g_web.cur_cwd[0] != '\0') {
    cJSON_AddStringToObject(req, "cwd", g_web.cur_cwd);
  }
  if (g_web.cur_session != NULL && g_web.cur_session[0] != '\0') {
    cJSON_AddStringToObject(req, "sessionPath", g_web.cur_session);
  }
  txt = cJSON_PrintUnformatted(req);
  cJSON_Delete(req);
  if (txt != NULL) {
    remote_async_send_json(c, txt);
    cJSON_free(txt);
  }
}

static void web_att_on_json(void* ctx, remote_async_t* c, const char* line) {
  web_att_ctx_t* ac = (web_att_ctx_t*)ctx;
  cJSON* root;
  int32_t i, slot = -1;
  for (i = 0; i < g_web.n_attaches; i++) {
    if (g_web.attaches[i].conn == c) {
      slot = i;
      break;
    }
  }
  root = cJSON_Parse(line);
  if (slot >= 0) {
    g_web.attaches[slot].conn = NULL;
    if (root != NULL && jbool(root, "ok")) {
      const char* rp = jstr(root, "path");
      if (rp != NULL && rp[0] != '\0') {
        TKMEM_FREE(g_web.attaches[slot].remote_path);
        g_web.attaches[slot].remote_path = xstrdup(rp);
        g_web.attaches[slot].state = 1;
        if (g_web.attaches[slot].is_image && g_web.attaches[slot].b64 != NULL) {
#ifdef __EMSCRIPTEN__
          EM_ASM(
              {
                if (window.__piGuiImg && typeof window.__piGuiImg.load === 'function') {
                  window.__piGuiImg.load(UTF8ToString($0), UTF8ToString($1), UTF8ToString($2));
                }
              },
              rp,
              g_web.attaches[slot].mime != NULL ? g_web.attaches[slot].mime : "image/png",
              g_web.attaches[slot].b64);
#endif
        }
      } else {
        g_web.attaches[slot].state = 2;
        web_add_system_msg("Upload attachment failed: remote returned empty path");
      }
    } else {
      const char* err_s = root != NULL ? jstr(root, "error") : NULL;
      char msg[384];
      const char* hint = (err_s != NULL && strstr(err_s, "unknown action") != NULL)
                             ? " (remote pigui-agent is outdated; click Update service on Desktop)"
                             : "";
      g_web.attaches[slot].state = 2;
      tk_snprintf(msg, sizeof(msg), "Upload attachment failed (%s): %s%s",
                  g_web.attaches[slot].name != NULL ? g_web.attaches[slot].name : "file",
                  (err_s != NULL && err_s[0] != '\0') ? err_s : "error", hint);
      web_add_system_msg(msg);
    }
    TKMEM_FREE(g_web.attaches[slot].b64);
    g_web.attaches[slot].b64 = NULL;
    web_att_bar_rebuild();
  }
  cJSON_Delete(root);
  TKMEM_FREE(ac);
  remote_async_close(c);
}

static void web_att_on_close(void* ctx, remote_async_t* c, const char* err) {
  web_att_ctx_t* ac = (web_att_ctx_t*)ctx;
  int32_t i;
  for (i = 0; i < g_web.n_attaches; i++) {
    if (g_web.attaches[i].conn == c) {
      g_web.attaches[i].conn = NULL;
      if (g_web.attaches[i].state == 0) {
        char msg[384];
        g_web.attaches[i].state = 2;
        tk_snprintf(msg, sizeof(msg), "Upload attachment failed (%s): %s",
                    g_web.attaches[i].name != NULL ? g_web.attaches[i].name : "file",
                    (err != NULL && err[0] != '\0') ? err : "connection closed");
        web_add_system_msg(msg);
      }
      web_att_bar_rebuild();
      break;
    }
  }
  TKMEM_FREE(ac);
}

static void web_add_attachment_b64(const char* name, const char* mime, const char* b64) {
  int32_t idx;
  web_att_ctx_t* ac;
  remote_async_cbs_t cbs;
  char* err = NULL;
  bool_t is_img;
  if (b64 == NULL || b64[0] == '\0' || g_web.n_attaches >= WEB_MAX_ATTACH) return;
  if (g_web.hub_url[0] == '\0' || g_web.token[0] == '\0') return;
  idx = g_web.n_attaches++;
  memset(&g_web.attaches[idx], 0, sizeof(g_web.attaches[idx]));
  g_web.attaches[idx].name = xstrdup(name != NULL && name[0] != '\0' ? name : "attachment");
  g_web.attaches[idx].mime =
      xstrdup(mime != NULL && mime[0] != '\0' ? mime : "application/octet-stream");
  g_web.attaches[idx].b64 = xstrdup(b64);
  is_img = (mime != NULL && strncmp(mime, "image/", 6) == 0) ||
           (name != NULL && mime_from_ext(name) != NULL);
  g_web.attaches[idx].is_image = is_img;
  g_web.attaches[idx].state = 0;
  if (is_img) {
    char pkey[96];
    tk_snprintf(pkey, sizeof(pkey), "att://preview-%d", ++g_web.att_seq);
    g_web.attaches[idx].preview_key = xstrdup(pkey);
#ifdef __EMSCRIPTEN__
    EM_ASM(
        {
          if (window.__piGuiImg && typeof window.__piGuiImg.load === 'function') {
            window.__piGuiImg.load(UTF8ToString($0), UTF8ToString($1), UTF8ToString($2));
          }
        },
        pkey, g_web.attaches[idx].mime, b64);
#endif
  }

  ac = (web_att_ctx_t*)TKMEM_ZALLOC(web_att_ctx_t);
  if (ac != NULL) {
    ac->att_idx = idx;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_ready = web_att_on_ready;
    cbs.on_json = web_att_on_json;
    cbs.on_close = web_att_on_close;
    cbs.ctx = ac;
    g_web.attaches[idx].conn = remote_async_connect(g_web.hub_url, g_web.token, &cbs, &err);
    TKMEM_FREE(err);
    if (g_web.attaches[idx].conn == NULL) {
      g_web.attaches[idx].state = 2;
      TKMEM_FREE(ac);
    }
  }
  web_att_bar_rebuild();
  web_relayout();
}

static ret_t on_btn_attach(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
#ifdef __EMSCRIPTEN__
  EM_ASM({
    if (window.__piGuiAttach && typeof window.__piGuiAttach.pickFiles === 'function') {
      window.__piGuiAttach.pickFiles();
    }
  });
#endif
  return RET_STOP;
}

/* ==================== 网页端 @ 文件补全（主 Hub & 远端中继均支持） ==================== */

static void web_mention_set_js_open(bool_t open) {
#ifdef __EMSCRIPTEN__
  EM_ASM({ window.__piGuiMentionOpen = $0 ? true : false; }, open ? 1 : 0);
#else
  (void)open;
#endif
}

static void web_mention_close(void) {
  if (!g_web.mention_open) return;
  g_web.mention_open = FALSE;
  g_web.mention_sugs_n = 0;
  g_web.mention_sel = 0;
  web_mention_set_js_open(FALSE);
  if (g_web.mention_popup != NULL) set_vis_sens(g_web.mention_popup, FALSE);
  if (g_web.win != NULL) widget_invalidate_force(g_web.win, NULL);
}

static void web_mention_accept_idx(int32_t idx) {
  char buf[4096];
  char repl[512];
  sb_t out;
  int32_t rlen;
  if (!g_web.mention_open || idx < 0 || idx >= g_web.mention_sugs_n || g_web.ed_input == NULL) {
    return;
  }
  rlen = mention_build_completion(g_web.mention_sugs[idx].path, g_web.mention_sugs[idx].is_dir,
                                  g_web.mention_tok.quoted, repl, (int32_t)sizeof(repl));
  if (rlen <= 0) {
    web_mention_close();
    return;
  }
  buf[0] = '\0';
  widget_get_text_utf8(g_web.ed_input, buf, sizeof(buf));
  sb_init(&out);
  if (g_web.mention_tok.at_byte <= strlen(buf)) {
    sb_append_n(&out, buf, g_web.mention_tok.at_byte);
  }
  sb_append(&out, repl);
  if (g_web.mention_tok.cursor_byte < strlen(buf)) {
    sb_append(&out, buf + g_web.mention_tok.cursor_byte);
  }
  g_web.mention_updating = TRUE;
  widget_set_text_utf8(g_web.ed_input, sb_str(&out));
#ifdef __EMSCRIPTEN__
  EM_ASM(
      {
        if (typeof InputMethodWeb !== 'undefined' && InputMethodWeb.syncText) {
          InputMethodWeb.syncText(UTF8ToString($0));
        }
      },
      sb_str(&out));
#endif
  g_web.mention_updating = FALSE;
  sb_free(&out);
  if (g_web.mention_sugs[idx].is_dir) {
    web_mention_sync();
  } else {
    web_mention_close();
  }
}

static ret_t on_web_mention_click(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  web_mention_accept_idx(idx);
  return RET_STOP;
}

static void web_mention_rebuild_ui(void) {
  int32_t i, y = 0, sw;
  if (g_web.mention_sv == NULL) return;
  web_relayout();
  sw = g_web.mention_sv->w > 0 ? g_web.mention_sv->w : 320;
  widget_destroy_children(g_web.mention_sv);
  for (i = 0; i < g_web.mention_sugs_n; i++) {
    widget_t* row = button_create(g_web.mention_sv, 0, y, sw, 28);
    char lbl[300];
    style_btn(row, i == g_web.mention_sel ? "#233451" : "#141C2D",
              i == g_web.mention_sel ? "#FFFFFF" : "#C9D5E8", 4, 13);
    widget_set_style_str(row, "normal:text_align_h", "left");
    widget_set_prop_bool(row, WIDGET_PROP_ELLIPSES, TRUE);
    tk_snprintf(lbl, sizeof(lbl), "  %s%s", g_web.mention_sugs[i].path,
                g_web.mention_sugs[i].is_dir ? "/" : "");
    set_label_text(row, lbl);
    widget_on(row, EVT_CLICK, on_web_mention_click, (void*)(intptr_t)i);
    y += 30;
  }
  scroll_view_set_virtual_h(g_web.mention_sv, y + 4);
  if (g_web.mention_popup != NULL) widget_invalidate_force(g_web.mention_popup, NULL);
}

static void web_mention_sync(void) {
  char buf[4096];
  mention_token_t tok;
  if (g_web.mention_updating || g_web.ed_input == NULL) return;
  buf[0] = '\0';
  widget_get_text_utf8(g_web.ed_input, buf, sizeof(buf));
  if (!mention_token_parse(buf, (uint32_t)strlen(buf), &tok) || !tok.active ||
      g_web.mention_idx.n <= 0) {
    web_mention_close();
    return;
  }
  g_web.mention_tok = tok;
  g_web.mention_sugs_n =
      mention_filter(&(g_web.mention_idx), tok.query, g_web.mention_sugs, WEB_MENTION_SHOW_MAX);
  if (g_web.mention_sugs_n <= 0) {
    web_mention_close();
    return;
  }
  if (g_web.mention_sel >= g_web.mention_sugs_n) g_web.mention_sel = 0;
  g_web.mention_open = TRUE;
  web_mention_set_js_open(TRUE);
  web_mention_rebuild_ui();
}

static bool_t web_mention_handle_key(uint32_t key) {
  if (!g_web.mention_open || g_web.mention_sugs_n <= 0) return FALSE;
  if (key == TK_KEY_ESCAPE) {
    web_mention_close();
    return TRUE;
  }
  if (key == TK_KEY_UP) {
    g_web.mention_sel =
        (g_web.mention_sel > 0) ? (g_web.mention_sel - 1) : (g_web.mention_sugs_n - 1);
    web_mention_rebuild_ui();
    return TRUE;
  }
  if (key == TK_KEY_DOWN) {
    g_web.mention_sel = (g_web.mention_sel + 1) % g_web.mention_sugs_n;
    web_mention_rebuild_ui();
    return TRUE;
  }
  if (key == TK_KEY_TAB || key == TK_KEY_RETURN || key == TK_KEY_KP_ENTER) {
    web_mention_accept_idx(g_web.mention_sel);
    return TRUE;
  }
  return FALSE;
}

static void web_mention_on_ready(void* ctx, remote_async_t* c) {
  cJSON* req;
  char* txt;
  (void)ctx;
  if (g_web.mention_conn != c) return;
  req = cJSON_CreateObject();
  if (req == NULL) return;
  cJSON_AddStringToObject(req, "type", "__agent");
  cJSON_AddStringToObject(req, "action", "list_files");
  cJSON_AddStringToObject(req, "cwd", g_web.mention_cwd != NULL ? g_web.mention_cwd : "");
  cJSON_AddNumberToObject(req, "maxItems", 4000);
  if (g_web.mention_host != NULL && g_web.mention_host[0] != '\0') {
    cJSON_AddStringToObject(req, "hostId", g_web.mention_host);
  }
  txt = cJSON_PrintUnformatted(req);
  cJSON_Delete(req);
  if (txt != NULL) {
    remote_async_send_json(c, txt);
    cJSON_free(txt);
  }
}

static void web_mention_on_json(void* ctx, remote_async_t* c, const char* line) {
  cJSON* root;
  (void)ctx;
  if (g_web.mention_conn != c) return;
  root = cJSON_Parse(line);
  if (root != NULL && jbool(root, "ok")) {
    const cJSON* arr = cJSON_GetObjectItemCaseSensitive(root, "items");
    const cJSON* it = NULL;
    mention_index_free(&(g_web.mention_idx));
    mention_index_init(&(g_web.mention_idx));
    cJSON_ArrayForEach(it, arr) {
      const char* p = jstr(it, "p");
      bool_t is_dir = (jnum(it, "d", 0) != 0) || jbool(it, "d");
      if (p != NULL && p[0] != '\0') {
        mention_index_push(&(g_web.mention_idx), p, is_dir, 4000);
      }
    }
    web_mention_sync();
  }
  cJSON_Delete(root);
  g_web.mention_conn = NULL;
  remote_async_close(c);
}

static void web_mention_on_close(void* ctx, remote_async_t* c, const char* err) {
  (void)ctx;
  (void)err;
  if (g_web.mention_conn == c) g_web.mention_conn = NULL;
}

static void web_mention_fetch(const char* host_id, const char* cwd) {
  remote_async_cbs_t cbs;
  char* err = NULL;
  if (cwd == NULL || cwd[0] == '\0' || g_web.hub_url[0] == '\0' || g_web.token[0] == '\0') return;
  if (g_web.mention_cwd != NULL && tk_str_eq(g_web.mention_cwd, cwd) &&
      host_id_eq(g_web.mention_host, host_id) && g_web.mention_idx.n > 0) {
    return;
  }
  if (g_web.mention_conn != NULL) {
    remote_async_t* old = g_web.mention_conn;
    g_web.mention_conn = NULL;
    remote_async_close(old);
  }
  mention_index_free(&(g_web.mention_idx));
  mention_index_init(&(g_web.mention_idx));
  TKMEM_FREE(g_web.mention_cwd);
  g_web.mention_cwd = xstrdup(cwd);
  TKMEM_FREE(g_web.mention_host);
  g_web.mention_host = (host_id != NULL && host_id[0] != '\0') ? xstrdup(host_id) : NULL;
  memset(&cbs, 0, sizeof(cbs));
  cbs.on_ready = web_mention_on_ready;
  cbs.on_json = web_mention_on_json;
  cbs.on_close = web_mention_on_close;
  g_web.mention_conn = remote_async_connect(g_web.hub_url, g_web.token, &cbs, &err);
  TKMEM_FREE(err);
}

/* ==================== 删除会话与撤销删除（主 Hub & 远端中继均支持） ==================== */

typedef struct _web_del_ctx_t {
  bool_t is_undo;
  char* host_id;
  char* path;
  char* to_path;
  char* title;
} web_del_ctx_t;

static void web_del_ctx_free(web_del_ctx_t* dc) {
  if (dc == NULL) return;
  TKMEM_FREE(dc->host_id);
  TKMEM_FREE(dc->path);
  TKMEM_FREE(dc->to_path);
  TKMEM_FREE(dc->title);
  TKMEM_FREE(dc);
}

static void web_del_on_ready(void* ctx, remote_async_t* c) {
  web_del_ctx_t* dc = (web_del_ctx_t*)ctx;
  cJSON* req;
  char* txt;
  if (dc == NULL) return;
  req = cJSON_CreateObject();
  if (req == NULL) return;
  cJSON_AddStringToObject(req, "type", "__agent");
  if (dc->is_undo) {
    cJSON_AddStringToObject(req, "action", "undelete_session");
    cJSON_AddStringToObject(req, "from", dc->path != NULL ? dc->path : "");
    cJSON_AddStringToObject(req, "to", dc->to_path != NULL ? dc->to_path : "");
  } else {
    cJSON_AddStringToObject(req, "action", "delete_session");
    cJSON_AddStringToObject(req, "path", dc->path != NULL ? dc->path : "");
  }
  if (dc->host_id != NULL && dc->host_id[0] != '\0') {
    cJSON_AddStringToObject(req, "hostId", dc->host_id);
  }
  txt = cJSON_PrintUnformatted(req);
  cJSON_Delete(req);
  if (txt != NULL) {
    remote_async_send_json(c, txt);
    cJSON_free(txt);
  }
}

static void web_del_on_json(void* ctx, remote_async_t* c, const char* line) {
  web_del_ctx_t* dc = (web_del_ctx_t*)ctx;
  cJSON* root = cJSON_Parse(line);
  if (dc != NULL && root != NULL && jbool(root, "ok")) {
    if (!dc->is_undo) {
      const char* trash_path = jstr(root, "path");
      char msg[160];
      if (g_web.cur_session != NULL && dc->path != NULL && tk_str_eq(g_web.cur_session, dc->path) &&
          host_id_eq(g_web.cur_host_id, dc->host_id)) {
        if (g_web.sub_conn != NULL) {
          remote_async_t* old = g_web.sub_conn;
          g_web.sub_conn = NULL;
          g_web.sub_hello_ok = FALSE;
          g_web.streaming = FALSE;
          remote_async_close(old);
        }
        TKMEM_FREE(g_web.cur_session);
        g_web.cur_session = NULL;
        tr_clear(&(g_web.tr));
        g_web.chat_need_rebuild = TRUE;
        g_web.chat_dirty = TRUE;
      }
      if (trash_path != NULL && trash_path[0] != '\0') {
        TKMEM_FREE(g_web.undo_host_id);
        TKMEM_FREE(g_web.undo_from);
        TKMEM_FREE(g_web.undo_to);
        TKMEM_FREE(g_web.undo_title);
        g_web.undo_host_id = dc->host_id != NULL ? xstrdup(dc->host_id) : NULL;
        g_web.undo_from = xstrdup(trash_path);
        g_web.undo_to = xstrdup(dc->path != NULL ? dc->path : "");
        g_web.undo_title = xstrdup(dc->title != NULL ? dc->title : "session");
        g_web.undo_visible = TRUE;
        g_web.undo_until_ms = now_ms() + 10000;
        tk_snprintf(msg, sizeof(msg), "Deleted %s", g_web.undo_title);
        set_label_text(g_web.lb_undo, msg);
        web_relayout();
      }
    } else {
      g_web.undo_visible = FALSE;
      g_web.undo_until_ms = 0;
      web_relayout();
    }
    web_fetch_sessions();
  }
  cJSON_Delete(root);
  web_del_ctx_free(dc);
  remote_async_close(c);
}

static void web_del_on_close(void* ctx, remote_async_t* c, const char* err) {
  (void)c;
  (void)err;
  web_del_ctx_free((web_del_ctx_t*)ctx);
}

static void web_delete_session_req(const char* host_id, const char* path, const char* title) {
  web_del_ctx_t* dc;
  remote_async_cbs_t cbs;
  char* err = NULL;
  if (path == NULL || path[0] == '\0') return;
  dc = (web_del_ctx_t*)TKMEM_ZALLOC(web_del_ctx_t);
  if (dc == NULL) return;
  dc->is_undo = FALSE;
  dc->host_id = (host_id != NULL && host_id[0] != '\0') ? xstrdup(host_id) : NULL;
  dc->path = xstrdup(path);
  dc->title = xstrdup(title != NULL && title[0] != '\0' ? title : dir_basename(path));
  memset(&cbs, 0, sizeof(cbs));
  cbs.on_ready = web_del_on_ready;
  cbs.on_json = web_del_on_json;
  cbs.on_close = web_del_on_close;
  cbs.ctx = dc;
  if (remote_async_connect(g_web.hub_url, g_web.token, &cbs, &err) == NULL) {
    web_del_ctx_free(dc);
  }
  TKMEM_FREE(err);
}

static void web_undo_delete(void) {
  web_del_ctx_t* dc;
  remote_async_cbs_t cbs;
  char* err = NULL;
  if (!g_web.undo_visible || g_web.undo_from == NULL || g_web.undo_to == NULL) return;
  dc = (web_del_ctx_t*)TKMEM_ZALLOC(web_del_ctx_t);
  if (dc == NULL) return;
  dc->is_undo = TRUE;
  dc->host_id = g_web.undo_host_id != NULL ? xstrdup(g_web.undo_host_id) : NULL;
  dc->path = xstrdup(g_web.undo_from);
  dc->to_path = xstrdup(g_web.undo_to);
  memset(&cbs, 0, sizeof(cbs));
  cbs.on_ready = web_del_on_ready;
  cbs.on_json = web_del_on_json;
  cbs.on_close = web_del_on_close;
  cbs.ctx = dc;
  if (remote_async_connect(g_web.hub_url, g_web.token, &cbs, &err) == NULL) {
    web_del_ctx_free(dc);
  }
  TKMEM_FREE(err);
}

static ret_t on_btn_undo_delete(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  web_undo_delete();
  return RET_STOP;
}

/* ==================== 网页端远程图片异步拉取与原生解码 ==================== */

#define WEB_IMG_QUEUE_MAX 128
#define WEB_IMG_MAX_INFLIGHT 2

typedef struct _web_img_entry_t {
  char* path;
  char* host_id;
  char* cwd;
  int32_t state; /* 0=pending, 1=inflight, 2=done, 3=failed */
} web_img_entry_t;

typedef struct _web_img_ctx_t {
  int32_t idx;
  remote_async_t* conn;
} web_img_ctx_t;

static web_img_entry_t s_web_imgs[WEB_IMG_QUEUE_MAX];
static int32_t s_web_imgs_n = 0;
static int32_t s_web_imgs_inflight = 0;

static void web_img_pump(void);

static void web_img_on_ready(void* ctx, remote_async_t* c) {
  web_img_ctx_t* ic = (web_img_ctx_t*)ctx;
  cJSON* req;
  char* txt;
  if (ic == NULL || ic->idx < 0 || ic->idx >= s_web_imgs_n) return;
  req = cJSON_CreateObject();
  if (req == NULL) return;
  cJSON_AddStringToObject(req, "type", "__agent");
  cJSON_AddStringToObject(req, "action", "read_image");
  cJSON_AddStringToObject(req, "path", s_web_imgs[ic->idx].path);
  if (s_web_imgs[ic->idx].host_id != NULL && s_web_imgs[ic->idx].host_id[0] != '\0') {
    cJSON_AddStringToObject(req, "hostId", s_web_imgs[ic->idx].host_id);
  }
  if (s_web_imgs[ic->idx].cwd != NULL && s_web_imgs[ic->idx].cwd[0] != '\0') {
    cJSON_AddStringToObject(req, "cwd", s_web_imgs[ic->idx].cwd);
  }
  txt = cJSON_PrintUnformatted(req);
  cJSON_Delete(req);
  if (txt != NULL) {
    remote_async_send_json(c, txt);
    cJSON_free(txt);
  }
}

static void web_img_finish(web_img_ctx_t* ic, bool_t ok) {
  remote_async_t* c;
  if (ic == NULL) return;
  if (ic->idx >= 0 && ic->idx < s_web_imgs_n && s_web_imgs[ic->idx].state == 1) {
    s_web_imgs[ic->idx].state = ok ? 2 : 3;
  }
  if (s_web_imgs_inflight > 0) s_web_imgs_inflight--;
  c = ic->conn;
  ic->conn = NULL;
  TKMEM_FREE(ic);
  if (c != NULL) remote_async_close(c);
  web_img_pump();
}

static void web_img_on_json(void* ctx, remote_async_t* c, const char* line) {
  web_img_ctx_t* ic = (web_img_ctx_t*)ctx;
  cJSON* root;
  bool_t ok = FALSE;
  (void)c;
  if (ic == NULL || ic->idx < 0 || ic->idx >= s_web_imgs_n) return;
  root = cJSON_Parse(line);
  if (root != NULL) {
    if (jbool(root, "ok")) {
      const char* mime = jstr(root, "mimeType");
      const char* data = jstr(root, "data");
      const char* path = s_web_imgs[ic->idx].path;
      if (data != NULL && data[0] != '\0' && path != NULL) {
        ok = TRUE;
#ifdef __EMSCRIPTEN__
        EM_ASM(
            {
              if (window.__piGuiImg && typeof window.__piGuiImg.load === 'function') {
                window.__piGuiImg.load(UTF8ToString($0), UTF8ToString($1), UTF8ToString($2));
              }
            },
            path, mime != NULL ? mime : "image/png", data);
#endif
      }
    }
    cJSON_Delete(root);
  }
  web_img_finish(ic, ok);
}

static void web_img_on_close(void* ctx, remote_async_t* c, const char* err) {
  web_img_ctx_t* ic = (web_img_ctx_t*)ctx;
  (void)c;
  (void)err;
  if (ic != NULL && ic->conn != NULL) {
    ic->conn = NULL;
    web_img_finish(ic, FALSE);
  }
}

static void web_img_pump(void) {
  int32_t i;
  if (g_web.hub_url[0] == '\0' || g_web.token[0] == '\0') return;
  while (s_web_imgs_inflight < WEB_IMG_MAX_INFLIGHT) {
    int32_t pick = -1;
    for (i = 0; i < s_web_imgs_n; i++) {
      if (s_web_imgs[i].state == 0) {
        pick = i;
        break;
      }
    }
    if (pick < 0) break;
    {
      web_img_ctx_t* ic = (web_img_ctx_t*)TKMEM_ZALLOC(web_img_ctx_t);
      remote_async_cbs_t cbs;
      char* err = NULL;
      if (ic == NULL) break;
      ic->idx = pick;
      memset(&cbs, 0, sizeof(cbs));
      cbs.on_ready = web_img_on_ready;
      cbs.on_json = web_img_on_json;
      cbs.on_close = web_img_on_close;
      cbs.ctx = ic;
      s_web_imgs[pick].state = 1;
      s_web_imgs_inflight++;
      ic->conn = remote_async_connect(g_web.hub_url, g_web.token, &cbs, &err);
      TKMEM_FREE(err);
      if (ic->conn == NULL) {
        s_web_imgs[pick].state = 3;
        s_web_imgs_inflight--;
        TKMEM_FREE(ic);
        break;
      }
    }
  }
}

static void web_img_enqueue(const char* path) {
  int32_t i;
  const char* hid = (g_web.cur_host_id != NULL) ? g_web.cur_host_id : "";
  if (path == NULL || path[0] == '\0') return;
  if (strncmp(path, "inline://", 9) == 0) return;
  if (img_cache_has(path)) return;
  for (i = 0; i < s_web_imgs_n; i++) {
    const char* ehid = (s_web_imgs[i].host_id != NULL) ? s_web_imgs[i].host_id : "";
    if (s_web_imgs[i].path != NULL && tk_str_eq(s_web_imgs[i].path, path) && tk_str_eq(ehid, hid)) {
      return;
    }
  }
  if (s_web_imgs_n >= WEB_IMG_QUEUE_MAX) return;
  s_web_imgs[s_web_imgs_n].path = xstrdup(path);
  s_web_imgs[s_web_imgs_n].host_id = (hid[0] != '\0') ? xstrdup(hid) : NULL;
  s_web_imgs[s_web_imgs_n].cwd =
      (g_web.cur_cwd != NULL && g_web.cur_cwd[0] != '\0') ? xstrdup(g_web.cur_cwd) : NULL;
  s_web_imgs[s_web_imgs_n].state = 0;
  s_web_imgs_n++;
  web_img_pump();
}

static void web_collect_item_images(item_t* it, const cJSON* content) {
  size_t i = 0;
  if (it == NULL) return;
  sb_clear(&(it->images));
  if (content != NULL) {
    img_collect_from_content_ex((cJSON*)content, g_web.cur_cwd, &(it->images), FALSE);
  }
  while (i < it->images.len && it->images.p != NULL) {
    size_t start = i;
    char* p;
    while (i < it->images.len && it->images.p[i] != '\n') i++;
    p = xstrndup(it->images.p + start, i - start);
    if (i < it->images.len) i++;
    if (p != NULL && p[0] != '\0') web_img_enqueue(p);
    TKMEM_FREE(p);
  }
}

static void web_on_image_open(const char* path) {
  if (path == NULL || path[0] == '\0') return;
#ifdef __EMSCRIPTEN__
  EM_ASM(
      {
        if (window.__piGuiImg && typeof window.__piGuiImg.open === 'function') {
          window.__piGuiImg.open(UTF8ToString($0));
        }
      },
      path);
#endif
}

static void web_load_messages_array(const cJSON* arr) {
  const cJSON* msg = NULL;
  tr_clear(&(g_web.tr));
  g_web.cur_assistant = NULL;
  if (!cJSON_IsArray(arr)) return;
  cJSON_ArrayForEach(msg, arr) {
    const char* role = jstr(msg, "role");
    const cJSON* content = cJSON_GetObjectItemCaseSensitive(msg, "content");
    if (role == NULL) continue;
    if (tk_str_eq(role, "user")) {
      item_t* it = tr_append(&(g_web.tr), IT_USER, NULL);
      if (it != NULL) {
        content_to_text(content, &(it->text));
        web_collect_item_images(it, content);
        it->settled = TRUE;
      }
    } else if (tk_str_eq(role, "assistant")) {
      sb_t th;
      sb_init(&th);
      content_to_thinking(content, &th);
      if (th.len > 0) {
        item_t* tit = tr_append(&(g_web.tr), IT_THINKING, NULL);
        if (tit != NULL) {
          sb_set(&(tit->text), sb_str(&th));
          tit->expanded = FALSE;
          tit->status = ST_DONE;
          tit->settled = TRUE;
        }
      }
      sb_free(&th);
      if (cJSON_IsArray(content)) {
        const cJSON* blk = NULL;
        cJSON_ArrayForEach(blk, content) {
          const char* bt = jstr(blk, "type");
          if (bt != NULL && tk_str_eq(bt, "toolCall")) {
            const char* tid = jstr(blk, "id");
            const char* tname = jstr(blk, "name");
            item_t* tool = (tid != NULL) ? tr_find(&(g_web.tr), tid) : NULL;
            if (tool == NULL) tool = tr_append(&(g_web.tr), IT_TOOL, tid);
            if (tool != NULL) {
              const cJSON* args = cJSON_GetObjectItemCaseSensitive(blk, "arguments");
              TKMEM_FREE(tool->tool);
              tool->tool = xstrdup(tname != NULL ? tname : "tool");
              if (args != NULL) {
                char* raw = cJSON_PrintUnformatted(args);
                if (raw != NULL) {
                  sb_set(&(tool->args), raw);
                  cJSON_free(raw);
                }
              }
              tool->expanded = FALSE;
              tool->status = ST_DONE;
              tool->settled = TRUE;
            }
          }
        }
      }
      {
        sb_t txt;
        sb_init(&txt);
        content_to_text(content, &txt);
        if (txt.len > 0) {
          item_t* it = tr_append(&(g_web.tr), IT_ASSISTANT, NULL);
          if (it != NULL) {
            sb_set(&(it->text), sb_str(&txt));
            web_collect_item_images(it, content);
            it->status = ST_DONE;
            it->settled = TRUE;
          }
        }
        sb_free(&txt);
      }
    } else if (tk_str_eq(role, "toolResult")) {
      const char* call_id = jstr(msg, "toolCallId");
      item_t* tool = (call_id != NULL) ? tr_find(&(g_web.tr), call_id) : NULL;
      if (tool == NULL) {
        tool = tr_append(&(g_web.tr), IT_TOOL, call_id);
        if (tool != NULL) {
          const char* tname = jstr(msg, "toolName");
          tool->tool = xstrdup(tname != NULL ? tname : "tool");
        }
      }
      if (tool != NULL) {
        sb_clear(&(tool->result));
        content_to_text(content, &(tool->result));
        web_collect_item_images(tool, content);
        tool->status = jbool(msg, "isError") ? ST_ERROR : ST_DONE;
        tool->settled = TRUE;
      }
    } else if (tk_str_eq(role, "system")) {
      item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
      if (it != NULL) {
        content_to_text(content, &(it->text));
        web_collect_item_images(it, content);
        it->settled = TRUE;
      }
    }
  }
  g_web.chat.follow = TRUE;
  g_web.chat_need_rebuild = TRUE;
  g_web.chat_dirty = TRUE;
  g_web.scroll_to_bottom = TRUE;
}

static void web_blocks_reset(void) {
  int32_t i;
  for (i = 0; i < 16; i++) sb_clear(&(g_web.blocks[i]));
}

static void web_blocks_join(item_t* it) {
  int32_t i;
  if (it == NULL) return;
  sb_clear(&(it->text));
  for (i = 0; i < 16; i++) {
    if (g_web.blocks[i].len > 0) sb_append(&(it->text), sb_str(&(g_web.blocks[i])));
  }
}

static void web_handle_pi_record(const cJSON* rec) {
  const char* type = jstr(rec, "type");
  if (type == NULL) return;

  if (tk_str_eq(type, "response")) {
    const char* cmd = jstr(rec, "command");
    bool_t ok = jbool(rec, "success");
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(rec, "data");
    if (!ok) {
      if (cmd != NULL && tk_str_eq(cmd, "get_entries")) {
        web_send_simple("get_messages", "msgs");
      } else {
        const char* err = jstr(rec, "error");
        if (err != NULL && err[0] != '\0') {
          item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
          if (it != NULL) sb_appendf(&(it->text), "Error (%s): %s", cmd != NULL ? cmd : "rpc", err);
          g_web.chat_dirty = TRUE;
          if (g_web.chat.follow) g_web.scroll_to_bottom = TRUE;
        }
      }
      return;
    }
    if (cmd == NULL) return;
    if (tk_str_eq(cmd, "get_state") && data != NULL) {
      const cJSON* m = cJSON_GetObjectItemCaseSensitive(data, "model");
      const char* tl = jstr(data, "thinkingLevel");
      const char* sf = jstr(data, "sessionFile");
      g_web.streaming = jbool(data, "isStreaming");
      if (sf != NULL && sf[0] != '\0' &&
          (g_web.cur_session == NULL || !tk_str_eq(g_web.cur_session, sf))) {
        TKMEM_FREE(g_web.cur_session);
        g_web.cur_session = xstrdup(sf);
        web_rebuild_sessions_ui();
      }
      if (m != NULL) {
        const char* prov = jstr(m, "provider");
        const char* mid = jstr(m, "id");
        const char* mname = jstr(m, "name");
        if (prov != NULL && mid != NULL) {
          tk_snprintf(g_web.cur_model_label, sizeof(g_web.cur_model_label), "%s/%s", prov, mid);
        } else if (mname != NULL) {
          tk_strncpy(g_web.cur_model_label, mname, sizeof(g_web.cur_model_label) - 1);
        }
      }
      if (tl != NULL && tl[0] != '\0') {
        tk_strncpy(g_web.cur_thinking_level, tl, sizeof(g_web.cur_thinking_level) - 1);
      }
      web_update_header();
    } else if (tk_str_eq(cmd, "get_available_models") && data != NULL) {
      const cJSON* arr = cJSON_GetObjectItemCaseSensitive(data, "models");
      const cJSON* it = NULL;
      web_models_free();
      cJSON_ArrayForEach(it, arr) {
        const char* prov = jstr(it, "provider");
        const char* mid = jstr(it, "id");
        const char* mname = jstr(it, "name");
        char lbl[200];
        if (mid == NULL || g_web.n_models >= WEB_MAX_MODELS) continue;
        if (prov != NULL && prov[0] != '\0') {
          tk_snprintf(lbl, sizeof(lbl), "%s/%s", prov, mid);
        } else {
          tk_strncpy(lbl, mname != NULL ? mname : mid, sizeof(lbl) - 1);
        }
        g_web.models[g_web.n_models].provider = xstrdup(prov != NULL ? prov : "");
        g_web.models[g_web.n_models].id = xstrdup(mid);
        g_web.models[g_web.n_models].label = xstrdup(lbl);
        g_web.n_models++;
      }
    } else if (tk_str_eq(cmd, "get_available_thinking_levels") && data != NULL) {
      const cJSON* arr = cJSON_GetObjectItemCaseSensitive(data, "levels");
      const cJSON* it = NULL;
      web_levels_free();
      cJSON_ArrayForEach(it, arr) {
        if (cJSON_IsString(it) && it->valuestring != NULL && g_web.n_levels < WEB_MAX_LEVELS) {
          g_web.levels[g_web.n_levels++] = xstrdup(it->valuestring);
        }
      }
    } else if (tk_str_eq(cmd, "get_session_stats") && data != NULL) {
      const cJSON* cu = cJSON_GetObjectItemCaseSensitive(data, "contextUsage");
      if (cu != NULL) {
        const cJSON* v_tok = cJSON_GetObjectItemCaseSensitive(cu, "tokens");
        const cJSON* v_pct = cJSON_GetObjectItemCaseSensitive(cu, "percent");
        double cw = jnum(cu, "contextWindow", 0);
        if (cw > 0) {
          if (cJSON_IsNumber(v_tok)) {
            double tok = v_tok->valuedouble;
            double pct = cJSON_IsNumber(v_pct) ? v_pct->valuedouble : (tok * 100.0 / cw);
            tk_snprintf(g_web.cur_usage_text, sizeof(g_web.cur_usage_text),
                        "Context %d%% (%.0fk/%.0fk)", (int)(pct + 0.5), tok / 1000.0, cw / 1000.0);
          } else {
            tk_snprintf(g_web.cur_usage_text, sizeof(g_web.cur_usage_text),
                        "Context \xe2\x80\x94 (%.0fk)", cw / 1000.0);
          }
          web_update_header();
        }
      }
    } else if (tk_str_eq(cmd, "set_model") || tk_str_eq(cmd, "set_thinking_level")) {
      web_send_simple("get_state", "st");
      if (tk_str_eq(cmd, "set_model")) web_send_simple("get_session_stats", "stats");
    } else if (tk_str_eq(cmd, "get_entries") && data != NULL) {
      const cJSON* entries = cJSON_GetObjectItemCaseSensitive(data, "entries");
      if (cJSON_IsArray(entries)) {
        cJSON* msgs = cJSON_CreateArray();
        const cJSON* e = NULL;
        cJSON_ArrayForEach(e, entries) {
          const char* et = jstr(e, "type");
          const cJSON* m = cJSON_GetObjectItemCaseSensitive(e, "message");
          if (et != NULL && tk_str_eq(et, "message") && m != NULL) {
            cJSON_AddItemToArray(msgs, cJSON_Duplicate(m, TRUE));
          }
        }
        web_load_messages_array(msgs);
        cJSON_Delete(msgs);
      } else {
        web_send_simple("get_messages", "msgs");
      }
    } else if (tk_str_eq(cmd, "get_fork_messages") && data != NULL) {
      web_fork_handle_messages(data);
    } else if (tk_str_eq(cmd, "fork") || tk_str_eq(cmd, "clone")) {
      web_fork_handle_response(data);
    } else if (tk_str_eq(cmd, "get_messages") && data != NULL) {
      web_load_messages_array(cJSON_GetObjectItemCaseSensitive(data, "messages"));
    }
    return;
  }

  if (tk_str_eq(type, "extension_ui_request")) {
    web_handle_ext_ui(rec);
    return;
  }

  if (tk_str_eq(type, "__hub_resync")) {
    web_send_simple("get_state", "st");
    web_send_simple("get_entries", "ent");
    web_send_simple("get_session_stats", "stats");
    return;
  }

  if (tk_str_eq(type, "__process_exit")) {
    const char* err_detail = jstr(rec, "stderr");
    item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
    g_web.streaming = FALSE;
    if (it != NULL) {
      if (err_detail != NULL && err_detail[0] != '\0') {
        sb_appendf(&(it->text), "pi exited (code %d): %s", (int)jnum(rec, "exitCode", 0),
                   err_detail);
      } else {
        sb_appendf(&(it->text), "pi exited (code %d)", (int)jnum(rec, "exitCode", 0));
      }
    }
    g_web.chat_dirty = TRUE;
    g_web.scroll_to_bottom = TRUE;
    web_update_header();
    return;
  }

  if (tk_str_eq(type, "agent_start")) {
    g_web.streaming = TRUE;
    g_web.turn_start_ms = now_ms();
    g_web.chat.waiting = TRUE;
    g_web.chat.wait_start_ms = g_web.turn_start_ms;
    g_web.chat_dirty = TRUE;
    web_update_header();
  } else if (tk_str_eq(type, "agent_settled") || tk_str_eq(type, "agent_end")) {
    int32_t si;
    g_web.streaming = FALSE;
    g_web.chat.waiting = FALSE;
    if (g_web.cur_assistant != NULL) {
      g_web.cur_assistant->streaming = FALSE;
      g_web.cur_assistant->settled = TRUE;
      g_web.cur_assistant->status = ST_DONE;
      g_web.cur_assistant->dirty = TRUE;
      g_web.cur_assistant = NULL;
    }
    for (si = g_web.tr.n - 1; si >= 0; si--) {
      item_t* it = g_web.tr.v[si];
      if (it == NULL) continue;
      if (it->type == IT_USER) break;
      if (it->type != IT_THINKING && it->type != IT_TOOL && it->type != IT_ASSISTANT) continue;
      if (it->streaming || !it->settled || it->status == ST_RUNNING) {
        it->streaming = FALSE;
        it->settled = TRUE;
        if (it->status == ST_RUNNING) it->status = ST_DONE;
        if (it->end_ms == 0 && it->start_ms > 0) it->end_ms = now_ms();
        it->dirty = TRUE;
      }
    }
    g_web.tr.pending = 0;
    chat_tick_live(&(g_web.chat), FALSE, 0, 0);
    g_web.chat_dirty = TRUE;
    web_send_simple("get_session_stats", "stats");
    web_update_header();
  } else if (tk_str_eq(type, "message_start")) {
    const cJSON* msg = cJSON_GetObjectItemCaseSensitive(rec, "message");
    const char* role = jstr(msg, "role");
    if (role != NULL && tk_str_eq(role, "user")) {
      item_t* it = tr_append(&(g_web.tr), IT_USER, NULL);
      if (it != NULL) {
        const cJSON* meta = cJSON_GetObjectItemCaseSensitive(msg, "meta");
        const cJSON* caller = meta == NULL ? NULL : cJSON_GetObjectItemCaseSensitive(meta, "caller");
        const cJSON* content = cJSON_GetObjectItemCaseSensitive(msg, "content");
        if (cJSON_IsString(caller) && caller->valuestring != NULL)
          sb_append(&(it->caller), caller->valuestring);
        content_to_text(content, &(it->text));
        web_collect_item_images(it, content);
        it->settled = TRUE;
        it->dirty = TRUE;
      }
      g_web.chat_dirty = TRUE;
      if (g_web.chat.follow) g_web.scroll_to_bottom = TRUE;
    } else if (role != NULL && tk_str_eq(role, "assistant")) {
      item_t* it = tr_append(&(g_web.tr), IT_ASSISTANT, NULL);
      g_web.chat.waiting = FALSE;
      if (it != NULL) {
        it->streaming = TRUE;
        it->status = ST_RUNNING;
        it->dirty = TRUE;
        g_web.cur_assistant = it;
        web_blocks_reset();
      }
      g_web.chat_dirty = TRUE;
      if (g_web.chat.follow) g_web.scroll_to_bottom = TRUE;
    }
  } else if (tk_str_eq(type, "message_update")) {
    const cJSON* ev = cJSON_GetObjectItemCaseSensitive(rec, "assistantMessageEvent");
    const char* et = jstr(ev, "type");
    int32_t idx = (int32_t)jnum(ev, "contentIndex", 0);
    if (idx < 0 || idx >= 16) idx = 0;
    if (et == NULL) return;
    if (tk_str_eq(et, "text_start")) {
      sb_clear(&(g_web.blocks[idx]));
    } else if (tk_str_eq(et, "text_delta")) {
      const char* delta = jstr(ev, "delta");
      if (delta != NULL && g_web.cur_assistant != NULL) {
        sb_append(&(g_web.blocks[idx]), delta);
        sb_append(&(g_web.cur_assistant->text), delta);
        g_web.cur_assistant->dirty = TRUE;
        g_web.chat_dirty = TRUE;
        if (g_web.chat.follow) g_web.scroll_to_bottom = TRUE;
      }
    } else if (tk_str_eq(et, "text_end")) {
      const char* content = jstr(ev, "content");
      if (content != NULL && g_web.cur_assistant != NULL) {
        sb_set(&(g_web.blocks[idx]), content);
        web_blocks_join(g_web.cur_assistant);
        g_web.cur_assistant->dirty = TRUE;
        g_web.chat_dirty = TRUE;
      }
    } else if (tk_str_eq(et, "thinking_start")) {
      item_t* th = tr_append(&(g_web.tr), IT_THINKING, NULL);
      if (th != NULL) {
        th->expanded = FALSE;
        th->status = ST_RUNNING;
        th->start_ms = now_ms();
        th->dirty = TRUE;
      }
      g_web.chat_dirty = TRUE;
    } else if (tk_str_eq(et, "thinking_delta")) {
      item_t* th = tr_last(&(g_web.tr), IT_THINKING);
      const char* delta = jstr(ev, "delta");
      if (th != NULL && delta != NULL) {
        sb_append(&(th->text), delta);
        th->dirty = TRUE;
        g_web.chat_dirty = TRUE;
      }
    } else if (tk_str_eq(et, "thinking_end")) {
      item_t* th = tr_last(&(g_web.tr), IT_THINKING);
      const char* content = jstr(ev, "content");
      if (th != NULL) {
        if (content != NULL && content[0] != '\0') sb_set(&(th->text), content);
        th->status = ST_DONE;
        th->settled = TRUE;
        th->end_ms = now_ms();
        th->dirty = TRUE;
        g_web.chat_dirty = TRUE;
      }
    }
  } else if (tk_str_eq(type, "message_end")) {
    const cJSON* msg = cJSON_GetObjectItemCaseSensitive(rec, "message");
    const char* role = jstr(msg, "role");
    if (role != NULL && tk_str_eq(role, "assistant") && g_web.cur_assistant != NULL) {
      const cJSON* content = cJSON_GetObjectItemCaseSensitive(msg, "content");
      sb_clear(&(g_web.cur_assistant->text));
      content_to_text(content, &(g_web.cur_assistant->text));
      web_collect_item_images(g_web.cur_assistant, content);
      g_web.cur_assistant->streaming = FALSE;
      g_web.cur_assistant->settled = TRUE;
      g_web.cur_assistant->status = ST_DONE;
      g_web.cur_assistant->dirty = TRUE;
      g_web.cur_assistant = NULL;
      g_web.chat_dirty = TRUE;
      web_send_simple("get_session_stats", "stats");
    } else if (role != NULL && tk_str_eq(role, "user")) {
      item_t* it = tr_last(&(g_web.tr), IT_USER);
      if (it != NULL) {
        const cJSON* content = cJSON_GetObjectItemCaseSensitive(msg, "content");
        sb_clear(&(it->text));
        content_to_text(content, &(it->text));
        web_collect_item_images(it, content);
        it->settled = TRUE;
        it->dirty = TRUE;
        g_web.chat_dirty = TRUE;
      }
    }
  } else if (tk_str_eq(type, "tool_execution_start")) {
    const char* id = jstr(rec, "toolCallId");
    const char* name = jstr(rec, "toolName");
    item_t* it = tr_find(&(g_web.tr), id);
    if (it == NULL) it = tr_append(&(g_web.tr), IT_TOOL, id);
    if (it != NULL) {
      TKMEM_FREE(it->tool);
      it->tool = xstrdup(name == NULL ? "tool" : name);
      it->status = ST_RUNNING;
      it->expanded = FALSE;
      it->dirty = TRUE;
      {
        const cJSON* args = cJSON_GetObjectItemCaseSensitive(rec, "args");
        if (args != NULL) {
          char* raw = cJSON_PrintUnformatted(args);
          if (raw != NULL) {
            sb_set(&(it->args), raw);
            cJSON_free(raw);
          }
        }
      }
      g_web.chat_dirty = TRUE;
      if (g_web.chat.follow) g_web.scroll_to_bottom = TRUE;
    }
  } else if (tk_str_eq(type, "tool_execution_update")) {
    const char* id = jstr(rec, "toolCallId");
    item_t* it = tr_find(&(g_web.tr), id);
    if (it != NULL) {
      const cJSON* partial = cJSON_GetObjectItemCaseSensitive(rec, "partialResult");
      if (partial != NULL) {
        sb_clear(&(it->result));
        content_to_text(cJSON_GetObjectItemCaseSensitive(partial, "content"), &(it->result));
        it->dirty = TRUE;
        g_web.chat_dirty = TRUE;
      }
    }
  } else if (tk_str_eq(type, "tool_execution_end")) {
    const char* id = jstr(rec, "toolCallId");
    item_t* it = tr_find(&(g_web.tr), id);
    if (it != NULL) {
      const cJSON* res = cJSON_GetObjectItemCaseSensitive(rec, "result");
      it->status = jbool(rec, "isError") ? ST_ERROR : ST_DONE;
      it->settled = TRUE;
      it->dirty = TRUE;
      if (res != NULL) {
        const cJSON* content = cJSON_GetObjectItemCaseSensitive(res, "content");
        sb_clear(&(it->result));
        content_to_text(content, &(it->result));
        web_collect_item_images(it, content);
      }
      g_web.chat_dirty = TRUE;
    }
  } else if (tk_str_eq(type, "turn_end") || tk_str_eq(type, "compaction_end")) {
    web_send_simple("get_session_stats", "stats");
  }
}

/* ==================== 订阅连接回调 ==================== */

static int64_t s_pending_from_seq = 0;

static void sub_on_ready(void* ctx, remote_async_t* c) {
  cJSON* req = cJSON_CreateObject();
  char* txt;
  (void)ctx;
  if (req == NULL) return;
  cJSON_AddStringToObject(req, "type", "__agent");
  cJSON_AddStringToObject(req, "action", "subscribe");
  if (g_web.cur_host_id != NULL && g_web.cur_host_id[0] != '\0') {
    cJSON_AddStringToObject(req, "hostId", g_web.cur_host_id);
  }
  cJSON_AddStringToObject(req, "cwd", g_web.cur_cwd == NULL ? "" : g_web.cur_cwd);
  if (g_web.cur_session != NULL && g_web.cur_session[0] != '\0') {
    cJSON_AddStringToObject(req, "sessionPath", g_web.cur_session);
  }
  cJSON_AddNumberToObject(req, "fromSeq", (double)s_pending_from_seq);
  cJSON_AddStringToObject(req, "clientId", g_web.client_id);
  txt = cJSON_PrintUnformatted(req);
  cJSON_Delete(req);
  if (txt != NULL) {
    remote_async_send_json(c, txt);
    cJSON_free(txt);
  }
  web_update_header();
}

static void sub_on_json(void* ctx, remote_async_t* c, const char* line) {
  (void)ctx;
  (void)c;
  if (!g_web.sub_hello_ok) {
    cJSON* root = cJSON_Parse(line);
    if (root == NULL) return;
    if (tk_str_eq(jstr(root, "type"), "__hub") && tk_str_eq(jstr(root, "op"), "hello")) {
      if (!jbool(root, "ok")) {
        const char* err = jstr(root, "error");
        item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
        if (it != NULL) sb_set(&(it->text), err != NULL ? err : "subscribe failed");
        g_web.chat_dirty = TRUE;
        cJSON_Delete(root);
        return;
      }
      g_web.sub_hello_ok = TRUE;
      g_web.has_connected_once = TRUE;
      g_web.hub_seq = (int64_t)jnum(root, "seq", 0);
      g_web.last_need_resync = jbool(root, "needResync");
      cJSON_Delete(root);
      if (s_pending_from_seq == 0 || g_web.last_need_resync) {
        web_send_simple("get_state", "st");
        web_send_simple("get_entries", "ent");
      } else {
        web_send_simple("get_state", "st");
      }
      web_send_simple("get_available_models", "mods");
      web_send_simple("get_available_thinking_levels", "lvls");
      web_send_simple("get_session_stats", "stats");
      web_update_header();
      return;
    }
    cJSON_Delete(root);
    return;
  }

  {
    char* pi_json = NULL;
    bool_t resync = FALSE;
    if (remote_hub_unwrap_line(line, &(g_web.hub_seq), &resync, &pi_json)) {
      if (resync) g_web.last_need_resync = TRUE;
      if (pi_json != NULL) {
        cJSON* rec = cJSON_Parse(pi_json);
        TKMEM_FREE(pi_json);
        if (rec != NULL) {
          web_handle_pi_record(rec);
          cJSON_Delete(rec);
        }
      }
      web_update_header();
    }
  }
}

static void sub_on_close(void* ctx, remote_async_t* c, const char* err) {
  (void)ctx;
  if (g_web.sub_conn == c) {
    g_web.sub_conn = NULL;
    g_web.sub_hello_ok = FALSE;
    g_web.streaming = FALSE;
    {
      item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
      if (it != NULL) sb_appendf(&(it->text), "Disconnected: %s", err == NULL ? "closed" : err);
      g_web.chat_dirty = TRUE;
    }
    web_update_header();
  }
}

static void web_subscribe_session(const char* cwd, const char* session_path, const char* title,
                                  const char* proj_name, const char* host_id, int64_t from_seq) {
  remote_async_cbs_t cbs;
  char* err = NULL;
  if (g_web.list_conn != NULL && !web_is_desktop()) {
    remote_async_t* old_list = g_web.list_conn;
    g_web.list_conn = NULL;
    remote_async_close(old_list);
  }
  if (g_web.sub_conn != NULL) {
    remote_async_t* old = g_web.sub_conn;
    g_web.sub_conn = NULL;
    remote_async_close(old);
  }
  if (host_id != g_web.cur_host_id) {
    TKMEM_FREE(g_web.cur_host_id);
    g_web.cur_host_id = (host_id != NULL && host_id[0] != '\0') ? xstrdup(host_id) : NULL;
  }
  if (cwd != g_web.cur_cwd) {
    TKMEM_FREE(g_web.cur_cwd);
    g_web.cur_cwd = xstrdup(cwd == NULL ? "" : cwd);
  }
  if (session_path != g_web.cur_session) {
    TKMEM_FREE(g_web.cur_session);
    g_web.cur_session = xstrdup(session_path == NULL ? "" : session_path);
  }
  if (title != g_web.cur_title) {
    TKMEM_FREE(g_web.cur_title);
    g_web.cur_title = title != NULL ? xstrdup(title) : NULL;
  }
  if (proj_name != g_web.cur_proj_name) {
    TKMEM_FREE(g_web.cur_proj_name);
    g_web.cur_proj_name = (proj_name != NULL && proj_name[0] != '\0') ? xstrdup(proj_name) : NULL;
  }
  s_pending_from_seq = from_seq;
  g_web.sub_hello_ok = FALSE;
  g_web.fork_wait_msgs = FALSE;
  web_q_clear();
  web_mention_close();
  web_mention_fetch(g_web.cur_host_id, g_web.cur_cwd);
  if (from_seq == 0) {
    g_web.hub_seq = 0;
    g_web.cur_usage_text[0] = '\0';
    tr_clear(&(g_web.tr));
    g_web.cur_assistant = NULL;
  }
  web_set_view(VIEW_CHAT);
  web_rebuild_sessions_ui();
  web_rebuild_chat();

  memset(&cbs, 0, sizeof(cbs));
  cbs.on_ready = sub_on_ready;
  cbs.on_json = sub_on_json;
  cbs.on_close = sub_on_close;
  g_web.sub_conn = remote_async_connect(g_web.hub_url, g_web.token, &cbs, &err);
  if (g_web.sub_conn == NULL) {
    item_t* it = tr_append(&(g_web.tr), IT_SYSTEM, NULL);
    if (it != NULL) sb_set(&(it->text), err != NULL ? err : "Failed to connect Hub");
    TKMEM_FREE(err);
    g_web.chat_dirty = TRUE;
  }
  web_update_header();
}

/* ==================== 会话列表与项目分组（桌面侧栏 & 手机列表共用，支持多主机网关中继） ==================== */

static bool_t host_id_eq(const char* a, const char* b) {
  const char* sa = (a == NULL) ? "" : a;
  const char* sb = (b == NULL) ? "" : b;
  return tk_str_eq(sa, sb) ? TRUE : FALSE;
}

static void web_sessions_free(void) {
  int32_t i;
  for (i = 0; i < g_web.n_sessions; i++) {
    TKMEM_FREE(g_web.sessions[i].host_id);
    TKMEM_FREE(g_web.sessions[i].cwd);
    TKMEM_FREE(g_web.sessions[i].path);
    TKMEM_FREE(g_web.sessions[i].title);
    TKMEM_FREE(g_web.sessions[i].proj);
  }
  TKMEM_FREE(g_web.sessions);
  g_web.sessions = NULL;
  g_web.n_sessions = 0;

  for (i = 0; i < g_web.n_projects; i++) {
    TKMEM_FREE(g_web.projects[i].host_id);
    TKMEM_FREE(g_web.projects[i].dir);
    TKMEM_FREE(g_web.projects[i].name);
  }
  TKMEM_FREE(g_web.projects);
  g_web.projects = NULL;
  g_web.n_projects = 0;

  for (i = 0; i < g_web.n_hosts; i++) {
    TKMEM_FREE(g_web.hosts[i].name);
    TKMEM_FREE(g_web.hosts[i].err);
  }
  TKMEM_FREE(g_web.hosts);
  g_web.hosts = NULL;
  g_web.n_hosts = 0;
}

static ret_t on_local_host_toggle(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  g_web.local_collapsed = !g_web.local_collapsed;
  web_rebuild_sessions_ui();
  return RET_STOP;
}

static ret_t on_remote_all_toggle(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  g_web.remote_all_collapsed = !g_web.remote_all_collapsed;
  web_rebuild_sessions_ui();
  return RET_STOP;
}

static ret_t on_host_toggle(void* ctx, event_t* e) {
  int32_t hi = (int32_t)(intptr_t)ctx;
  (void)e;
  if (hi >= 0 && hi < g_web.n_hosts) {
    g_web.hosts[hi].collapsed = !g_web.hosts[hi].collapsed;
    web_rebuild_sessions_ui();
  }
  return RET_STOP;
}

static ret_t on_project_toggle(void* ctx, event_t* e) {
  int32_t pi = (int32_t)(intptr_t)ctx;
  (void)e;
  if (pi >= 0 && pi < g_web.n_projects) {
    g_web.projects[pi].collapsed = !g_web.projects[pi].collapsed;
    web_rebuild_sessions_ui();
  }
  return RET_STOP;
}

static ret_t on_project_new_session(void* ctx, event_t* e) {
  int32_t pi = (int32_t)(intptr_t)ctx;
  (void)e;
  if (pi >= 0 && pi < g_web.n_projects) {
    web_proj_item_t* p = &g_web.projects[pi];
    web_subscribe_session(p->dir, "", "New session", p->name, p->host_id, 0);
  }
  return RET_STOP;
}

static ret_t on_session_click(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  if (idx >= 0 && idx < g_web.n_sessions) {
    web_sess_item_t* s = &g_web.sessions[idx];
    if (s->damaged) {
      set_label_text(g_web.lb_state, "Damaged session (missing header) — delete from sidebar");
      return RET_STOP;
    }
    web_subscribe_session(s->cwd, s->path, s->title, s->proj, s->host_id, 0);
  }
  return RET_STOP;
}

static ret_t on_session_del_click(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  if (idx >= 0 && idx < g_web.n_sessions) {
    web_sess_item_t* s = &g_web.sessions[idx];
    web_delete_session_req(s->host_id, s->path, s->title);
  }
  return RET_STOP;
}

static void web_render_host_projects(const char* want_host, int32_t sv_w, int32_t* py,
                                     int32_t* p_visible_sessions, bool_t remote) {
  int32_t pi, i;
  for (pi = 0; pi < g_web.n_projects; pi++) {
    web_proj_item_t* p = &g_web.projects[pi];
    bool_t host_match;
    bool_t proj_match;
    int32_t match_cnt = 0;
    if (!host_id_eq(p->host_id, want_host)) continue;
    host_match = (want_host != NULL && want_host[0] != '\0' &&
                  str_contains_ci(want_host, g_web.filter_text));
    proj_match = host_match || str_contains_ci(p->name, g_web.filter_text);
    for (i = 0; i < g_web.n_sessions; i++) {
      if (g_web.sessions[i].proj_idx != pi) continue;
      if (proj_match || str_contains_ci(g_web.sessions[i].title, g_web.filter_text) ||
          str_contains_ci(dir_basename(g_web.sessions[i].path), g_web.filter_text)) {
        match_cnt++;
      }
    }
    if (!proj_match && match_cnt == 0) continue;

    /* 项目分组标题行（复刻桌面 side_project_row / side_project_row_remote + 右侧 + 新建按钮） */
    {
      int32_t row_x = remote ? 20 : 12;
      int32_t row_w = sv_w - row_x - (remote ? 14 : 12);
      widget_t* prow = list_item_create(g_web.sv_sessions, row_x, *py, row_w, 34);
      widget_t* plb;
      widget_t* pplus;
      char ptxt[192];
      widget_use_style(prow, remote ? (p->collapsed ? "side_project_row_remote"
                                                    : "side_project_row_remote_open")
                                    : (p->collapsed ? "side_project_row" : "side_project_row_open"));
      widget_on(prow, EVT_CLICK, on_project_toggle, (void*)(intptr_t)pi);

      plb = label_create(prow, 10, 0, tk_max(40, row_w - 42), 34);
      style_text(plb, p->collapsed ? "#C9D1D9" : "#F0F6FC", 14);
      widget_set_style_str(plb, "normal:text_align_h", "left");
      widget_set_prop_bool(plb, WIDGET_PROP_ELLIPSES, TRUE);
      widget_set_sensitive(plb, FALSE);
      tk_snprintf(ptxt, sizeof(ptxt), "%s %s", p->collapsed ? "\xe2\x96\xb8" : "\xe2\x96\xbe",
                  (p->name != NULL && p->name[0] != '\0') ? p->name : "project");
      set_label_text(plb, ptxt);

      pplus = button_create(prow, row_w - 30, 5, 24, 24);
      widget_use_style(pplus, remote ? "side_remote_plus" : "side_plus");
      set_label_text(pplus, "+");
      widget_on(pplus, EVT_CLICK, on_project_new_session, (void*)(intptr_t)pi);
      *py += 38;
    }

    if (!p->collapsed || g_web.filter_text[0] != '\0') {
      for (i = 0; i < g_web.n_sessions; i++) {
        web_sess_item_t* s = &g_web.sessions[i];
        bool_t active;
        int32_t row_h = web_is_desktop() ? 32 : 42;
        int32_t row_x = remote ? 26 : 12;
        int32_t row_w = sv_w - row_x - (remote ? 14 : 12);
        widget_t* srow;
        widget_t* slb;
        char stxt[256];
        const char* base_title;
        if (s->proj_idx != pi) continue;
        base_title =
            (s->title != NULL && s->title[0] != '\0') ? s->title : dir_basename(s->path);
        if (!proj_match && !str_contains_ci(base_title, g_web.filter_text)) continue;
        (*p_visible_sessions)++;

        active = (g_web.cur_session != NULL && s->path != NULL &&
                  tk_str_eq(g_web.cur_session, s->path) &&
                  host_id_eq(g_web.cur_host_id, s->host_id))
                     ? TRUE
                     : FALSE;
        srow = list_item_create(g_web.sv_sessions, row_x, *py, row_w, row_h);
        widget_use_style(srow, remote ? (active ? "side_remote_item_active" : "side_remote_item")
                                      : (active ? "side_item_active" : "side_item"));
        widget_on(srow, EVT_CLICK, on_session_click, (void*)(intptr_t)i);

        if (active) {
          widget_t* bar = view_create(srow, 0, 6, 3, row_h - 12);
          widget_use_style(bar, "side_active_bar");
          widget_set_sensitive(bar, FALSE);
        }

        slb = label_create(srow, 14, 0, tk_max(40, row_w - 44), row_h);
        style_text(slb, s->damaged ? "#D9A05B" : (active ? "#F0F6FC" : "#9CA3AF"), 13);
        widget_set_style_str(slb, "normal:text_align_h", "left");
        widget_set_prop_bool(slb, WIDGET_PROP_ELLIPSES, TRUE);
        widget_set_sensitive(slb, FALSE);
        if (s->damaged) {
          tk_snprintf(stxt, sizeof(stxt), "! [Damaged] %s", base_title);
        } else {
          tk_snprintf(stxt, sizeof(stxt), "%s %s", active ? "\xe2\x80\xa2" : "\xe2\x97\xa6",
                      base_title);
        }
        set_label_text(slb, stxt);

        {
          widget_t* bdel = button_create(srow, row_w - 26, (row_h - 22) / 2, 22, 22);
          style_btn(bdel, "#00000000", "#6F7F99", 4, 13);
          widget_set_style_str(bdel, "over:bg_color", "#3A1F29");
          widget_set_style_str(bdel, "over:text_color", "#F85149");
          widget_set_style_str(bdel, "pressed:bg_color", "#4D2634");
          widget_set_style_str(bdel, "pressed:text_color", "#FFFFFF");
          set_label_text(bdel, "\xc3\x97"); /* × */
          widget_on(bdel, EVT_CLICK, on_session_del_click, (void*)(intptr_t)i);
        }
        *py += row_h + 2;
      }
    }
    *py += 4;
  }
}

static void web_rebuild_sessions_ui(void) {
  int32_t hi;
  int32_t y = 6;
  int32_t sv_w;
  int32_t visible_sessions = 0;
  char foot[128];
  if (g_web.sv_sessions == NULL) return;
  sv_w = g_web.sv_sessions->w > 0 ? g_web.sv_sessions->w : 280;
  widget_destroy_children(g_web.sv_sessions);

  /* 1) 所连主 Hub 本机项目分组（点击标签一键折叠/展开） */
  {
    widget_t* sec_row = list_item_create(g_web.sv_sessions, 10, y, sv_w - 20, 22);
    widget_t* sec = label_create(sec_row, 4, 0, tk_max(40, sv_w - 28), 22);
    char hdr[160];
    widget_set_name(sec_row, "sec_local");
    widget_use_style(sec_row, "side_section_row");
    widget_on(sec_row, EVT_CLICK, on_local_host_toggle, NULL);
    widget_use_style(sec, "side_section");
    widget_set_prop_bool(sec, WIDGET_PROP_ELLIPSES, TRUE);
    widget_set_sensitive(sec, FALSE);
    if (g_web.hub_hostname[0] != '\0') {
      tk_snprintf(hdr, sizeof(hdr), "%s Local Hub · %s",
                  g_web.local_collapsed ? "\xe2\x96\xb8" : "\xe2\x96\xbe", g_web.hub_hostname);
    } else {
      tk_snprintf(hdr, sizeof(hdr), "%s Local Hub",
                  g_web.local_collapsed ? "\xe2\x96\xb8" : "\xe2\x96\xbe");
    }
    set_label_text(sec, hdr);
    y += 24;
  }

  if (g_web.n_projects == 0 && g_web.n_sessions == 0 && g_web.n_hosts == 0) {
    widget_t* lb = label_create(g_web.sv_sessions, 14, y + 8, sv_w - 28, 30);
    style_text(lb, "#8B949E", 13);
    widget_set_style_str(lb, "normal:text_align_h", "left");
    set_label_text(lb, "No sessions found on Hub.");
    scroll_view_set_virtual_h(g_web.sv_sessions, y + 60);
    tk_snprintf(foot, sizeof(foot), "0 projects · 0 sessions");
    set_label_text(g_web.lb_side_foot, foot);
    widget_invalidate_force(g_web.sv_sessions, NULL);
    return;
  }

  if (!g_web.local_collapsed || g_web.filter_text[0] != '\0') {
    web_render_host_projects("", sv_w, &y, &visible_sessions, FALSE);
  }

  /* 2) 远端机器工作区（复刻桌面端：Remote hosts 总开关 + 每台远端独立蓝色容器/左强调条/徽章） */
  if (g_web.n_hosts > 0) {
    y += 8;
    {
      widget_t* rsec_row = list_item_create(g_web.sv_sessions, 10, y, sv_w - 20, 22);
      widget_t* rsec = label_create(rsec_row, 4, 0, tk_max(40, sv_w - 28), 22);
      char rhdr[96];
      widget_set_name(rsec_row, "sec_remote");
      widget_use_style(rsec_row, "side_section_row");
      widget_on(rsec_row, EVT_CLICK, on_remote_all_toggle, NULL);
      widget_use_style(rsec, "side_section_remote");
      widget_set_prop_bool(rsec, WIDGET_PROP_ELLIPSES, TRUE);
      widget_set_sensitive(rsec, FALSE);
      tk_snprintf(rhdr, sizeof(rhdr), "%s Remote hosts (%d)",
                  g_web.remote_all_collapsed ? "\xe2\x96\xb8" : "\xe2\x96\xbe", (int)g_web.n_hosts);
      set_label_text(rsec, rhdr);
      y += 26;
    }

    if (!g_web.remote_all_collapsed || g_web.filter_text[0] != '\0') {
      for (hi = 0; hi < g_web.n_hosts; hi++) {
        web_host_item_t* h = &g_web.hosts[hi];
        int32_t gy = y;
        int32_t row_w = sv_w - 28;
        widget_t* panel;
        widget_t* bar;
        widget_t* hrow;
        widget_t* chev;
        widget_t* hname;
        widget_t* badge;
        int32_t ph;

        if (hi > 0) {
          y += 8;
          gy = y;
        }
        panel = view_create(g_web.sv_sessions, 12, gy, 1, 44);
        widget_use_style(panel, "side_tree_line_remote");
        if (!h->online) {
          style_bg(panel, "#4D2630");
        }
        widget_set_sensitive(panel, FALSE);
        bar = NULL;

        y += 4;
        hrow = list_item_create(g_web.sv_sessions, 10, y, sv_w - 20, 32);
        widget_use_style(hrow, h->online ? "side_remote_head" : "side_remote_head_offline");
        widget_on(hrow, EVT_CLICK, on_host_toggle, (void*)(intptr_t)hi);

        chev = label_create(hrow, 6, 0, 14, 32);
        widget_use_style(chev, "side_remote_chev");
        widget_set_sensitive(chev, FALSE);
        set_label_text(chev, h->collapsed ? "\xe2\x96\xb8" : "\xe2\x96\xbe");

        {
          widget_t* srv = view_create(hrow, 22, 8, 16, 16);
          if (srv != NULL) {
            widget_set_sensitive(srv, FALSE);
            widget_on(srv, EVT_AFTER_PAINT, on_web_server_icon_paint,
                      (void*)(intptr_t)(h->online ? 1 : 0));
          }
        }

        hname = label_create(hrow, 42, 0, tk_max(40, (sv_w - 20) - 42 - 62), 32);
        widget_use_style(hname, "side_remote_host_name");
        style_text(hname, h->online ? "#E6EDF3" : "#E5B7BF", 14);
        widget_set_prop_bool(hname, WIDGET_PROP_ELLIPSES, TRUE);
        widget_set_sensitive(hname, FALSE);
        set_label_text(hname, h->name != NULL ? h->name : "remote");

        badge = label_create(hrow, (sv_w - 20) - 58, 6, 54, 20);
        widget_use_style(badge, h->online ? "side_remote_badge" : "side_remote_badge_offline");
        widget_set_sensitive(badge, FALSE);
        set_label_text(badge, h->online ? "Remote" : "Offline");
        y += 36;

        if (!h->collapsed || g_web.filter_text[0] != '\0') {
          if (!h->online) {
            widget_t* off = label_create(g_web.sv_sessions, 22, y, sv_w - 40, 22);
            style_text(off, "#9E7E87", 12);
            widget_set_style_str(off, "normal:text_align_h", "left");
            widget_set_prop_bool(off, WIDGET_PROP_ELLIPSES, TRUE);
            set_label_text(off, (h->err != NULL && h->err[0] != '\0') ? h->err : "Host offline");
            y += 26;
          } else {
            web_render_host_projects(h->name, sv_w, &y, &visible_sessions, TRUE);
          }
        }
        ph = tk_max(38, y - gy + 2);
        if (ph > 40) {
          widget_move_resize(panel, 17, gy + 32, 1, tk_max(1, ph - 36));
        } else {
          widget_set_visible(panel, FALSE);
        }
        (void)bar;
        y = gy + ph;
      }
    }
  }

  scroll_view_set_virtual_h(g_web.sv_sessions, y + 12);
  if (g_web.n_hosts > 0) {
    tk_snprintf(foot, sizeof(foot), "%d hosts · %d projects · %d sessions",
                (int)(1 + g_web.n_hosts), (int)g_web.n_projects,
                (int)(g_web.filter_text[0] != '\0' ? visible_sessions : g_web.n_sessions));
  } else {
    tk_snprintf(foot, sizeof(foot), "%d projects · %d sessions", (int)g_web.n_projects,
                (int)(g_web.filter_text[0] != '\0' ? visible_sessions : g_web.n_sessions));
  }
  set_label_text(g_web.lb_side_foot, foot);
  widget_invalidate_force(g_web.sv_sessions, NULL);
}

static void list_on_ready(void* ctx, remote_async_t* c) {
  (void)ctx;
  remote_async_send_json(
      c, "{\"type\":\"__agent\",\"action\":\"list_sessions\",\"includeRemote\":true}");
}

static void list_on_json(void* ctx, remote_async_t* c, const char* line) {
  cJSON* root = cJSON_Parse(line);
  (void)ctx;
  if (root != NULL && jbool(root, "ok")) {
    const cJSON* projs = cJSON_GetObjectItemCaseSensitive(root, "projects");
    const cJSON* rhosts = cJSON_GetObjectItemCaseSensitive(root, "remoteHosts");
    const char* hn = jstr(root, "hostname");
    const cJSON* pj = NULL;
    const cJSON* rh = NULL;
    int32_t total_p = 0;
    int32_t total_s = 0;
    int32_t total_h = 0;
    char* prev_hosts[32];
    int32_t n_prev_hosts = 0;
    char* prev_p_host[128];
    char* prev_p_dir[128];
    int32_t n_prev_projs = 0;
    int32_t k;
    for (k = 0; k < g_web.n_hosts && n_prev_hosts < 32; k++) {
      if (g_web.hosts[k].collapsed && g_web.hosts[k].name != NULL) {
        prev_hosts[n_prev_hosts++] = xstrdup(g_web.hosts[k].name);
      }
    }
    for (k = 0; k < g_web.n_projects && n_prev_projs < 128; k++) {
      if (g_web.projects[k].collapsed && g_web.projects[k].dir != NULL) {
        prev_p_host[n_prev_projs] =
            g_web.projects[k].host_id != NULL ? xstrdup(g_web.projects[k].host_id) : NULL;
        prev_p_dir[n_prev_projs] = xstrdup(g_web.projects[k].dir);
        n_prev_projs++;
      }
    }
    web_sessions_free();
    if (hn != NULL && hn[0] != '\0') {
      tk_strncpy(g_web.hub_hostname, hn, sizeof(g_web.hub_hostname) - 1);
    }
    if (cJSON_IsArray(rhosts)) {
      total_h = cJSON_GetArraySize(rhosts);
      if (total_h > 0) {
        g_web.hosts = (web_host_item_t*)TKMEM_ZALLOCN(web_host_item_t, total_h);
        cJSON_ArrayForEach(rh, rhosts) {
          const char* rname = jstr(rh, "name");
          const char* rerr = jstr(rh, "error");
          bool_t was_collapsed = FALSE;
          if (rname == NULL || rname[0] == '\0' || g_web.hosts == NULL ||
              g_web.n_hosts >= total_h) {
            continue;
          }
          for (k = 0; k < n_prev_hosts; k++) {
            if (prev_hosts[k] != NULL && tk_str_eq(prev_hosts[k], rname)) {
              was_collapsed = TRUE;
              break;
            }
          }
          g_web.hosts[g_web.n_hosts].name = xstrdup(rname);
          g_web.hosts[g_web.n_hosts].online = jbool(rh, "online");
          g_web.hosts[g_web.n_hosts].collapsed = was_collapsed;
          g_web.hosts[g_web.n_hosts].err = rerr != NULL ? xstrdup(rerr) : NULL;
          g_web.n_hosts++;
        }
      }
    }
    cJSON_ArrayForEach(pj, projs) {
      const cJSON* ss = cJSON_GetObjectItemCaseSensitive(pj, "sessions");
      total_p++;
      if (cJSON_IsArray(ss)) total_s += cJSON_GetArraySize(ss);
    }
    if (total_p > 0) {
      g_web.projects = (web_proj_item_t*)TKMEM_ZALLOCN(web_proj_item_t, total_p);
    }
    if (total_s > 0) {
      g_web.sessions = (web_sess_item_t*)TKMEM_ZALLOCN(web_sess_item_t, total_s);
    }
    cJSON_ArrayForEach(pj, projs) {
      const char* phost = jstr(pj, "hostId");
      const char* pdir = jstr(pj, "dir");
      const char* pname = jstr(pj, "name");
      const cJSON* ss = cJSON_GetObjectItemCaseSensitive(pj, "sessions");
      const cJSON* si = NULL;
      int32_t pidx = g_web.n_projects;
      if (g_web.projects != NULL && pidx < total_p) {
        bool_t p_was_collapsed = FALSE;
        for (k = 0; k < n_prev_projs; k++) {
          if (host_id_eq(prev_p_host[k], phost) && prev_p_dir[k] != NULL && pdir != NULL &&
              tk_str_eq(prev_p_dir[k], pdir)) {
            p_was_collapsed = TRUE;
            break;
          }
        }
        g_web.projects[pidx].host_id =
            (phost != NULL && phost[0] != '\0') ? xstrdup(phost) : NULL;
        g_web.projects[pidx].dir = xstrdup(pdir != NULL ? pdir : "");
        g_web.projects[pidx].name =
            xstrdup((pname != NULL && pname[0] != '\0') ? pname : dir_basename(pdir));
        g_web.projects[pidx].collapsed = p_was_collapsed;
        g_web.n_projects++;
      }
      cJSON_ArrayForEach(si, ss) {
        const char* shost = jstr(si, "hostId");
        const char* sp = jstr(si, "path");
        const char* scwd = jstr(si, "cwd");
        const char* stitle = jstr(si, "title");
        const char* eff_host =
            (shost != NULL && shost[0] != '\0') ? shost : ((phost != NULL && phost[0] != '\0') ? phost : NULL);
        if (sp == NULL || g_web.sessions == NULL || g_web.n_sessions >= total_s) continue;
        g_web.sessions[g_web.n_sessions].host_id = eff_host != NULL ? xstrdup(eff_host) : NULL;
        g_web.sessions[g_web.n_sessions].cwd =
            xstrdup(scwd != NULL ? scwd : (pdir != NULL ? pdir : ""));
        g_web.sessions[g_web.n_sessions].path = xstrdup(sp);
        g_web.sessions[g_web.n_sessions].title = xstrdup(stitle != NULL ? stitle : "");
        g_web.sessions[g_web.n_sessions].proj =
            xstrdup((pname != NULL && pname[0] != '\0') ? pname : dir_basename(pdir));
        g_web.sessions[g_web.n_sessions].proj_idx = pidx;
        g_web.sessions[g_web.n_sessions].mtime_ms = (int64_t)jnum(si, "mtime_ms", 0);
        g_web.sessions[g_web.n_sessions].damaged = jbool(si, "damaged");
        g_web.n_sessions++;
      }
    }
    for (k = 0; k < n_prev_hosts; k++) TKMEM_FREE(prev_hosts[k]);
    for (k = 0; k < n_prev_projs; k++) {
      TKMEM_FREE(prev_p_host[k]);
      TKMEM_FREE(prev_p_dir[k]);
    }
    g_web.list_seq++;
    g_web.has_connected_once = TRUE;
    g_web.connect_modal_open = FALSE;
    set_label_text(g_web.lb_conn_err, "");
    if (g_web.view != VIEW_CHAT) {
      web_set_view(VIEW_SESSIONS);
    } else {
      web_update_header();
    }
    web_rebuild_sessions_ui();
  } else {
    const char* err = root != NULL ? jstr(root, "error") : "invalid response";
    set_label_text(g_web.lb_conn_err, err != NULL ? err : "list_sessions failed");
  }
  cJSON_Delete(root);
  if (g_web.list_conn == c) {
    g_web.list_conn = NULL;
    remote_async_close(c);
  }
}

static void list_on_close(void* ctx, remote_async_t* c, const char* err) {
  (void)ctx;
  if (g_web.list_conn == c) {
    g_web.list_conn = NULL;
    if (!g_web.has_connected_once) {
      web_set_view(VIEW_CONNECT);
      set_label_text(g_web.lb_conn_err, err != NULL ? err : "Connection failed (check URL/token)");
    } else if (g_web.view == VIEW_SESSIONS) {
      set_label_text(g_web.hdr_status, err != NULL ? err : "Refresh failed");
    }
  }
}

static void web_fetch_sessions(void) {
  remote_async_cbs_t cbs;
  char* err = NULL;
  if (g_web.list_conn != NULL) {
    remote_async_t* old = g_web.list_conn;
    g_web.list_conn = NULL;
    remote_async_close(old);
  }
  set_label_text(g_web.lb_conn_err, "Connecting...");
  memset(&cbs, 0, sizeof(cbs));
  cbs.on_ready = list_on_ready;
  cbs.on_json = list_on_json;
  cbs.on_close = list_on_close;
  g_web.list_conn = remote_async_connect(g_web.hub_url, g_web.token, &cbs, &err);
  if (g_web.list_conn == NULL) {
    set_label_text(g_web.lb_conn_err, err != NULL ? err : "Cannot open WebSocket");
    TKMEM_FREE(err);
  }
}

/* ==================== 模型 / 思考深度选择器浮层 ==================== */

static void web_picker_close(void) {
  g_web.picker_kind = WPICK_NONE;
  set_vis_sens(g_web.panel_picker, FALSE);
  if (g_web.win != NULL) widget_invalidate_force(g_web.win, NULL);
}

static ret_t on_picker_backdrop(void* ctx, event_t* e) {
  pointer_event_t* pe = pointer_event_cast(e);
  (void)ctx;
  if (pe == NULL || g_web.picker_card == NULL) return RET_OK;
  if (pe->x < g_web.picker_card->x || pe->x >= g_web.picker_card->x + g_web.picker_card->w ||
      pe->y < g_web.picker_card->y || pe->y >= g_web.picker_card->y + g_web.picker_card->h) {
    web_picker_close();
    return RET_STOP;
  }
  return RET_OK;
}

static ret_t on_picker_close(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  web_picker_close();
  return RET_STOP;
}

static ret_t on_picker_choose_model(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  if (idx >= 0 && idx < g_web.n_models) {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd != NULL) {
      cJSON_AddStringToObject(cmd, "type", "set_model");
      cJSON_AddStringToObject(cmd, "provider", g_web.models[idx].provider);
      cJSON_AddStringToObject(cmd, "modelId", g_web.models[idx].id);
      web_send_pi_cmd(cmd, "setm");
    }
    tk_strncpy(g_web.cur_model_label, g_web.models[idx].label, sizeof(g_web.cur_model_label) - 1);
    web_update_header();
  }
  web_picker_close();
  return RET_STOP;
}

static ret_t on_picker_choose_level(void* ctx, event_t* e) {
  int32_t idx = (int32_t)(intptr_t)ctx;
  (void)e;
  if (idx >= 0 && idx < g_web.n_levels) {
    cJSON* cmd = cJSON_CreateObject();
    if (cmd != NULL) {
      cJSON_AddStringToObject(cmd, "type", "set_thinking_level");
      cJSON_AddStringToObject(cmd, "level", g_web.levels[idx]);
      web_send_pi_cmd(cmd, "setl");
    }
    tk_strncpy(g_web.cur_thinking_level, g_web.levels[idx], sizeof(g_web.cur_thinking_level) - 1);
    web_update_header();
  }
  web_picker_close();
  return RET_STOP;
}

static void web_picker_open(web_picker_kind_t kind) {
  int32_t i, y = 4, sw;
  if (g_web.panel_picker == NULL || g_web.sv_picker == NULL) return;
  g_web.picker_kind = kind;
  set_vis_sens(g_web.panel_picker, TRUE);
  web_relayout();
  sw = g_web.sv_picker->w > 0 ? g_web.sv_picker->w : 360;
  widget_destroy_children(g_web.sv_picker);

  if (kind == WPICK_MODEL) {
    set_label_text(g_web.lb_picker_title, "Select model");
    if (g_web.n_models == 0) {
      widget_t* lb = label_create(g_web.sv_picker, 12, 12, sw - 24, 28);
      style_text(lb, "#8B949E", 13);
      set_label_text(lb, "No models available (open a session first).");
      y = 48;
    } else {
      for (i = 0; i < g_web.n_models; i++) {
        bool_t active = tk_str_eq(g_web.cur_model_label, g_web.models[i].label);
        widget_t* b = button_create(g_web.sv_picker, 4, y, sw - 8, 36);
        style_btn(b, active ? "#233451" : "#1B2335", "#F0F6FC", 6, 13);
        widget_set_style_str(b, "normal:text_align_h", "left");
        widget_set_prop_bool(b, WIDGET_PROP_ELLIPSES, TRUE);
        set_label_text(b, g_web.models[i].label);
        widget_on(b, EVT_CLICK, on_picker_choose_model, (void*)(intptr_t)i);
        y += 42;
      }
    }
  } else if (kind == WPICK_THINKING) {
    set_label_text(g_web.lb_picker_title, "Thinking level");
    if (g_web.n_levels == 0) {
      widget_t* lb = label_create(g_web.sv_picker, 12, 12, sw - 24, 28);
      style_text(lb, "#8B949E", 13);
      set_label_text(lb, "No thinking levels reported.");
      y = 48;
    } else {
      for (i = 0; i < g_web.n_levels; i++) {
        bool_t active = tk_str_eq(g_web.cur_thinking_level, g_web.levels[i]);
        widget_t* b = button_create(g_web.sv_picker, 4, y, sw - 8, 36);
        style_btn(b, active ? "#233451" : "#1B2335", "#F0F6FC", 6, 13);
        widget_set_style_str(b, "normal:text_align_h", "left");
        set_label_text(b, g_web.levels[i]);
        widget_on(b, EVT_CLICK, on_picker_choose_level, (void*)(intptr_t)i);
        y += 42;
      }
    }
  }
  scroll_view_set_virtual_h(g_web.sv_picker, y + 8);
  widget_invalidate_force(g_web.win, NULL);
}

/* ==================== UI 按钮与输入事件 ==================== */

static void web_do_send_text(const char* text) {
  cJSON* cmd;
  sb_t msg;
  int32_t i;
  bool_t has_text = (text != NULL && text[0] != '\0');
  if (!has_text && g_web.n_attaches == 0) return;
  if (g_web.sub_conn == NULL || !g_web.sub_hello_ok) return;
  if (has_text && g_web.n_attaches == 0 && web_q_try_answer_text(text) == 1) {
    return;
  }
  for (i = 0; i < g_web.n_attaches; i++) {
    if (g_web.attaches[i].state == 0) {
      web_add_system_msg("Attachment is still uploading, please retry in a moment");
      return;
    }
    if (g_web.attaches[i].state == 2) {
      web_add_system_msg(
          "Attachment upload failed; remove it (×) or update remote pigui-agent before sending");
      return;
    }
  }
  web_mention_close();
  g_web.chat.follow = TRUE;
  g_web.scroll_to_bottom = TRUE;
  sb_init(&msg);
  if (has_text) sb_append(&msg, text);
  if (g_web.n_attaches > 0) {
    bool_t added_hdr = FALSE;
    for (i = 0; i < g_web.n_attaches; i++) {
      if (g_web.attaches[i].state != 1 || g_web.attaches[i].remote_path == NULL) continue;
      if (!added_hdr) {
        sb_append(&msg, msg.len == 0 ? "" : "\n\n");
        sb_append(&msg, "Attachments (read these files with tools):");
        added_hdr = TRUE;
      }
      sb_appendf(&msg, "\n- %s", g_web.attaches[i].remote_path);
    }
  }
  if (msg.len == 0) {
    sb_free(&msg);
    return;
  }
  cmd = cJSON_CreateObject();
  if (cmd == NULL) {
    sb_free(&msg);
    return;
  }
  cJSON_AddStringToObject(cmd, "type", "prompt");
  cJSON_AddStringToObject(cmd, "streamingBehavior", "followUp");
  cJSON_AddStringToObject(cmd, "message", sb_str(&msg));
  sb_free(&msg);
  web_send_pi_cmd(cmd, "web");
  if (g_web.n_attaches > 0) web_att_clear();
}

static ret_t on_btn_send(void* ctx, event_t* e) {
  char buf[4096];
  (void)ctx;
  (void)e;
  if (g_web.ed_input == NULL) return RET_OK;
  buf[0] = '\0';
  widget_get_text_utf8(g_web.ed_input, buf, sizeof(buf));
  if (buf[0] != '\0' || g_web.n_attaches > 0) {
    web_do_send_text(buf);
    widget_set_text_utf8(g_web.ed_input, "");
#ifdef __EMSCRIPTEN__
    EM_ASM({
      if (typeof InputMethodWeb !== 'undefined' && InputMethodWeb.syncText) {
        InputMethodWeb.syncText("");
      }
    });
#endif
  }
  return RET_OK;
}

static ret_t on_input_changed_mention(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  web_mention_sync();
  return RET_OK;
}

static ret_t on_btn_connect(void* ctx, event_t* e);

static ret_t on_win_key_down(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (web_mention_handle_key(ke->key)) {
    return RET_STOP;
  }
  if (ke->key == TK_KEY_ESCAPE) {
    if (g_web.picker_kind != WPICK_NONE) {
      web_picker_close();
      return RET_STOP;
    }
    if (g_web.connect_modal_open && g_web.has_connected_once) {
      g_web.connect_modal_open = FALSE;
      web_relayout();
      if (g_web.win != NULL) widget_invalidate_force(g_web.win, NULL);
      return RET_STOP;
    }
    return RET_OK;
  }
  if (!ke->shift && (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER)) {
    if (g_web.panel_connect != NULL && g_web.panel_connect->visible) {
      on_btn_connect(NULL, NULL);
      return RET_STOP;
    }
    if (g_web.picker_kind == WPICK_NONE && g_web.ed_input != NULL &&
        (web_is_desktop() || g_web.view == VIEW_CHAT)) {
      char buf[4096];
      buf[0] = '\0';
      widget_get_text_utf8(g_web.ed_input, buf, sizeof(buf));
      if (buf[0] != '\0' || g_web.n_attaches > 0) {
        on_btn_send(NULL, NULL);
        return RET_STOP;
      }
    }
  }
  return RET_OK;
}

static ret_t on_input_key(void* ctx, event_t* e) {
  key_event_t* ke = (key_event_t*)e;
  if (ke != NULL && web_mention_handle_key(ke->key)) {
    return RET_STOP;
  }
  if (ke != NULL && !ke->shift && (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER)) {
    on_btn_send(ctx, e);
    return RET_STOP;
  }
  return RET_OK;
}

static ret_t on_btn_stop(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  web_send_simple("abort", "abort");
  return RET_OK;
}

static ret_t on_btn_model(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  web_picker_open(WPICK_MODEL);
  return RET_STOP;
}

static ret_t on_btn_thinking(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  web_picker_open(WPICK_THINKING);
  return RET_STOP;
}

static ret_t on_btn_connect(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (g_web.ed_url != NULL) widget_get_text_utf8(g_web.ed_url, g_web.hub_url, sizeof(g_web.hub_url));
  if (g_web.ed_token != NULL) widget_get_text_utf8(g_web.ed_token, g_web.token, sizeof(g_web.token));
  web_write_storage("pigui_web_hub", g_web.hub_url);
  web_write_storage("pigui_web_token", g_web.token);
  web_fetch_sessions();
  return RET_OK;
}

static ret_t on_btn_scan_qr(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
#ifdef __EMSCRIPTEN__
  EM_ASM({
    if (window.piGuiWeb && typeof window.piGuiWeb.startQrScan === 'function') {
      window.piGuiWeb.startQrScan();
    }
  });
#endif
  return RET_STOP;
}

static int32_t hex_digit_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static void url_decode_copy(const char* src, size_t len, char* out, size_t cap) {
  size_t i = 0, o = 0;
  if (out == NULL || cap == 0) return;
  while (i < len && o + 1 < cap) {
    if (src[i] == '%' && i + 2 < len) {
      int32_t h1 = hex_digit_val(src[i + 1]);
      int32_t h2 = hex_digit_val(src[i + 2]);
      if (h1 >= 0 && h2 >= 0) {
        out[o++] = (char)((h1 << 4) | h2);
        i += 3;
        continue;
      }
    }
    out[o++] = (src[i] == '+') ? ' ' : src[i];
    i++;
  }
  out[o] = '\0';
}

static bool_t url_query_param(const char* query, const char* key, char* out, size_t cap) {
  size_t klen;
  const char* p = query;
  if (query == NULL || key == NULL || out == NULL || cap == 0) return FALSE;
  klen = strlen(key);
  while (*p != '\0' && *p != '#') {
    const char* amp = p;
    const char* eq = NULL;
    while (*amp != '\0' && *amp != '&' && *amp != '#') {
      if (*amp == '=' && eq == NULL) eq = amp;
      amp++;
    }
    if (eq != NULL && (size_t)(eq - p) == klen && strncmp(p, key, klen) == 0) {
      url_decode_copy(eq + 1, (size_t)(amp - (eq + 1)), out, cap);
      return TRUE;
    }
    if (*amp != '&') break;
    p = amp + 1;
  }
  return FALSE;
}

static void web_apply_qr_payload(const char* raw) {
  char buf[1024];
  char* s;
  size_t len;
  char parsed_url[512] = "";
  char parsed_tok[256] = "";
  if (raw == NULL) return;
  tk_strncpy(buf, raw, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';
  s = buf;
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  len = strlen(s);
  while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' ||
                     s[len - 1] == '\n')) {
    s[--len] = '\0';
  }
  if (len == 0) return;

  if (s[0] == '{') {
    cJSON* root = cJSON_Parse(s);
    if (root != NULL) {
      const char* u = jstr(root, "hub");
      const char* t = jstr(root, "token");
      if (u == NULL) u = jstr(root, "url");
      if (u != NULL && u[0] != '\0') tk_strncpy(parsed_url, u, sizeof(parsed_url) - 1);
      if (t != NULL && t[0] != '\0') tk_strncpy(parsed_tok, t, sizeof(parsed_tok) - 1);
      cJSON_Delete(root);
    }
  } else {
    const char* sep = strstr(s, "://");
    if (sep != NULL) {
      bool_t secure = (strncmp(s, "https://", 8) == 0 || strncmp(s, "wss://", 6) == 0);
      const char* host_start = sep + 3;
      const char* host_end = host_start;
      const char* q = strpbrk(host_start, "?#");
      char host_buf[384];
      size_t hlen;
      while (*host_end != '\0' && *host_end != '/' && *host_end != '?' && *host_end != '#') {
        host_end++;
      }
      hlen = (size_t)(host_end - host_start);
      if (hlen > 0 && hlen < sizeof(host_buf)) {
        memcpy(host_buf, host_start, hlen);
        host_buf[hlen] = '\0';
        tk_snprintf(parsed_url, sizeof(parsed_url), "%s://%s/", secure ? "wss" : "ws", host_buf);
      }
      if (q != NULL) {
        char hub_q[512] = "";
        url_query_param(q + 1, "token", parsed_tok, sizeof(parsed_tok));
        if (url_query_param(q + 1, "hub", hub_q, sizeof(hub_q)) && hub_q[0] != '\0') {
          tk_strncpy(parsed_url, hub_q, sizeof(parsed_url) - 1);
        }
      }
    } else {
      /* 纯 token 字符串 */
      tk_strncpy(parsed_tok, s, sizeof(parsed_tok) - 1);
    }
  }

  if (parsed_url[0] != '\0') {
    tk_strncpy(g_web.hub_url, parsed_url, sizeof(g_web.hub_url) - 1);
    set_label_text(g_web.ed_url, g_web.hub_url);
    web_write_storage("pigui_web_hub", g_web.hub_url);
  }
  if (parsed_tok[0] != '\0') {
    tk_strncpy(g_web.token, parsed_tok, sizeof(g_web.token) - 1);
    set_label_text(g_web.ed_token, g_web.token);
    web_write_storage("pigui_web_token", g_web.token);
  }
  set_label_text(g_web.lb_conn_err, "");
  web_fetch_sessions();
}

static ret_t on_btn_conn_cancel(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  g_web.connect_modal_open = FALSE;
  web_relayout();
  if (g_web.win != NULL) widget_invalidate_force(g_web.win, NULL);
  return RET_STOP;
}

static ret_t on_connect_key(void* ctx, event_t* e) {
  key_event_t* ke = (key_event_t*)e;
  if (ke != NULL && (ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER)) {
    on_btn_connect(ctx, e);
    return RET_STOP;
  }
  return RET_OK;
}

static ret_t on_filter_changed(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (g_web.ed_filter != NULL) {
    widget_get_text_utf8(g_web.ed_filter, g_web.filter_text, sizeof(g_web.filter_text));
    web_rebuild_sessions_ui();
  }
  return RET_OK;
}

static ret_t on_btn_back(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (g_web.view == VIEW_CHAT) {
    if (g_web.sub_conn != NULL) {
      remote_async_t* old = g_web.sub_conn;
      g_web.sub_conn = NULL;
      g_web.sub_hello_ok = FALSE;
      g_web.streaming = FALSE;
      remote_async_close(old);
    }
    web_set_view(VIEW_SESSIONS);
    web_fetch_sessions();
  } else {
    web_set_view(VIEW_CONNECT);
  }
  return RET_OK;
}

static ret_t on_btn_reconnect(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  if (!web_is_desktop() && g_web.view == VIEW_SESSIONS) {
    web_fetch_sessions();
  } else if (g_web.cur_session != NULL && g_web.cur_session[0] != '\0') {
    web_subscribe_session(g_web.cur_cwd, g_web.cur_session, g_web.cur_title, g_web.cur_proj_name,
                          g_web.cur_host_id, g_web.hub_seq);
  } else {
    web_fetch_sessions();
  }
  return RET_OK;
}

static ret_t on_rail_refresh(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  web_fetch_sessions();
  return RET_OK;
}

static ret_t on_rail_hub(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  g_web.connect_modal_open = !g_web.connect_modal_open;
  if (g_web.connect_modal_open) {
    set_label_text(g_web.ed_url, g_web.hub_url);
    set_label_text(g_web.ed_token, g_web.token);
  }
  web_relayout();
  if (g_web.win != NULL) widget_invalidate_force(g_web.win, NULL);
  return RET_OK;
}

/* ==================== 供浏览器验收脚本查询的最小导出接口 ==================== */

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE
const char* pigui_web_get_state_json(void) {
  cJSON* root = cJSON_CreateObject();
  cJSON* items = cJSON_CreateArray();
  int32_t i;
  char* printed;
  cJSON_AddStringToObject(root, "mode", web_is_desktop() ? "desktop" : "mobile");
  cJSON_AddNumberToObject(root, "winW", g_web.win != NULL ? (double)g_web.win->w : 0);
  cJSON_AddNumberToObject(root, "winH", g_web.win != NULL ? (double)g_web.win->h : 0);
  cJSON_AddBoolToObject(root, "sidebarVisible",
                        g_web.sidebar != NULL && g_web.sidebar->visible ? TRUE : FALSE);
  cJSON_AddNumberToObject(root, "view", (double)g_web.view);
  cJSON_AddBoolToObject(root, "connected", g_web.sub_conn != NULL && g_web.sub_hello_ok);
  cJSON_AddBoolToObject(root, "streaming", g_web.streaming);
  cJSON_AddNumberToObject(root, "seq", (double)g_web.hub_seq);
  cJSON_AddBoolToObject(root, "needResync", g_web.last_need_resync);
  cJSON_AddStringToObject(root, "clientId", g_web.client_id);
  cJSON_AddStringToObject(root, "hostId", g_web.cur_host_id == NULL ? "" : g_web.cur_host_id);
  cJSON_AddStringToObject(root, "sessionPath", g_web.cur_session == NULL ? "" : g_web.cur_session);
  cJSON_AddBoolToObject(root, "localCollapsed", g_web.local_collapsed);
  cJSON_AddBoolToObject(root, "remoteAllCollapsed", g_web.remote_all_collapsed);
  cJSON_AddNumberToObject(root, "remoteHostCount", (double)g_web.n_hosts);
  {
    cJSON* h_arr = cJSON_CreateArray();
    for (i = 0; i < g_web.n_hosts; i++) {
      cJSON* ho = cJSON_CreateObject();
      cJSON_AddStringToObject(ho, "name", g_web.hosts[i].name != NULL ? g_web.hosts[i].name : "");
      cJSON_AddBoolToObject(ho, "online", g_web.hosts[i].online);
      cJSON_AddBoolToObject(ho, "collapsed", g_web.hosts[i].collapsed);
      cJSON_AddItemToArray(h_arr, ho);
    }
    cJSON_AddItemToObject(root, "remoteHosts", h_arr);
  }
  cJSON_AddNumberToObject(root, "projectCount", (double)g_web.n_projects);
  cJSON_AddNumberToObject(root, "sessionCount", (double)g_web.n_sessions);
  cJSON_AddNumberToObject(root, "listSeq", (double)g_web.list_seq);
  cJSON_AddNumberToObject(root, "svSessionsY",
                          g_web.sv_sessions != NULL ? (double)SCROLL_VIEW(g_web.sv_sessions)->yoffset : 0);
  cJSON_AddNumberToObject(root, "svChatY",
                          g_web.sv_chat != NULL ? (double)SCROLL_VIEW(g_web.sv_chat)->yoffset : 0);
  cJSON_AddNumberToObject(root, "pickerKind", (double)g_web.picker_kind);
  cJSON_AddStringToObject(root, "model", g_web.cur_model_label);
  cJSON_AddStringToObject(root, "thinkingLevel", g_web.cur_thinking_level);
  cJSON_AddNumberToObject(root, "attachCount", (double)g_web.n_attaches);
  {
    int32_t ready_att = 0;
    for (i = 0; i < g_web.n_attaches; i++) {
      if (g_web.attaches[i].state == 1) ready_att++;
    }
    cJSON_AddNumberToObject(root, "attachReadyCount", (double)ready_att);
  }
  cJSON_AddNumberToObject(root, "pendingQuestionCount", (double)g_web.n_qs);
  cJSON_AddBoolToObject(root, "undoVisible", g_web.undo_visible);
  cJSON_AddNumberToObject(root, "mentionFileCount", (double)g_web.mention_idx.n);
  cJSON_AddBoolToObject(root, "mentionOpen", g_web.mention_open);
  cJSON_AddNumberToObject(root, "mentionSugCount", (double)g_web.mention_sugs_n);
  {
    char inbuf[512] = "";
    if (g_web.ed_input != NULL) widget_get_text_utf8(g_web.ed_input, inbuf, sizeof(inbuf));
    cJSON_AddStringToObject(root, "inputText", inbuf);
  }
  {
    int32_t loaded_imgs = 0;
    cJSON* img_arr = cJSON_CreateArray();
    for (i = 0; i < g_web.tr.n; i++) {
      item_t* it = g_web.tr.v[i];
      size_t pos = 0;
      cJSON* o = cJSON_CreateObject();
      cJSON_AddNumberToObject(o, "type", (double)it->type);
      cJSON_AddStringToObject(o, "text", sb_str(&(it->text)));
      cJSON_AddBoolToObject(o, "collapsed", !it->expanded);
      if (it->tool != NULL) cJSON_AddStringToObject(o, "tool", it->tool);
      while (pos < it->images.len && it->images.p != NULL) {
        size_t st = pos;
        char* ip;
        while (pos < it->images.len && it->images.p[pos] != '\n') pos++;
        ip = xstrndup(it->images.p + st, pos - st);
        if (pos < it->images.len) pos++;
        if (ip != NULL && ip[0] != '\0') {
          cJSON_AddItemToArray(img_arr, cJSON_CreateString(ip));
          if (img_cache_has(ip)) loaded_imgs++;
        }
        TKMEM_FREE(ip);
      }
      cJSON_AddItemToArray(items, o);
    }
    cJSON_AddNumberToObject(root, "loadedImageCount", (double)loaded_imgs);
    cJSON_AddItemToObject(root, "imagePaths", img_arr);
  }
  cJSON_AddItemToObject(root, "items", items);
  printed = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  TKMEM_FREE(g_web.state_json_buf);
  g_web.state_json_buf = printed != NULL ? xstrdup(printed) : xstrdup("{}");
  if (printed != NULL) cJSON_free(printed);
  return g_web.state_json_buf;
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_send_prompt(const char* text) {
  web_do_send_text(text);
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_reconnect(void) {
  on_btn_reconnect(NULL, NULL);
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_disconnect(void) {
  if (g_web.sub_conn != NULL) {
    remote_async_t* old = g_web.sub_conn;
    g_web.sub_conn = NULL;
    g_web.sub_hello_ok = FALSE;
    remote_async_close(old);
    web_update_header();
  }
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_toggle_item(int32_t idx) {
  on_card_toggle((void*)(intptr_t)idx, NULL);
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_stop(void) {
  on_btn_stop(NULL, NULL);
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_apply_qr(const char* payload) {
  web_apply_qr_payload(payload);
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_on_image_loaded(const char* path, int32_t web_id, int32_t w, int32_t h) {
  int32_t i;
  bool_t any = FALSE;
  if (path == NULL || path[0] == '\0' || web_id <= 0 || w <= 0 || h <= 0) return;
  if (!img_cache_put_web_handle(path, web_id, w, h)) return;
  for (i = 0; i < g_web.tr.n; i++) {
    item_t* it = g_web.tr.v[i];
    if (it != NULL && img_list_has(&(it->images), path)) {
      it->dirty = TRUE;
      any = TRUE;
    }
  }
  if (any) {
    g_web.chat_dirty = TRUE;
    if (g_web.chat.follow) g_web.scroll_to_bottom = TRUE;
  }
  if (g_web.att_bar != NULL && g_web.att_bar->visible) {
    widget_invalidate_force(g_web.att_bar, NULL);
  }
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_add_attachment(const char* name, const char* mime, const char* b64) {
  web_add_attachment_b64(name, mime, b64);
}

EMSCRIPTEN_KEEPALIVE
void pigui_web_undo_delete(void) {
  web_undo_delete();
}
#endif

/* ==================== AWTK 应用入口 ==================== */

ret_t application_init(void) {
  widget_t* win;
  int32_t w, h;
  char url_param[512] = "";
  char token_param[256] = "";
  char sess_param[512] = "";
  char cwd_param[512] = "";

  memset(&g_web, 0, sizeof(g_web));
  tr_init(&(g_web.tr));
  {
    int32_t i;
    for (i = 0; i < 16; i++) sb_init(&(g_web.blocks[i]));
  }
  gen_client_id();

  web_default_hub_url(g_web.hub_url, sizeof(g_web.hub_url));
  web_read_storage("pigui_web_hub", url_param, sizeof(url_param));
  if (url_param[0] != '\0') tk_strncpy(g_web.hub_url, url_param, sizeof(g_web.hub_url) - 1);
  web_read_storage("pigui_web_token", g_web.token, sizeof(g_web.token));

  web_read_js_param("hub", url_param, sizeof(url_param));
  if (url_param[0] != '\0') tk_strncpy(g_web.hub_url, url_param, sizeof(g_web.hub_url) - 1);
  web_read_js_param("token", token_param, sizeof(token_param));
  if (token_param[0] != '\0') tk_strncpy(g_web.token, token_param, sizeof(g_web.token) - 1);
  web_read_js_param("session", sess_param, sizeof(sess_param));
  web_read_js_param("cwd", cwd_param, sizeof(cwd_param));

  win = window_create(NULL, 0, 0, 0, 0);
  g_web.win = win;
  widget_use_style(win, "default");
  style_bg(win, "#0B0E14");
  widget_on(win, EVT_RESIZE, on_win_resize, NULL);
  widget_on(win, EVT_KEY_DOWN_BEFORE_CHILDREN, on_win_key_down, NULL);
  w = win->w > 0 ? win->w : 420;
  h = win->h > 0 ? win->h : 720;

  /* 1) 窄屏手机顶部栏 */
  g_web.mobile_hdr = view_create(win, 0, 0, w, 52);
  widget_use_style(g_web.mobile_hdr, "header");
  g_web.btn_back = button_create(g_web.mobile_hdr, 8, 10, 68, 32);
  style_btn(g_web.btn_back, "#161B26", "#E6EDF3", 7, 13);
  set_label_text(g_web.btn_back, "< Back");
  widget_on(g_web.btn_back, EVT_CLICK, on_btn_back, NULL);

  g_web.hdr_title = label_create(g_web.mobile_hdr, 82, 4, w - 178, 24);
  style_text(g_web.hdr_title, "#F0F6FC", 15);
  widget_set_style_str(g_web.hdr_title, "normal:text_align_h", "left");
  widget_set_prop_bool(g_web.hdr_title, WIDGET_PROP_ELLIPSES, TRUE);

  g_web.hdr_status = label_create(g_web.mobile_hdr, 82, 27, w - 178, 20);
  style_text(g_web.hdr_status, "#8B949E", 12);
  widget_set_style_str(g_web.hdr_status, "normal:text_align_h", "left");
  widget_set_prop_bool(g_web.hdr_status, WIDGET_PROP_ELLIPSES, TRUE);

  g_web.btn_reconn = button_create(g_web.mobile_hdr, w - 92, 10, 84, 32);
  style_btn(g_web.btn_reconn, "#161B26", "#60A5FA", 7, 12);
  set_label_text(g_web.btn_reconn, "Reconnect");
  widget_on(g_web.btn_reconn, EVT_CLICK, on_btn_reconnect, NULL);

  /* 2) 宽屏桌面左侧图标栏（单色矢量线框图标） */
  g_web.rail = view_create(win, 0, 0, 56, h);
  widget_use_style(g_web.rail, "rail");
  g_web.btn_rail_refresh = button_create(g_web.rail, 8, 14, 40, 32);
  widget_use_style(g_web.btn_rail_refresh, "rail");
  set_label_text(g_web.btn_rail_refresh, "");
  widget_on(g_web.btn_rail_refresh, EVT_AFTER_PAINT, on_web_rail_icon_paint,
            (void*)(intptr_t)WICON_REFRESH);
  widget_on(g_web.btn_rail_refresh, EVT_CLICK, on_rail_refresh, NULL);

  g_web.btn_rail_hub = button_create(g_web.rail, 8, 52, 40, 32);
  widget_use_style(g_web.btn_rail_hub, "rail");
  set_label_text(g_web.btn_rail_hub, "");
  widget_on(g_web.btn_rail_hub, EVT_AFTER_PAINT, on_web_rail_icon_paint,
            (void*)(intptr_t)WICON_MONITOR);
  widget_on(g_web.btn_rail_hub, EVT_CLICK, on_rail_hub, NULL);

  g_web.btn_rail_reconn = button_create(g_web.rail, 8, h - 46, 40, 32);
  widget_use_style(g_web.btn_rail_reconn, "rail");
  set_label_text(g_web.btn_rail_reconn, "");
  widget_on(g_web.btn_rail_reconn, EVT_AFTER_PAINT, on_web_rail_icon_paint,
            (void*)(intptr_t)WICON_LINK);
  widget_on(g_web.btn_rail_reconn, EVT_CLICK, on_btn_reconnect, NULL);

  /* 3) 侧栏（宽屏桌面左栏 / 窄屏会话列表页共用） */
  g_web.sidebar = view_create(win, 56, 0, 300, h);
  widget_use_style(g_web.sidebar, "sidebar");
  g_web.lb_side_title = label_create(g_web.sidebar, 16, 14, 200, 28);
  widget_use_style(g_web.lb_side_title, "side_action");
  set_label_text(g_web.lb_side_title, "Sessions");

  g_web.ed_filter = edit_create(g_web.sidebar, 14, 50, 272, 34);
  edit_set_input_type(g_web.ed_filter, INPUT_TEXT);
  edit_set_tips(g_web.ed_filter, "Filter sessions...");
  widget_use_style(g_web.ed_filter, "side_filter");
  widget_on(g_web.ed_filter, EVT_AFTER_PAINT, on_web_filter_icon_paint, NULL);
  widget_on(g_web.ed_filter, EVT_VALUE_CHANGING, on_filter_changed, NULL);
  widget_on(g_web.ed_filter, EVT_VALUE_CHANGED, on_filter_changed, NULL);

  g_web.sv_sessions = scroll_view_create(g_web.sidebar, 0, 94, 300, h - 122);
  widget_use_style(g_web.sv_sessions, "sidebar");
  scroll_view_set_xslidable(g_web.sv_sessions, FALSE);
  scroll_view_set_yslidable(g_web.sv_sessions, TRUE);
  widget_on(g_web.sv_sessions, EVT_WHEEL_BEFORE_CHILDREN, web_on_scroll_wheel, g_web.sv_sessions);

  g_web.undo_bar = view_create(g_web.sidebar, 10, h - 62, 280, 32);
  widget_use_style(g_web.undo_bar, "undo");
  g_web.lb_undo = label_create(g_web.undo_bar, 8, 0, 200, 32);
  style_text(g_web.lb_undo, "#E6EDF3", 12);
  widget_set_style_str(g_web.lb_undo, "normal:text_align_h", "left");
  widget_set_prop_bool(g_web.lb_undo, WIDGET_PROP_ELLIPSES, TRUE);
  g_web.btn_undo = button_create(g_web.undo_bar, 218, 3, 56, 26);
  style_btn(g_web.btn_undo, "#2B4A7A", "#FFFFFF", 5, 12);
  set_label_text(g_web.btn_undo, "Undo");
  widget_on(g_web.btn_undo, EVT_CLICK, on_btn_undo_delete, NULL);
  set_vis_sens(g_web.undo_bar, FALSE);

  g_web.lb_side_foot = label_create(g_web.sidebar, 16, h - 24, 268, 20);
  widget_use_style(g_web.lb_side_foot, "foot");
  set_label_text(g_web.lb_side_foot, "");

  /* 4) 主内容区（宽屏桌面右栏 / 窄屏聊天页共用） */
  g_web.content = view_create(win, 356, 0, tk_max(320, w - 356), h);
  widget_use_style(g_web.content, "content");

  g_web.desk_hdr = view_create(g_web.content, 0, 0, 600, 52);
  widget_use_style(g_web.desk_hdr, "header");
  g_web.lb_project = label_create(g_web.desk_hdr, 18, 0, 180, 52);
  widget_use_style(g_web.lb_project, "brand");
  widget_set_prop_bool(g_web.lb_project, WIDGET_PROP_ELLIPSES, TRUE);
  set_label_text(g_web.lb_project, "No session open");

  g_web.lb_session = label_create(g_web.desk_hdr, 210, 0, 240, 52);
  widget_use_style(g_web.lb_session, "hdr_session");
  widget_set_prop_bool(g_web.lb_session, WIDGET_PROP_ELLIPSES, TRUE);

  g_web.lb_usage = label_create(g_web.desk_hdr, 460, 13, 180, 26);
  widget_use_style(g_web.lb_usage, "hdr_pill");
  widget_set_prop_bool(g_web.lb_usage, WIDGET_PROP_ELLIPSES, TRUE);

  g_web.lb_state = label_create(g_web.desk_hdr, 640, 13, 120, 26);
  widget_use_style(g_web.lb_state, "hdr_pill_off");
  widget_set_prop_bool(g_web.lb_state, WIDGET_PROP_ELLIPSES, TRUE);
  set_label_text(g_web.lb_state, "\xe2\x97\x8f Not connected");

  g_web.btn_desk_reconn = button_create(g_web.desk_hdr, 540, 10, 88, 32);
  widget_use_style(g_web.btn_desk_reconn, "chip");
  set_label_text(g_web.btn_desk_reconn, "Reconnect");
  widget_on(g_web.btn_desk_reconn, EVT_CLICK, on_btn_reconnect, NULL);
  set_vis_sens(g_web.btn_desk_reconn, FALSE);

  g_web.sv_chat = scroll_view_create(g_web.content, 0, 52, 600, 400);
  widget_use_style(g_web.sv_chat, "content");
  scroll_view_set_xslidable(g_web.sv_chat, FALSE);
  scroll_view_set_yslidable(g_web.sv_chat, TRUE);
  widget_on(g_web.sv_chat, EVT_WHEEL_BEFORE_CHILDREN, web_on_scroll_wheel, g_web.sv_chat);
  widget_on(g_web.sv_chat, EVT_SCROLL_END, web_on_chat_scroll_end, g_web.sv_chat);
  widget_on(g_web.sv_chat, EVT_POINTER_DOWN_BEFORE_CHILDREN, web_on_chat_lp_down, NULL);
  widget_on(g_web.sv_chat, EVT_POINTER_MOVE_BEFORE_CHILDREN, web_on_chat_lp_move, NULL);
  widget_on(g_web.sv_chat, EVT_POINTER_UP_BEFORE_CHILDREN, web_on_chat_lp_up, NULL);

  style_scale_set(1.0f);
  chat_set_scale(1.0f);
  chat_init(&(g_web.chat), g_web.sv_chat, &(g_web.tr));
  chat_set_width(&(g_web.chat), w);
  chat_set_dirty_hook(web_on_chat_dirty);
  chat_set_image_open_hook(web_on_image_open);
  chat_set_fork_hook(web_on_chat_fork);
  chat_set_question_hook(web_on_question_click);
  chat_wire_selection(g_web.sv_chat);

  g_web.composer = view_create(g_web.content, 24, 500, 600, 132);
  widget_use_style(g_web.composer, "composer");
  g_web.att_bar = view_create(g_web.composer, 12, 8, 576, 40);
  set_vis_sens(g_web.att_bar, FALSE);

  g_web.ed_input = mledit_create(g_web.composer, 12, 8, 576, 68);
  widget_use_style(g_web.ed_input, "default");
  mledit_set_tips(g_web.ed_input, "Type a message  ·  Enter sends  ·  Shift+Enter newline");
  widget_on(g_web.ed_input, EVT_KEY_DOWN, on_input_key, NULL);
  widget_on(g_web.ed_input, EVT_VALUE_CHANGING, on_input_changed_mention, NULL);
  widget_on(g_web.ed_input, EVT_VALUE_CHANGED, on_input_changed_mention, NULL);

  g_web.btn_model = button_create(g_web.composer, 12, 89, 240, 32);
  widget_use_style(g_web.btn_model, "chip");
  widget_set_prop_bool(g_web.btn_model, WIDGET_PROP_ELLIPSES, TRUE);
  set_label_text(g_web.btn_model, "Model");
  widget_on(g_web.btn_model, EVT_CLICK, on_btn_model, NULL);

  g_web.btn_thinking = button_create(g_web.composer, 260, 89, 100, 32);
  widget_use_style(g_web.btn_thinking, "chip");
  widget_set_prop_bool(g_web.btn_thinking, WIDGET_PROP_ELLIPSES, TRUE);
  set_label_text(g_web.btn_thinking, "Thinking");
  widget_on(g_web.btn_thinking, EVT_CLICK, on_btn_thinking, NULL);

  g_web.btn_attach = button_create(g_web.composer, 366, 89, 68, 32);
  widget_use_style(g_web.btn_attach, "chip");
  set_label_text(g_web.btn_attach, "Attach");
  widget_on(g_web.btn_attach, EVT_CLICK, on_btn_attach, NULL);

  g_web.btn_copy_text = button_create(g_web.composer, 366, 8, 56, 30);
  widget_use_style(g_web.btn_copy_text, "chip");
  set_label_text(g_web.btn_copy_text, "Select");
  widget_on(g_web.btn_copy_text, EVT_CLICK, on_btn_copy_text, NULL);

  g_web.lb_mode = label_create(g_web.composer, 372, 92, 120, 26);
  widget_use_style(g_web.lb_mode, "t_meta");
  widget_set_prop_bool(g_web.lb_mode, WIDGET_PROP_ELLIPSES, TRUE);
  set_label_text(g_web.lb_mode, "idle");

  g_web.btn_stop = button_create(g_web.composer, 420, 86, 76, 38);
  widget_use_style(g_web.btn_stop, "stop");
  set_label_text(g_web.btn_stop, "Stop");
  widget_on(g_web.btn_stop, EVT_CLICK, on_btn_stop, NULL);

  g_web.btn_send = button_create(g_web.composer, 504, 86, 76, 38);
  widget_use_style(g_web.btn_send, "send");
  set_label_text(g_web.btn_send, "Send");
  widget_on(g_web.btn_send, EVT_CLICK, on_btn_send, NULL);

  /* 5) 连接配置页 / 桌面居中卡片（放最后以保证在顶层） */
  g_web.panel_connect = view_create(win, 0, 52, w, h - 52);
  style_bg(g_web.panel_connect, "#0D1117");
  g_web.connect_card = view_create(g_web.panel_connect, 0, 0, w, h - 52);
  style_bg(g_web.connect_card, "#0D1117");

  g_web.lb_conn_title = label_create(g_web.connect_card, 20, 16, 300, 26);
  widget_use_style(g_web.lb_conn_title, "t_head");
  set_label_text(g_web.lb_conn_title, "Connect to Session Hub");

  g_web.lb_url = label_create(g_web.connect_card, 18, 24, w - 36, 22);
  style_text(g_web.lb_url, "#8B949E", 13);
  widget_set_style_str(g_web.lb_url, "normal:text_align_h", "left");
  set_label_text(g_web.lb_url, "Session Hub WebSocket URL");

  g_web.ed_url = edit_create(g_web.connect_card, 18, 50, w - 36, 38);
  edit_set_input_type(g_web.ed_url, INPUT_TEXT);
  style_bg(g_web.ed_url, "#161B22");
  style_text(g_web.ed_url, "#F0F6FC", 14);
  widget_set_style_str(g_web.ed_url, "normal:border_color", "#30363D");
  widget_set_style_int(g_web.ed_url, "normal:round_radius", 6);
  set_label_text(g_web.ed_url, g_web.hub_url);
  widget_on(g_web.ed_url, EVT_KEY_DOWN, on_connect_key, NULL);

  g_web.lb_token = label_create(g_web.connect_card, 18, 104, w - 36, 22);
  style_text(g_web.lb_token, "#8B949E", 13);
  widget_set_style_str(g_web.lb_token, "normal:text_align_h", "left");
  set_label_text(g_web.lb_token, "Token (PIGUI2 HMAC + AES-256-GCM)");

  g_web.ed_token = edit_create(g_web.connect_card, 18, 130, w - 36, 38);
  edit_set_input_type(g_web.ed_token, INPUT_TEXT);
  style_bg(g_web.ed_token, "#161B22");
  style_text(g_web.ed_token, "#F0F6FC", 14);
  widget_set_style_str(g_web.ed_token, "normal:border_color", "#30363D");
  widget_set_style_int(g_web.ed_token, "normal:round_radius", 6);
  set_label_text(g_web.ed_token, g_web.token);
  widget_on(g_web.ed_token, EVT_KEY_DOWN, on_connect_key, NULL);

  g_web.btn_conn_cancel = button_create(g_web.connect_card, 20, 202, 92, 40);
  widget_use_style(g_web.btn_conn_cancel, "default");
  set_label_text(g_web.btn_conn_cancel, "Cancel");
  widget_on(g_web.btn_conn_cancel, EVT_CLICK, on_btn_conn_cancel, NULL);

  g_web.btn_connect = button_create(g_web.connect_card, 18, 188, w - 36, 42);
  style_btn(g_web.btn_connect, "#3B82F6", "#FFFFFF", 8, 15);
  set_label_text(g_web.btn_connect, "Connect to Hub");
  widget_on(g_web.btn_connect, EVT_CLICK, on_btn_connect, NULL);

  g_web.btn_scan_qr = button_create(g_web.connect_card, 18, 242, w - 36, 40);
  style_btn(g_web.btn_scan_qr, "#161B26", "#E6EDF3", 8, 14);
  widget_set_style_str(g_web.btn_scan_qr, "normal:border_color", "#252D3D");
  set_label_text(g_web.btn_scan_qr, "Scan QR Code");
  widget_on(g_web.btn_scan_qr, EVT_CLICK, on_btn_scan_qr, NULL);

  g_web.lb_conn_err = label_create(g_web.connect_card, 18, 294, w - 36, 44);
  style_text(g_web.lb_conn_err, "#F87171", 13);
  label_set_line_wrap(g_web.lb_conn_err, TRUE);
  widget_set_style_str(g_web.lb_conn_err, "normal:text_align_h", "left");

  /* 6) 模型 / 思考选择器浮层 */
  g_web.panel_picker = view_create(win, 0, 0, w, h);
  style_bg(g_web.panel_picker, "#00000099");
  widget_on(g_web.panel_picker, EVT_POINTER_UP, on_picker_backdrop, NULL);
  g_web.picker_card = view_create(g_web.panel_picker, 40, 40, 360, 360);
  widget_use_style(g_web.picker_card, "composer");
  g_web.lb_picker_title = label_create(g_web.picker_card, 18, 14, 300, 26);
  widget_use_style(g_web.lb_picker_title, "t_head");
  g_web.sv_picker = scroll_view_create(g_web.picker_card, 12, 48, 336, 250);
  style_bg(g_web.sv_picker, "#121620");
  scroll_view_set_xslidable(g_web.sv_picker, FALSE);
  scroll_view_set_yslidable(g_web.sv_picker, TRUE);
  widget_on(g_web.sv_picker, EVT_WHEEL_BEFORE_CHILDREN, web_on_scroll_wheel, g_web.sv_picker);
  g_web.btn_picker_close = button_create(g_web.picker_card, 250, 310, 92, 34);
  widget_use_style(g_web.btn_picker_close, "default");
  set_label_text(g_web.btn_picker_close, "Close");
  widget_on(g_web.btn_picker_close, EVT_CLICK, on_picker_close, NULL);
  set_vis_sens(g_web.panel_picker, FALSE);

  /* 7) @ 文件补全浮层 */
  g_web.mention_popup = view_create(win, 0, 0, 380, 180);
  widget_use_style(g_web.mention_popup, "mention_menu");
  g_web.mention_sv = scroll_view_create(g_web.mention_popup, 4, 4, 372, 172);
  style_bg(g_web.mention_sv, "#121620");
  scroll_view_set_xslidable(g_web.mention_sv, FALSE);
  scroll_view_set_yslidable(g_web.mention_sv, TRUE);
  widget_on(g_web.mention_sv, EVT_WHEEL_BEFORE_CHILDREN, web_on_scroll_wheel, g_web.mention_sv);
  set_vis_sens(g_web.mention_popup, FALSE);
  mention_index_init(&(g_web.mention_idx));

  timer_add(web_chat_timer, NULL, 60);

  if (g_web.token[0] != '\0' && sess_param[0] != '\0' && cwd_param[0] != '\0') {
    char host_param[128] = "";
    web_read_js_param("host", host_param, sizeof(host_param));
    g_web.has_connected_once = TRUE;
    web_subscribe_session(cwd_param, sess_param, NULL, NULL,
                          host_param[0] != '\0' ? host_param : NULL, 0);
    if (web_is_desktop()) {
      /* 宽屏桌面模式下同步拉取侧栏项目/会话列表，让左栏与右栏同时完整展示 */
      web_fetch_sessions();
    }
  } else if (g_web.token[0] != '\0') {
    web_set_view(VIEW_CONNECT);
    web_fetch_sessions();
  } else {
    web_set_view(VIEW_CONNECT);
  }

  return RET_OK;
}
