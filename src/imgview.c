/**
 * \file imgview.c
 * \brief 图片缩略图/查看器的公用部分：读图缓存、等比缩放绘制、从文本/消息里找图片文件。
 */
#include "imgview.h"
#include "base/assets_manager.h"
#include "base/image_loader.h"
#include "base/idle.h"
#include <cJSON.h>
#include <stdlib.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

/* ---------------------------------------------------------------- 读图缓存 */

#define IMG_CACHE_MAX 32
/* 缓存按像素总量限额（约 96MB @4B/px），不能只看张数：32 张 4000x3000 的照片
   解出来是 1.5GB。超过预算就从最久没用的开始丢，直到装得下。 */
#define IMG_CACHE_BUDGET_PIXELS (24 * 1024 * 1024)
typedef struct _img_cache_entry {
  char* path;
  bitmap_t bmp;
  int64_t seq;
} img_cache_entry_t;

static img_cache_entry_t s_cache[IMG_CACHE_MAX];
static int32_t s_cache_n = 0;
static int64_t s_seq = 0;
static int64_t s_cache_pixels = 0;

/* 被淘汰的 bitmap 不能立刻 bitmap_destroy：GPU 后端（nanovg_plus）在画一帧时
   只是把贴图引用排进命令缓冲，帧末才提交；如果画第一张缩略图时触发了淘汰，
   把后面还要用（或当前帧已引用）的 bitmap 的 GL 贴图立刻删掉，帧末就找不到
   贴图了，表现为某个缩略图整块变黑。先攒到 idle（下一帧绘制之前、上一帧已经
   swap 之后）再真正释放。 */
static bitmap_t* s_pending = NULL;
static int32_t s_pending_n = 0;
static int32_t s_pending_cap = 0;
static bool_t s_pending_scheduled = FALSE;

static ret_t img_pending_destroy_idle(const idle_info_t* info) {
  int32_t i;
  (void)info;
  s_pending_scheduled = FALSE;
  for (i = 0; i < s_pending_n; i++) {
    bitmap_destroy(&(s_pending[i]));
  }
  s_pending_n = 0;
  s_pending_cap = 0;
  TKMEM_FREE(s_pending);
  s_pending = NULL;
  return RET_REMOVE;
}

static void img_cache_defer_destroy(bitmap_t* bmp) {
  if (bmp == NULL) return;
  if (s_pending_n >= s_pending_cap) {
    int32_t ncap = s_pending_cap > 0 ? s_pending_cap * 2 : 8;
    bitmap_t* np = (bitmap_t*)TKMEM_REALLOC(s_pending, sizeof(bitmap_t) * (size_t)ncap);
    if (np == NULL) {
      bitmap_destroy(bmp);
      return;
    }
    s_pending = np;
    s_pending_cap = ncap;
  }
  s_pending[s_pending_n++] = *bmp;
  memset(bmp, 0, sizeof(*bmp));
  if (!s_pending_scheduled) {
    s_pending_scheduled = idle_add(img_pending_destroy_idle, NULL) != 0;
    if (!s_pending_scheduled) {
      img_pending_destroy_idle(NULL);
    }
  }
}

static bool_t img_load_bitmap_file(const char* path, bitmap_t* out) {
  assets_manager_t* am = assets_manager();
  asset_info_t* ai = NULL;
  ret_t ret;
  memset(out, 0, sizeof(*out));
  if (am == NULL || path == NULL || *path == '\0') return FALSE;
  ai = assets_manager_load_file(am, ASSET_TYPE_IMAGE, path);
  if (ai == NULL) return FALSE;
  ret = image_loader_load_image(ai, out);
  assets_manager_unref(am, ai);
  if (ret != RET_OK) {
    memset(out, 0, sizeof(*out));
    return FALSE;
  }
  return TRUE;
}

bitmap_t* img_load_owned(const char* path, int32_t* out_w, int32_t* out_h) {
  bitmap_t* bmp;
  if (path == NULL || *path == '\0') return NULL;
  bmp = (bitmap_t*)TKMEM_ZALLOC(bitmap_t);
  if (bmp == NULL) return NULL;
  if (!img_load_bitmap_file(path, bmp)) {
    TKMEM_FREE(bmp);
    return NULL;
  }
  bmp->should_free_handle = TRUE;
  if (out_w != NULL) *out_w = (int32_t)bmp->w;
  if (out_h != NULL) *out_h = (int32_t)bmp->h;
  return bmp;
}

