/**
 * \file image_viewer.c
 * \brief 图片查看器弹窗：缩放、拖动平移、拖边/角改大小、最大化/还原。
 *
 * 与聊天图片缓存（imgview.c）解耦；主窗口只通过 image_viewer_host_t 注入
 * 弹窗打开、布局、安全文本和错误提示这些宿主能力。
 */
#include "image_viewer.h"
#include "imgview.h"
#include "i18n.h"
#include "util.h"

#include <math.h>
#include <string.h>

static image_viewer_host_t s_viewer_host;

void image_viewer_init(const image_viewer_host_t* host) {
  if (host != NULL) {
    s_viewer_host = *host;
  } else {
    memset(&s_viewer_host, 0, sizeof(s_viewer_host));
  }
}

#define IV_SC(v) ((int32_t)((v) * (s_viewer_host.scale != NULL ? s_viewer_host.scale() : 1.0f)))

/* ------------------------------------------------------------ 图片查看器
 * 点聊天里的缩略图打开：弹窗支持拖边/角改大小、标题栏双击或按钮最大化；
 * 底部缩放条调缩放比例（5%~800%，对数刻度），图比视口大时按住图拖动平移；
 * 单击图（没拖动）/ Close / Esc / Enter 关闭。 */
#define IMG_ZOOM_MIN 0.05f
#define IMG_ZOOM_MAX 8.0f

typedef enum _img_drag_t {
  IMG_DRAG_NONE = 0,
  IMG_DRAG_PAN,
  IMG_DRAG_ZOOM,
  IMG_DRAG_MOVE,
  IMG_DRAG_RS_RIGHT,
  IMG_DRAG_RS_BOTTOM,
  IMG_DRAG_RS_CORNER
} img_drag_t;

static widget_t* s_imgDlg = NULL;
static bitmap_t* s_imgBmp = NULL;
static int32_t s_img_bw = 0;
static int32_t s_img_bh = 0;
static float s_img_zoom = 1.0f; /* 100% = 原图像素 */
static bool_t s_img_fit = TRUE; /* 没手动缩放过：跟着视口大小自适应 */
static float s_img_pan_x = 0.0f;
static float s_img_pan_y = 0.0f;
static bool_t s_img_max = FALSE;
static int32_t s_img_rest_x = 0, s_img_rest_y = 0, s_img_rest_w = 0, s_img_rest_h = 0;
static img_drag_t s_img_drag = IMG_DRAG_NONE;
static int32_t s_img_drag_x0 = 0, s_img_drag_y0 = 0;
static int32_t s_img_drag_dx0 = 0, s_img_drag_dy0 = 0;
static int32_t s_img_drag_w0 = 0, s_img_drag_h0 = 0;
static float s_img_drag_panx0 = 0.0f, s_img_drag_pany0 = 0.0f;
static bool_t s_img_drag_moved = FALSE;
static bool_t s_img_close_pending = FALSE;
static int64_t s_img_last_title_click = 0;

static void img_dlg_origin(widget_t* dlg, int32_t* ox, int32_t* oy) {
  point_t p;
  p.x = 0;
  p.y = 0;
  widget_to_screen(dlg, &p);
  *ox = (int32_t)p.x;
  *oy = (int32_t)p.y;
}

static void img_area_size(int32_t* w, int32_t* h) {
  widget_t* area = s_imgDlg == NULL ? NULL : widget_lookup(s_imgDlg, "img_area", TRUE);
  *w = area == NULL ? 0 : area->w;
  *h = area == NULL ? 0 : area->h;
}

static float img_fit_zoom(int32_t vw, int32_t vh) {
  float z;
  if (s_img_bw <= 0 || s_img_bh <= 0 || vw <= 0 || vh <= 0) return 1.0f;
  z = tk_min((float)vw / (float)s_img_bw, (float)vh / (float)s_img_bh);
  if (z < IMG_ZOOM_MIN) z = IMG_ZOOM_MIN;
  if (z > IMG_ZOOM_MAX) z = IMG_ZOOM_MAX;
  return z;
}

static float img_effective_zoom(int32_t vw, int32_t vh) {
  return s_img_fit ? img_fit_zoom(vw, vh) : s_img_zoom;
}

static void img_clamp_pan(int32_t vw, int32_t vh, float z) {
  float sw = (float)s_img_bw * z;
  float sh = (float)s_img_bh * z;
  float mx = sw > (float)vw ? (sw - (float)vw) * 0.5f : 0.0f;
  float my = sh > (float)vh ? (sh - (float)vh) * 0.5f : 0.0f;
  if (s_img_pan_x > mx) s_img_pan_x = mx;
  if (s_img_pan_x < -mx) s_img_pan_x = -mx;
  if (s_img_pan_y > my) s_img_pan_y = my;
  if (s_img_pan_y < -my) s_img_pan_y = -my;
  if (mx <= 0.0f) s_img_pan_x = 0.0f;
  if (my <= 0.0f) s_img_pan_y = 0.0f;
}

static double img_zoom_to_t(float z) {
  double lo = log((double)IMG_ZOOM_MIN);
  double hi = log((double)IMG_ZOOM_MAX);
  if (z <= IMG_ZOOM_MIN) return 0.0;
  if (z >= IMG_ZOOM_MAX) return 1.0;
  return (log((double)z) - lo) / (hi - lo);
}

static float img_t_to_zoom(double t) {
  double lo = log((double)IMG_ZOOM_MIN);
  double hi = log((double)IMG_ZOOM_MAX);
  if (t < 0.0) t = 0.0;
  if (t > 1.0) t = 1.0;
  return (float)exp(lo + t * (hi - lo));
}

/* 刷新缩放百分比文字 / 缩放条 / 图片区重绘 */
static void img_update_ui(void) {
  widget_t* dlg = s_imgDlg;
  widget_t* area = NULL;
  widget_t* bar = NULL;
  widget_t* lb = NULL;
  int32_t vw = 0, vh = 0;
  float z;
  if (dlg == NULL) return;
  area = widget_lookup(dlg, "img_area", TRUE);
  if (area != NULL) {
    vw = area->w;
    vh = area->h;
  }
  z = img_effective_zoom(vw, vh);
  img_clamp_pan(vw, vh, z);
  lb = widget_lookup(dlg, "lb_zoom", TRUE);
  if (lb != NULL) {
    char buf[32];
    tk_snprintf(buf, sizeof(buf), "%d%%", (int)tk_roundi(z * 100.0f));
    widget_set_text_utf8(lb, buf);
  }
  bar = widget_lookup(dlg, "zoom_bar", TRUE);
  if (bar != NULL) widget_invalidate_force(bar, NULL);
  if (area != NULL) widget_invalidate_force(area, NULL);
}