static void img_cache_evict_index(int32_t idx) {
  int32_t k;
  if (idx < 0 || idx >= s_cache_n) return;
  s_cache_pixels -= (int64_t)s_cache[idx].bmp.w * (int64_t)s_cache[idx].bmp.h;
  TKMEM_FREE(s_cache[idx].path);
  img_cache_defer_destroy(&(s_cache[idx].bmp));
  for (k = idx; k + 1 < s_cache_n; k++) s_cache[k] = s_cache[k + 1];
  s_cache_n--;
  memset(&(s_cache[s_cache_n]), 0, sizeof(s_cache[0]));
}

static void img_cache_evict_oldest(void) {
  int32_t k, oldest = 0;
  if (s_cache_n <= 0) return;
  for (k = 1; k < s_cache_n; k++) {
    if (s_cache[k].seq < s_cache[oldest].seq) oldest = k;
  }
  img_cache_evict_index(oldest);
}

bool_t img_cache_has(const char* path) {
  int32_t i;
  if (path == NULL || *path == '\0') return FALSE;
  for (i = 0; i < s_cache_n; i++) {
    if (tk_str_eq(s_cache[i].path, path)) return TRUE;
  }
  return FALSE;
}

#ifdef __EMSCRIPTEN__
static ret_t img_web_bitmap_destroy(bitmap_t* img) {
  if (img != NULL && img->specific != NULL) {
    int32_t id = tk_pointer_to_int(img->specific);
    if (id > 0) {
      EM_ASM({ if (typeof ImageCache !== 'undefined') ImageCache.remove($0); }, id);
    }
    img->specific = NULL;
  }
  return RET_OK;
}
#endif

bool_t img_cache_put_web_handle(const char* key, int32_t web_id, int32_t w, int32_t h) {
  int32_t i;
  bitmap_t bmp;
  int64_t pixels;
  if (key == NULL || *key == '\0' || web_id <= 0 || w <= 0 || h <= 0) return FALSE;
  for (i = 0; i < s_cache_n; i++) {
    if (tk_str_eq(s_cache[i].path, key)) {
      img_cache_evict_index(i);
      break;
    }
  }
  memset(&bmp, 0, sizeof(bmp));
  bmp.w = (wh_t)w;
  bmp.h = (wh_t)h;
  bmp.format = BITMAP_FMT_RGBA8888;
  bmp.specific = tk_pointer_from_int(web_id);
#ifdef __EMSCRIPTEN__
  bmp.specific_destroy = img_web_bitmap_destroy;
#endif
  pixels = (int64_t)w * (int64_t)h;
  while (s_cache_n > 0 &&
         (s_cache_n >= IMG_CACHE_MAX || s_cache_pixels + pixels > IMG_CACHE_BUDGET_PIXELS)) {
    img_cache_evict_oldest();
  }
  s_cache[s_cache_n].path = xstrdup(key);
  s_cache[s_cache_n].bmp = bmp;
  s_cache[s_cache_n].seq = ++s_seq;
  s_cache_pixels += pixels;
  s_cache_n++;
  return TRUE;
}

bitmap_t* img_file_bitmap(const char* path, int32_t* out_w, int32_t* out_h) {
  int32_t i;
  if (path == NULL || *path == '\0') return NULL;
  for (i = 0; i < s_cache_n; i++) {
    if (tk_str_eq(s_cache[i].path, path)) {
      s_cache[i].seq = ++s_seq;
      if (out_w != NULL) *out_w = (int32_t)s_cache[i].bmp.w;
      if (out_h != NULL) *out_h = (int32_t)s_cache[i].bmp.h;
      return &(s_cache[i].bmp);
    }
  }
#ifdef PIGUI_WEB_CLIENT
  /* WASM 端无本地文件系统，图片由异步 read_image 经浏览器解码后通过 img_cache_put_web_handle 入缓存 */
  return NULL;
#else
  {
    bitmap_t bmp;
    int64_t pixels;
    if (!img_load_bitmap_file(path, &bmp)) return NULL;
    pixels = (int64_t)bmp.w * (int64_t)bmp.h;
    while (s_cache_n > 0 &&
           (s_cache_n >= IMG_CACHE_MAX || s_cache_pixels + pixels > IMG_CACHE_BUDGET_PIXELS)) {
      img_cache_evict_oldest();
    }
    s_cache[s_cache_n].path = xstrdup(path);
    s_cache[s_cache_n].bmp = bmp;
    s_cache[s_cache_n].seq = ++s_seq;
    s_cache_pixels += pixels;
    if (out_w != NULL) *out_w = (int32_t)bmp.w;
    if (out_h != NULL) *out_h = (int32_t)bmp.h;
    return &(s_cache[s_cache_n++].bmp);
  }
#endif
}