/* 看图器弹窗内部排版（窗口尺寸一变就重算）：标题 + 最大化/关闭、图片区、缩放条、边缘拖手 */
static void img_dlg_layout(widget_t* dlg) {
  widget_t* w = NULL;
  int32_t pad = IV_SC(16);
  int32_t top = IV_SC(12);
  int32_t title_h = IV_SC(30);
  int32_t btn_w = IV_SC(84);
  int32_t btn_h = IV_SC(30);
  int32_t gap = IV_SC(8);
  int32_t zrow_h = IV_SC(28);
  int32_t img_y = 0;
  int32_t img_bottom = 0;
  int32_t zy = 0;
  int32_t hs = IV_SC(8);
  if (dlg == NULL) return;

  w = widget_lookup(dlg, "lb_title", TRUE);
  if (w != NULL) s_viewer_host.pin(w, pad, top, tk_max(IV_SC(60), dlg->w - 2 * pad - 2 * btn_w - gap - IV_SC(8)), title_h);
  w = widget_lookup(dlg, "btn_ok", TRUE);
  if (w != NULL) s_viewer_host.pin(w, dlg->w - pad - btn_w, top, btn_w, btn_h);
  w = widget_lookup(dlg, "btn_max", TRUE);
  if (w != NULL) s_viewer_host.pin(w, dlg->w - pad - 2 * btn_w - gap, top, btn_w, btn_h);

  img_y = top + title_h + IV_SC(10);
  img_bottom = dlg->h - pad - zrow_h - IV_SC(10);
  w = widget_lookup(dlg, "img_area", TRUE);
  if (w != NULL) s_viewer_host.pin(w, pad, img_y, tk_max(IV_SC(80), dlg->w - 2 * pad),
                         tk_max(IV_SC(80), img_bottom - img_y));

  zy = dlg->h - pad - zrow_h;
  w = widget_lookup(dlg, "lb_zoom", TRUE);
  if (w != NULL) s_viewer_host.pin(w, pad, zy, IV_SC(56), zrow_h);
  w = widget_lookup(dlg, "zoom_bar", TRUE);
  if (w != NULL)
    s_viewer_host.pin(w, pad + IV_SC(60), zy + IV_SC(5), tk_max(IV_SC(60), dlg->w - 2 * pad - IV_SC(60)), zrow_h - IV_SC(10));

  w = widget_lookup(dlg, "img_rs_r", TRUE);
  if (w != NULL) s_viewer_host.pin(w, dlg->w - hs, 0, hs, dlg->h);
  w = widget_lookup(dlg, "img_rs_b", TRUE);
  if (w != NULL) s_viewer_host.pin(w, 0, dlg->h - hs, tk_max(IV_SC(16), dlg->w - hs), hs);
  w = widget_lookup(dlg, "img_rs_br", TRUE);
  if (w != NULL) s_viewer_host.pin(w, dlg->w - hs * 2, dlg->h - hs * 2, hs * 2, hs * 2);

  img_update_ui();
}

static ret_t on_img_area_paint(void* ctx, event_t* e) {
  widget_t* w = WIDGET(e->target);
  paint_event_t* pe = paint_event_cast(e);
  canvas_t* c = pe == NULL ? NULL : pe->c;
  int32_t vw, vh;
  float z, sw, sh;
  int32_t dx, dy, dw, dh;
  rect_t src, dst, clip;
  (void)ctx;
  if (w == NULL || c == NULL || s_imgBmp == NULL || s_img_bw <= 0 || s_img_bh <= 0) return RET_OK;
  vw = w->w;
  vh = w->h;
  if (vw <= 0 || vh <= 0) return RET_OK;
  z = img_effective_zoom(vw, vh);
  img_clamp_pan(vw, vh, z);
  sw = (float)s_img_bw * z;
  sh = (float)s_img_bh * z;
  dw = tk_max(1, (int32_t)(sw + 0.5f));
  dh = tk_max(1, (int32_t)(sh + 0.5f));
  dx = (int32_t)(((float)vw - sw) * 0.5f + s_img_pan_x + 0.5f);
  dy = (int32_t)(((float)vh - sh) * 0.5f + s_img_pan_y + 0.5f);
  src = rect_init(0, 0, (wh_t)s_img_bw, (wh_t)s_img_bh);
  dst = rect_init((xy_t)dx, (xy_t)dy, (wh_t)dw, (wh_t)dh);
  clip = rect_init(0, 0, (wh_t)vw, (wh_t)vh);
  {
    rect_t old_clip;
    canvas_get_clip_rect(c, &old_clip);
    canvas_set_clip_rect_ex(c, &clip, TRUE);
    canvas_draw_image(c, s_imgBmp, &src, &dst);
    canvas_set_clip_rect(c, &old_clip);
  }
  return RET_OK;
}

static ret_t on_img_zoom_paint(void* ctx, event_t* e) {
  widget_t* w = WIDGET(e->target);
  paint_event_t* pe = paint_event_cast(e);
  canvas_t* c = pe == NULL ? NULL : pe->c;
  int32_t vw = 0, vh = 0;
  float z, t;
  int32_t track_y, track_h, kw, fill_w, kx;
  (void)ctx;
  if (w == NULL || c == NULL || w->w <= 0 || w->h <= 0) return RET_OK;
  img_area_size(&vw, &vh);
  z = img_effective_zoom(vw, vh);
  t = (float)img_zoom_to_t(z);
  track_h = tk_max(IV_SC(4), IV_SC(6));
  track_y = (w->h - track_h) / 2;
  canvas_set_fill_color(c, color_init(0x3A, 0x3E, 0x44, 0xff));
  canvas_fill_rect(c, 0, track_y, w->w, track_h);
  fill_w = (int32_t)((float)w->w * t + 0.5f);
  canvas_set_fill_color(c, color_init(0x4C, 0x8D, 0xF6, 0xff));
  canvas_fill_rect(c, 0, track_y, fill_w, track_h);
  kw = tk_max(IV_SC(10), IV_SC(12));
  kx = fill_w - kw / 2;
  if (kx < 0) kx = 0;
  if (kx + kw > w->w) kx = w->w - kw;
  canvas_set_fill_color(c, color_init(0xEA, 0xEA, 0xEA, 0xff));
  canvas_fill_rect(c, kx, 0, kw, w->h);
  return RET_OK;
}

static ret_t on_img_grip_paint(void* ctx, event_t* e) {
  widget_t* w = WIDGET(e->target);
  paint_event_t* pe = paint_event_cast(e);
  canvas_t* c = pe == NULL ? NULL : pe->c;
  int32_t k = tk_max(2, IV_SC(3));
  int32_t gap = k + IV_SC(2);
  int32_t i;
  (void)ctx;
  if (w == NULL || c == NULL) return RET_OK;
  canvas_set_fill_color(c, color_init(0x9A, 0xA0, 0xA8, 0xff));
  for (i = 0; i < 3; i++) {
    canvas_fill_rect(c, w->w - k - IV_SC(2) - i * gap, w->h - k - IV_SC(2), k, k);
    if (i > 0) canvas_fill_rect(c, w->w - k - IV_SC(2), w->h - k - IV_SC(2) - i * gap, k, k);
  }
  return RET_OK;
}

static void img_set_zoom(float z, bool_t fit) {
  int32_t vw = 0, vh = 0;
  if (z < IMG_ZOOM_MIN) z = IMG_ZOOM_MIN;
  if (z > IMG_ZOOM_MAX) z = IMG_ZOOM_MAX;
  s_img_zoom = z;
  s_img_fit = fit;
  img_area_size(&vw, &vh);
  img_clamp_pan(vw, vh, img_effective_zoom(vw, vh));
  img_update_ui();
}

static ret_t on_img_area_down(void* ctx, event_t* e) {
  pointer_event_t* evt = pointer_event_cast(e);
  (void)ctx;
  if (evt == NULL) return RET_OK;
  if (evt->button != 0 && evt->button != 1) return RET_OK;
  s_img_drag = IMG_DRAG_PAN;
  s_img_drag_x0 = (int32_t)evt->x;
  s_img_drag_y0 = (int32_t)evt->y;
  s_img_drag_panx0 = s_img_pan_x;
  s_img_drag_pany0 = s_img_pan_y;
  s_img_drag_moved = FALSE;
  return RET_STOP;
}