void img_draw_fit(canvas_t* c, bitmap_t* bmp, int32_t x, int32_t y, int32_t w, int32_t h,
                  bool_t upscale) {
  int32_t bw, bh;
  float_t k;
  int32_t dw, dh, dx, dy;
  rect_t src, dst;
  if (c == NULL || bmp == NULL || bmp->w == 0 || bmp->h == 0 || w <= 0 || h <= 0) return;
  bw = (int32_t)bmp->w;
  bh = (int32_t)bmp->h;
  k = tk_min((float_t)w / (float_t)bw, (float_t)h / (float_t)bh);
  if (!upscale && k > 1.0f) k = 1.0f;
  dw = (int32_t)((float_t)bw * k);
  dh = (int32_t)((float_t)bh * k);
  if (dw < 1) dw = 1;
  if (dh < 1) dh = 1;
  dx = x + (w - dw) / 2;
  dy = y + (h - dh) / 2;
  src = rect_init(0, 0, (wh_t)bw, (wh_t)bh);
  dst = rect_init((xy_t)dx, (xy_t)dy, (wh_t)dw, (wh_t)dh);
  canvas_draw_image(c, bmp, &src, &dst);
}

/* ---------------------------------------------------------------- 图片列表 */

bool_t img_list_has(const sb_t* list, const char* path) {
  size_t i;
  size_t n;
  if (list == NULL || path == NULL || list->len == 0 || list->p == NULL) return FALSE;
  n = strlen(path);
  i = 0;
  while (i < list->len) {
    size_t start = i;
    while (i < list->len && list->p[i] != '\n') i++;
    if ((i - start) == n && memcmp(list->p + start, path, n) == 0) return TRUE;
    i++;
  }
  return FALSE;
}

static void img_list_push(sb_t* out, const char* path) {
  if (out == NULL || path == NULL || *path == '\0') return;
  if (out->len > 0) sb_append_char(out, '\n');
  sb_append(out, path);
}

/* ---------------------------------------------------------------- 路径识别 */