static ret_t on_img_zoom_down(void* ctx, event_t* e) {
  widget_t* bar = WIDGET(e->target);
  pointer_event_t* evt = pointer_event_cast(e);
  int32_t ox = 0, oy = 0, lx = 0;
  float z;
  (void)ctx;
  if (bar == NULL || evt == NULL) return RET_OK;
  if (evt->button != 0 && evt->button != 1) return RET_OK;
  img_dlg_origin(s_imgDlg, &ox, &oy);
  lx = (int32_t)evt->x - ox - bar->x;
  z = img_t_to_zoom(bar->w > 0 ? (double)lx / (double)bar->w : 0.0);
  s_img_drag = IMG_DRAG_ZOOM;
  s_img_drag_moved = TRUE; /* 拖动缩放条不算点图关闭 */
  img_set_zoom(z, FALSE);
  return RET_STOP;
}

static ret_t on_img_resize_down(void* ctx, event_t* e) {
  pointer_event_t* evt = pointer_event_cast(e);
  int32_t mode = (int32_t)(intptr_t)ctx;
  if (s_imgDlg == NULL || evt == NULL) return RET_OK;
  if (evt->button != 0 && evt->button != 1) return RET_OK;
  s_img_drag = (img_drag_t)mode;
  s_img_drag_x0 = (int32_t)evt->x;
  s_img_drag_y0 = (int32_t)evt->y;
  s_img_drag_dx0 = s_imgDlg->x;
  s_img_drag_dy0 = s_imgDlg->y;
  s_img_drag_w0 = s_imgDlg->w;
  s_img_drag_h0 = s_imgDlg->h;
  s_img_drag_moved = FALSE;
  return RET_STOP;
}

static ret_t on_img_title_down(void* ctx, event_t* e) {
  pointer_event_t* evt = pointer_event_cast(e);
  (void)ctx;
  if (s_imgDlg == NULL || evt == NULL) return RET_OK;
  if (evt->button != 0 && evt->button != 1) return RET_OK;
  s_img_drag = IMG_DRAG_MOVE;
  s_img_drag_x0 = (int32_t)evt->x;
  s_img_drag_y0 = (int32_t)evt->y;
  s_img_drag_dx0 = s_imgDlg->x;
  s_img_drag_dy0 = s_imgDlg->y;
  s_img_drag_moved = FALSE;
  return RET_STOP;
}

static ret_t on_img_dlg_pointer_move(void* ctx, event_t* e) {
  pointer_event_t* evt = pointer_event_cast(e);
  int32_t dx, dy;
  (void)ctx;
  if (s_imgDlg == NULL || evt == NULL || s_img_drag == IMG_DRAG_NONE) return RET_OK;
  dx = (int32_t)evt->x - s_img_drag_x0;
  dy = (int32_t)evt->y - s_img_drag_y0;
  switch (s_img_drag) {
    case IMG_DRAG_PAN: {
      int32_t vw = 0, vh = 0;
      if (tk_abs(dx) + tk_abs(dy) >= 3) s_img_drag_moved = TRUE;
      if (!s_img_drag_moved) return RET_STOP;
      s_img_pan_x = s_img_drag_panx0 + (float)dx;
      s_img_pan_y = s_img_drag_pany0 + (float)dy;
      img_area_size(&vw, &vh);
      img_clamp_pan(vw, vh, img_effective_zoom(vw, vh));
      img_update_ui();
      return RET_STOP;
    }
    case IMG_DRAG_ZOOM: {
      widget_t* bar = widget_lookup(s_imgDlg, "zoom_bar", TRUE);
      int32_t ox = 0, oy = 0, lx = 0;
      if (bar == NULL) return RET_STOP;
      img_dlg_origin(s_imgDlg, &ox, &oy);
      lx = (int32_t)evt->x - ox - bar->x;
      img_set_zoom(img_t_to_zoom(bar->w > 0 ? (double)lx / (double)bar->w : 0.0), FALSE);
      return RET_STOP;
    }
    case IMG_DRAG_MOVE: {
      int32_t pw = s_imgDlg->parent == NULL ? 0 : s_imgDlg->parent->w;
      int32_t ph = s_imgDlg->parent == NULL ? 0 : s_imgDlg->parent->h;
      int32_t nx = s_img_drag_dx0 + dx;
      int32_t ny = s_img_drag_dy0 + dy;
      if (tk_abs(dx) + tk_abs(dy) >= 3) s_img_drag_moved = TRUE;
      if (pw > 0) {
        if (nx < 0) nx = 0;
        if (nx + s_imgDlg->w > pw) nx = tk_max(0, pw - s_imgDlg->w);
      }
      if (ph > 0) {
        if (ny < 0) ny = 0;
        if (ny + s_imgDlg->h > ph) ny = tk_max(0, ph - s_imgDlg->h);
      }
      s_viewer_host.pin(s_imgDlg, nx, ny, s_imgDlg->w, s_imgDlg->h);
      return RET_STOP;
    }
    case IMG_DRAG_RS_RIGHT:
    case IMG_DRAG_RS_BOTTOM:
    case IMG_DRAG_RS_CORNER: {
      int32_t pw = s_imgDlg->parent == NULL ? 0 : s_imgDlg->parent->w;
      int32_t ph = s_imgDlg->parent == NULL ? 0 : s_imgDlg->parent->h;
      int32_t minw = IV_SC(320), minh = IV_SC(240);
      int32_t nw = s_img_drag_w0, nh = s_img_drag_h0;
      s_img_drag_moved = TRUE;
      if (s_img_drag == IMG_DRAG_RS_RIGHT || s_img_drag == IMG_DRAG_RS_CORNER) {
        nw = s_img_drag_w0 + dx;
        if (pw > 0) nw = tk_min(nw, pw - s_img_drag_dx0 - IV_SC(8));
        nw = tk_max(nw, minw);
      }
      if (s_img_drag == IMG_DRAG_RS_BOTTOM || s_img_drag == IMG_DRAG_RS_CORNER) {
        nh = s_img_drag_h0 + dy;
        if (ph > 0) nh = tk_min(nh, ph - s_img_drag_dy0 - IV_SC(8));
        nh = tk_max(nh, minh);
      }
      s_viewer_host.pin(s_imgDlg, s_img_drag_dx0, s_img_drag_dy0, nw, nh);
      img_dlg_layout(s_imgDlg);
      widget_invalidate_force(s_imgDlg, NULL);
      return RET_STOP;
    }
    default:
      break;
  }
  return RET_OK;
}

static void img_toggle_max(void) {
  widget_t* dlg = s_imgDlg;
  int32_t pw = 0, ph = 0;
  int32_t margin = IV_SC(8);
  if (dlg == NULL) return;
  if (dlg->parent != NULL) {
    pw = dlg->parent->w;
    ph = dlg->parent->h;
  }
  if (!s_img_max) {
    s_img_rest_x = dlg->x;
    s_img_rest_y = dlg->y;
    s_img_rest_w = dlg->w;
    s_img_rest_h = dlg->h;
    if (pw > margin * 2 + IV_SC(200) && ph > margin * 2 + IV_SC(160)) {
      s_img_max = TRUE;
      s_viewer_host.pin(dlg, margin, margin, pw - 2 * margin, ph - 2 * margin);
    }
  } else {
    s_img_max = FALSE;
    s_viewer_host.pin(dlg, s_img_rest_x, s_img_rest_y, s_img_rest_w, s_img_rest_h);
  }
  s_viewer_host.set_text_safe(widget_lookup(dlg, "btn_max", TRUE), s_img_max ? TR("Restore") : TR("Maximize"));
  img_dlg_layout(dlg);
  widget_invalidate_force(dlg, NULL);
}

static ret_t on_img_max_click(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  img_toggle_max();
  return RET_OK;
}