static bool_t img_is_abs_path(const char* p) {
  if (p == NULL) return FALSE;
  if (p[0] == '/' || p[0] == '\\') return TRUE;
  if (((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z')) && p[1] == ':') return TRUE;
  return FALSE;
}

/* 等价正则：^[A-Za-z][A-Za-z0-9+.-]+:(?://|\\\\)
 * 即至少两个字符的 URL scheme，后面紧跟 // 或 \\（含 https:\\host 这种写反斜杠的）。
 * 不用 POSIX regex 是为了 Windows/Linux/macOS 同一套 C 代码、无额外依赖和编译开销；
 * scheme 至少 2 字符顺便排除 Windows 的 C:\\ / C:/ 盘符。 */
static bool_t img_is_url_like(const char* p) {
  const char* s = p;
  if (s == NULL || *s == '\0') return FALSE;
  if (!((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z'))) return FALSE;
  s++;
  while ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') ||
         (*s >= '0' && *s <= '9') || *s == '+' || *s == '-' || *s == '.')
    s++;
  if (*s != ':' || (s - p) < 2 || s[1] == '\0') return FALSE;
  return (s[1] == '/' && s[2] == '/') || (s[1] == '\\' && s[2] == '\\');
}

/* URL 或 UNC 网络路径不能拿去 path_exists：
 * Windows 会把 //host/... 当成网络共享去连 SMB，主线程会卡在系统调用里
 * 几十秒甚至一直不返回（模型输出里的 https://.../a.png 去掉 https: 后正是这种形态）。 */
static bool_t img_is_remote_path(const char* p) {
  if (p == NULL) return FALSE;
  /* 协议相对 URL / UNC 风格开头，等价正则：^(?://|\\\\) */
  if (p[0] == '/' && p[1] == '/') return TRUE;
  if (p[0] == '\\' && p[1] == '\\') return TRUE;
  if (img_is_url_like(p)) return TRUE;
#ifdef _WIN32
  /* Windows 对混用/重复分隔符更敏感：路径里任意 // 或 \\ 都不交给 path_exists，
     避免任何变形的网络路径把主线程阻塞在 SMB 系统调用里。
     Linux/macOS 不启用这条：合法本地路径里出现 //（如 /home//user/a.png）不应被误跳过。 */
  if (strstr(p, "//") != NULL || strstr(p, "\\\\") != NULL) return TRUE;
#endif
  return FALSE;
}

static bool_t img_ci_prefix(const char* s, const char* lit) {
  size_t i;
  for (i = 0; lit[i] != '\0'; i++) {
    char a = s[i];
    char b = lit[i];
    if (a == '\0') return FALSE;
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    if (a != b) return FALSE;
  }
  return TRUE;
}

/* 当前位置是不是某个支持的图片扩展名（返回扩展名长度） */
static int32_t img_ext_at(const char* p) {
  if (img_ci_prefix(p, ".png")) return 4;
  if (img_ci_prefix(p, ".jpg")) return 4;
  if (img_ci_prefix(p, ".jpeg")) return 5;
  if (img_ci_prefix(p, ".gif")) return 4;
  if (img_ci_prefix(p, ".bmp")) return 4;
  if (img_ci_prefix(p, ".webp")) return 5;
  return 0;
}

static bool_t img_path_char(unsigned char c) {
  if (c < 32 || c == 127) return FALSE;
  if (c == ' ' || c == '\t' || c == '\r' || c == '\n') return FALSE;
  switch (c) {
    case '"':
    case '\'':
    case '`':
    case '<':
    case '>':
    case '|':
    case '*':
    case '?':
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case ',':
    case ';':
    case '=':
      return FALSE;
    default:
      return TRUE;
  }
}

static void img_try_file(const char* path, sb_t* out, int32_t* added, int32_t max_add,
                         bool_t require_exists) {
  if (*added >= max_add || path == NULL || *path == '\0') return;
  if (img_is_remote_path(path)) return;
  if (require_exists) {
    if (!path_exists(path)) return;
    if (path_is_dir(path)) return;
  }
  if (img_list_has(out, path)) return;
  img_list_push(out, path);
  (*added)++;
}

/* 把一个候选（可能是相对路径）试着当图片文件加进 out */
static void img_try_candidate(const char* cand, const char* base_dir, sb_t* out, int32_t* added,
                              int32_t max_add, bool_t require_exists) {
  char* joined;
  if (*added >= max_add || cand == NULL || *cand == '\0') return;
  while (*cand == ' ' || *cand == '\t') cand++;
  if (*cand == '\0') return;
  if (img_is_remote_path(cand)) return;
  if (img_is_abs_path(cand)) {
    img_try_file(cand, out, added, max_add, require_exists);
    return;
  }
  if (base_dir != NULL && *base_dir != '\0') {
    int32_t before = *added;
    joined = path_join(base_dir, cand);
    img_try_file(joined, out, added, max_add, require_exists);
    TKMEM_FREE(joined);
    if (*added > before) return;
  }
  if (require_exists) img_try_file(cand, out, added, max_add, TRUE);
}

/* markdown 图片链接 ![alt](path) —— 路径里可能带空格 */
static int32_t img_scan_md_links(const char* text, const char* base_dir, sb_t* out, int32_t added,
                                 int32_t max_add, bool_t require_exists) {
  const char* p = text;
  while (added < max_add && (p = strstr(p, "](")) != NULL) {
    const char* s = p + 2;
    const char* e = NULL;
    char* tmp;
    size_t len;
    p += 2;
    while (*s == '<' || *s == ' ') s++;
    e = strchr(s, ')');
    if (e == NULL) break;
    /* 去掉末尾的 title（"..."）和尖括号/空白 */
    {
      const char* end = e;
      while (end > s && (end[-1] == ' ' || end[-1] == '\t')) end--;
      if (end > s && end[-1] == '>') {
        end--;
      } else {
        const char* q = end;
        while (q > s && q[-1] != '"' && q[-1] != ' ' && q[-1] != '\t') q--;
        if (q > s && (q[-1] == '"' || q[-1] == ' ' || q[-1] == '\t')) {
          const char* cut = q;
          while (cut > s && (cut[-1] == ' ' || cut[-1] == '\t')) cut--;
          /* 只有当截断点前面还像个路径（含 / 或图片扩展名）才切 */
          if (cut > s && (memchr(s, '/', (size_t)(cut - s)) != NULL || memchr(s, '\\', (size_t)(cut - s)) != NULL))
            end = cut;
        }
      }
      len = (size_t)(end - s);
    }
    if (len > 0 && len < 1024) {
      tmp = xstrndup(s, len);
      img_try_candidate(tmp, base_dir, out, &added, max_add, require_exists);
      TKMEM_FREE(tmp);
    }
    p = e; /* 继续找下一个 */
  }
  return added;
}

int32_t img_collect_from_text_ex(const char* text, const char* base_dir, sb_t* out, int32_t max_add,
                                 bool_t require_exists) {
  int32_t added = 0;
  const char* p;
  if (text == NULL || out == NULL) return 0;
  if (max_add <= 0) max_add = 12;

  added = img_scan_md_links(text, base_dir, out, added, max_add, require_exists);

  for (p = text; *p != '\0' && added < max_add; p++) {
    int32_t el;
    const char* end;
    const char* start;
    unsigned char nc;
    char* token;
    if (*p != '.') continue;
    el = img_ext_at(p);
    if (el <= 0) continue;
    end = p + el;
    nc = (unsigned char)*end;
    if (nc != 0 && (((nc >= 'a' && nc <= 'z') || (nc >= 'A' && nc <= 'Z') || (nc >= '0' && nc <= '9')) ||
                    nc == '_' || nc == '-' || nc == '.'))
      continue;
    start = p;
    while (start > text) {
      unsigned char pc = (unsigned char)start[-1];
      if (!img_path_char(pc)) break;
      start--;
    }
    if (start == p) continue;
    token = xstrndup(start, (size_t)(end - start));
    /* 1) 整个 token（支持带中文/符号的目录） */
    {
      const char* cand = token;
      int32_t before = added;
      bool_t cand_abs;
      if (img_ci_prefix(cand, "file://")) cand += 7;
      cand_abs = img_is_abs_path(cand);
      /* 远端模式（require_exists=FALSE）只收集包含路径分隔符或相对 base_dir 的真实路径，避免把正文里的“比如 foo.png”误判 */
      if (require_exists || cand_abs || strchr(cand, '/') != NULL || strchr(cand, '\\') != NULL) {
        img_try_candidate(cand, base_dir, out, &added, max_add, require_exists);
      }
      /* 2) 前面粘了句子里别的字（如 "路径：/tmp/a.png"）：从第一个 / 或 \\ 开始再试。 */
      if (added == before && !cand_abs) {
        const char* sl = NULL;
        const char* q;
        for (q = token + 1; *q != '\0'; q++) {
          if (*q == '/' || *q == '\\') {
            sl = q;
            break;
          }
        }
        if (sl != NULL) img_try_candidate(sl, base_dir, out, &added, max_add, require_exists);
      }
    }
    TKMEM_FREE(token);
    p = end - 1;
  }
  return added;
}

int32_t img_collect_from_text(const char* text, const char* base_dir, sb_t* out, int32_t max_add) {
  return img_collect_from_text_ex(text, base_dir, out, max_add, TRUE);
}

/* ---------------------------------------------------------------- 从 content 收图 */

static int32_t img_b64_val(int c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

static uint8_t* img_b64_decode(const char* s, int32_t* out_len) {
  size_t n = strlen(s);
  uint8_t* out = (uint8_t*)TKMEM_ALLOC(n / 4 * 3 + 4);
  size_t o = 0;
  int32_t quad[4];
  int32_t qn = 0;
  size_t i;
  if (out == NULL) return NULL;
  for (i = 0; i < n; i++) {
    int c = (unsigned char)s[i];
    int v;
    if (c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
    if (c == '=') {
      quad[qn++] = -2;
    } else {
      v = img_b64_val(c);
      if (v < 0) continue;
      quad[qn++] = v;
    }
    if (qn == 4) {
      if (quad[0] < 0 || quad[1] < 0) break;
      out[o++] = (uint8_t)((quad[0] << 2) | (quad[1] >> 4));
      if (quad[2] >= 0) {
        out[o++] = (uint8_t)(((quad[1] & 0x0f) << 4) | (quad[2] >> 2));
        if (quad[3] >= 0) out[o++] = (uint8_t)(((quad[2] & 0x03) << 6) | quad[3]);
      }
      qn = 0;
    }
  }
  if (out_len != NULL) *out_len = (int32_t)o;
  if (o == 0) {
    TKMEM_FREE(out);
    return NULL;
  }
  return out;
}

static const char* img_ext_from_mime(const char* mime) {
  if (mime == NULL) return NULL;
  if (strstr(mime, "png") != NULL) return ".png";
  if (strstr(mime, "jpeg") != NULL || strstr(mime, "jpg") != NULL) return ".jpg";
  if (strstr(mime, "gif") != NULL) return ".gif";
  if (strstr(mime, "bmp") != NULL) return ".bmp";
  if (strstr(mime, "webp") != NULL) return ".webp";
  return NULL;
}

uint8_t* img_base64_decode(const char* s, int32_t* out_len) {
  if (s == NULL) {
    if (out_len != NULL) *out_len = 0;
    return NULL;
  }
  return img_b64_decode(s, out_len);
}

const char* img_mime_to_ext(const char* mime) {
  return img_ext_from_mime(mime);
}

/* base64 图片块落盘（按内容哈希命名，重复的不重写），返回 TKMEM 路径（调用方释放） */
static char* img_save_b64(const char* data, const char* mime) {
  uint64_t h = 1469598103934665603ULL;
  const char* p;
  const char* ext = img_ext_from_mime(mime);
  char* dir = NULL;
  char* sub = NULL;
  char* path = NULL;
  if (data == NULL || *data == '\0' || ext == NULL) return NULL;
  for (p = data; *p != '\0'; p++) {
    h ^= (uint8_t)*p;
    h *= 1099511628211ULL;
  }
  dir = app_state_dir();
  sub = path_join(dir, "images");
  path_ensure_dir(dir);
  path_ensure_dir(sub);
  path = xstrdupf("%s/img-%016llx%s", sub, (unsigned long long)h, ext);
  if (!path_exists(path)) {
    int32_t len = 0;
    uint8_t* raw = img_b64_decode(data, &len);
    if (raw == NULL || len <= 0) {
      TKMEM_FREE(path);
      path = NULL;
    } else {
      if (!write_file_all(path, (const char*)raw, (size_t)len)) {
        TKMEM_FREE(path);
        path = NULL;
      }
    }
    TKMEM_FREE(raw);
  }
  TKMEM_FREE(dir);
  TKMEM_FREE(sub);
  return path;
}

int32_t img_collect_from_content_ex(cJSON* content, const char* base_dir, sb_t* out,
                                    bool_t require_exists) {
  int32_t added = 0;
  if (content == NULL || out == NULL) return 0;
  if (cJSON_IsString(content)) {
    return img_collect_from_text_ex(content->valuestring, base_dir, out, 12, require_exists);
  }
  if (!cJSON_IsArray(content)) return 0;
  {
    cJSON* it = NULL;
    cJSON_ArrayForEach(it, content) {
      cJSON* type = cJSON_GetObjectItemCaseSensitive(it, "type");
      if (!cJSON_IsString(type)) continue;
      if (tk_str_eq(type->valuestring, "text")) {
        cJSON* t = cJSON_GetObjectItemCaseSensitive(it, "text");
        if (cJSON_IsString(t))
          added += img_collect_from_text_ex(t->valuestring, base_dir, out, 12 - added,
                                            require_exists);
      } else if (tk_str_eq(type->valuestring, "image")) {
        cJSON* data = cJSON_GetObjectItemCaseSensitive(it, "data");
        cJSON* mime = cJSON_GetObjectItemCaseSensitive(it, "mimeType");
        if (cJSON_IsString(data)) {
#ifdef PIGUI_WEB_CLIENT
          const char* mstr = cJSON_IsString(mime) && mime->valuestring[0] != '\0' ? mime->valuestring
                                                                                  : "image/png";
          uint64_t h = 1469598103934665603ULL;
          const char* p;
          char key[64];
          for (p = data->valuestring; *p != '\0'; p++) {
            h ^= (uint8_t)*p;
            h *= 1099511628211ULL;
          }
          tk_snprintf(key, sizeof(key), "inline://img-%016llx", (unsigned long long)h);
          if (!img_list_has(out, key) && added < 12) {
            img_list_push(out, key);
            added++;
          }
#ifdef __EMSCRIPTEN__
          if (!img_cache_has(key)) {
            EM_ASM(
                {
                  if (window.__piGuiImg && typeof window.__piGuiImg.load === 'function') {
                    window.__piGuiImg.load(UTF8ToString($0), UTF8ToString($1), UTF8ToString($2));
                  }
                },
                key, mstr, data->valuestring);
          }
#endif
#else
          char* path = img_save_b64(data->valuestring, cJSON_IsString(mime) ? mime->valuestring : NULL);
          if (path != NULL) {
            if (!img_list_has(out, path) && added < 12) {
              img_list_push(out, path);
              added++;
            }
            TKMEM_FREE(path);
          }
#endif
        }
      }
    }
  }
  return added;
}

int32_t img_collect_from_content(cJSON* content, const char* base_dir, sb_t* out) {
  return img_collect_from_content_ex(content, base_dir, out, TRUE);
}