/* 弹窗被其他路径销毁（关窗/切会话等）时把全局指针和位图收干净 */
static ret_t on_img_dlg_destroy(void* ctx, event_t* e) {
  widget_t* w = WIDGET(e->target);
  (void)ctx;
  if (s_imgDlg != NULL && w == s_imgDlg) {
    s_imgDlg = NULL;
    s_img_drag = IMG_DRAG_NONE;
    if (s_imgBmp != NULL) {
      bitmap_destroy(s_imgBmp);
      s_imgBmp = NULL;
    }
  }
  return RET_OK;
}

void image_viewer_close(void) {
  if (s_imgBmp != NULL) {
    bitmap_destroy(s_imgBmp);
    s_imgBmp = NULL;
  }
  s_img_drag = IMG_DRAG_NONE;
  s_img_close_pending = FALSE;
  if (s_imgDlg != NULL) {
    widget_t* dlg = s_imgDlg;
    s_imgDlg = NULL; /* 先置 NULL：下面 window_close 触发 EVT_DESTROY 时不会再动位图 */
    window_close(dlg);
  }
}

static ret_t img_close_idle(const idle_info_t* info) {
  (void)info;
  if (s_img_close_pending) {
    s_img_close_pending = FALSE;
    image_viewer_close();
  }
  return RET_REMOVE;
}

static ret_t on_img_dlg_pointer_up(void* ctx, event_t* e) {
  img_drag_t mode = s_img_drag;
  bool_t moved = s_img_drag_moved;
  pointer_event_t* evt = pointer_event_cast(e);
  (void)ctx;
  if (s_imgDlg == NULL) return RET_OK;
  s_img_drag = IMG_DRAG_NONE;
  if (mode == IMG_DRAG_PAN && !moved) {
    /* 单击图片（没有拖动）= 关闭，保留原来的点一下关掉 */
    s_img_close_pending = TRUE;
    idle_add(img_close_idle, NULL);
    return RET_STOP;
  }
  if (mode == IMG_DRAG_MOVE && !moved && evt != NULL) {
    int64_t t = now_ms();
    if (s_img_last_title_click > 0 && t - s_img_last_title_click < 350) {
      s_img_last_title_click = 0;
      img_toggle_max();
    } else {
      s_img_last_title_click = t;
    }
    return RET_STOP;
  }
  return mode == IMG_DRAG_NONE ? RET_OK : RET_STOP;
}

static ret_t on_img_close(void* ctx, event_t* e) {
  (void)ctx;
  (void)e;
  image_viewer_close();
  return RET_OK;
}

static ret_t on_img_dlg_key(void* ctx, event_t* e) {
  key_event_t* ke = key_event_cast(e);
  (void)ctx;
  if (ke == NULL) return RET_OK;
  if (ke->key == TK_KEY_ESCAPE || ke->key == TK_KEY_RETURN || ke->key == TK_KEY_KP_ENTER) {
    image_viewer_close();
    return RET_STOP;
  }
  return RET_OK;
}

void image_viewer_open(const char* path) {
  widget_t* dlg;
  widget_t* area;
  widget_t* bar;
  widget_t* btn;
  widget_t* w;
  bitmap_t* bmp;
  int32_t bw = 0, bh = 0;
  char title[512];
  if (path == NULL || *path == '\0') return;
  image_viewer_close();
  /* 单独加载一份全分辨率位图（不借缩略图缓存）：看图器开着的时候聊天还在刷新，
     缓存淘汰会把缓存的 bitmap_destroy 掉，攥着它的指针会悬空。 */
  bmp = img_load_owned(path, &bw, &bh);
  if (bmp == NULL) {
    if (s_viewer_host.report_error != NULL) s_viewer_host.report_error(path);
    return;
  }
  dlg = s_viewer_host.open_dialog("dlg_image");
  if (dlg == NULL) {
    bitmap_destroy(bmp);
    return;
  }
  s_imgDlg = dlg;
  s_imgBmp = bmp;
  s_img_bw = bw;
  s_img_bh = bh;
  s_img_zoom = 1.0f;
  s_img_fit = TRUE;
  s_img_pan_x = 0.0f;
  s_img_pan_y = 0.0f;
  s_img_max = FALSE;
  s_img_drag = IMG_DRAG_NONE;
  s_img_close_pending = FALSE;
  s_img_last_title_click = 0;
  widget_on(dlg, EVT_DESTROY, on_img_dlg_destroy, NULL);
  widget_on(dlg, EVT_KEY_DOWN, on_img_dlg_key, NULL);
  widget_on(dlg, EVT_POINTER_MOVE_BEFORE_CHILDREN, on_img_dlg_pointer_move, NULL);
  widget_on(dlg, EVT_POINTER_UP_BEFORE_CHILDREN, on_img_dlg_pointer_up, NULL);
  tk_snprintf(title, sizeof(title), "%s  ·  %dx%d", dir_basename(path), bw, bh);
  s_viewer_host.set_text_safe(widget_lookup(dlg, "lb_title", TRUE), title);
  area = widget_lookup(dlg, "img_area", TRUE);
  if (area != NULL) {
    widget_on(area, EVT_PAINT, on_img_area_paint, NULL);
    widget_on(area, EVT_POINTER_DOWN, on_img_area_down, NULL);
  }
  bar = widget_lookup(dlg, "zoom_bar", TRUE);
  if (bar != NULL) {
    widget_on(bar, EVT_PAINT, on_img_zoom_paint, NULL);
    widget_on(bar, EVT_POINTER_DOWN, on_img_zoom_down, NULL);
  }
  btn = widget_lookup(dlg, "btn_ok", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_img_close, NULL);
  btn = widget_lookup(dlg, "btn_max", TRUE);
  if (btn != NULL) widget_on(btn, EVT_CLICK, on_img_max_click, NULL);
  w = widget_lookup(dlg, "lb_title", TRUE);
  if (w != NULL) widget_on(w, EVT_POINTER_DOWN, on_img_title_down, NULL);
  w = widget_lookup(dlg, "img_rs_r", TRUE);
  if (w != NULL) widget_on(w, EVT_POINTER_DOWN, on_img_resize_down, (void*)(intptr_t)IMG_DRAG_RS_RIGHT);
  w = widget_lookup(dlg, "img_rs_b", TRUE);
  if (w != NULL) widget_on(w, EVT_POINTER_DOWN, on_img_resize_down, (void*)(intptr_t)IMG_DRAG_RS_BOTTOM);
  w = widget_lookup(dlg, "img_rs_br", TRUE);
  if (w != NULL) {
    widget_on(w, EVT_POINTER_DOWN, on_img_resize_down, (void*)(intptr_t)IMG_DRAG_RS_CORNER);
    widget_on(w, EVT_AFTER_PAINT, on_img_grip_paint, NULL);
  }
  /* 初始尺寸收进主窗口里并居中（小屏/高缩放下 XML 的 920x660 可能放不下） */
  {
    int32_t pw = dlg->parent == NULL ? 0 : dlg->parent->w;
    int32_t ph = dlg->parent == NULL ? 0 : dlg->parent->h;
    int32_t margin = IV_SC(16);
    if (pw > 0 && ph > 0) {
      int32_t nw = tk_min(dlg->w, tk_max(IV_SC(300), pw - 2 * margin));
      int32_t nh = tk_min(dlg->h, tk_max(IV_SC(240), ph - 2 * margin));
      int32_t nx = (pw - nw) / 2;
      int32_t ny = (ph - nh) / 2;
      if (nx < 0) nx = 0;
      if (ny < 0) ny = 0;
      if (nw != dlg->w || nh != dlg->h || dlg->x != nx || dlg->y != ny)
        s_viewer_host.pin(dlg, nx, ny, nw, nh);
    }
  }
  img_dlg_layout(dlg);
  widget_invalidate_force(dlg, NULL);
}


