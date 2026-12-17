#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "clip.h"
#include "util.h"

#ifdef _WIN32

#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "tkc/mem.h"
#include "tkc/log.h"
#include "tkc/str.h"
#include "base/bitmap.h"

#ifndef CF_DIBV5
#define CF_DIBV5 17
#endif

/* ------------------------------------------------------------ 编码 / 路径 */

static wchar_t* u8_to_w(const char* s) {
  int32_t n;
  wchar_t* w;
  if (s == NULL) return NULL;
  n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
  if (n <= 0) return NULL;
  w = (wchar_t*)TKMEM_ALLOC(sizeof(wchar_t) * (size_t)n);
  if (w == NULL) return NULL;
  MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
  return w;
}

static char* w_to_u8(const wchar_t* w) {
  int32_t n;
  char* s;
  if (w == NULL) return NULL;
  n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
  if (n <= 0) return NULL;
  s = (char*)TKMEM_ALLOC((size_t)n);
  if (s == NULL) return NULL;
  WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
  return s;
}

static void mkdirs_u8(const char* path) {
  char buf[MAX_PATH * 2];
  char* p;
  if (path == NULL || *path == '\0') return;
  tk_strncpy(buf, path, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';
  for (p = buf; *p != '\0'; p++) {
    if (*p == '/') *p = '\\';
    if (*p == '\\' && p != buf) {
      wchar_t* w;
      *p = '\0';
      w = u8_to_w(buf);
      if (w != NULL) {
        CreateDirectoryW(w, NULL);
        TKMEM_FREE(w);
      }
      *p = '\\';
    }
  }
  {
    wchar_t* w = u8_to_w(buf);
    if (w != NULL) {
      CreateDirectoryW(w, NULL);
      TKMEM_FREE(w);
    }
  }
}

const char* clip_temp_dir(void) {
  static char dir[MAX_PATH * 2] = {0};
  if (dir[0] != '\0') return dir;
  {
    /* 用 util 的 env_get（UTF-16 → UTF-8）：ANSI getenv 碰到中文用户名的 TEMP 会坏 */
    char* env = env_get("PIGUI_PASTE_DIR");
    if (env != NULL && env[0] != '\0') {
      tk_strncpy(dir, env, sizeof(dir) - 1);
    } else {
      char* t = env_get("TEMP");
      if (t == NULL || t[0] == '\0') {
        if (t != NULL) TKMEM_FREE(t);
        t = env_get("TMP");
      }
      tk_snprintf(dir, sizeof(dir), "%s\\piGui", (t == NULL || t[0] == '\0') ? "." : t);
      if (t != NULL) TKMEM_FREE(t);
    }
    if (env != NULL) TKMEM_FREE(env);
    mkdirs_u8(dir);
  }
  return dir;
}

static uint64_t ft_to_u64(const FILETIME* ft) {
  ULARGE_INTEGER u;
  u.LowPart = ft->dwLowDateTime;
  u.HighPart = ft->dwHighDateTime;
  return u.QuadPart;
}

void clip_clean_temp(int32_t n) {
  char pat[MAX_PATH * 2 + 16];
  wchar_t* wp;
  WIN32_FIND_DATAW fd;
  HANDLE h;
  uint64_t now;
  int64_t limit;
  int32_t deleted = 0;
  FILETIME ft;
  if (n < 1) n = 1;
  GetSystemTimeAsFileTime(&ft);
  now = ft_to_u64(&ft);
  limit = (int64_t)n * 24 * 3600 * (int64_t)10000000; /* 100ns 单位 */
  tk_snprintf(pat, sizeof(pat), "%s\\paste-*", clip_temp_dir());
  wp = u8_to_w(pat);
  if (wp == NULL) return;
  h = FindFirstFileW(wp, &fd);
  TKMEM_FREE(wp);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    if ((int64_t)ft_to_u64(&(fd.ftLastWriteTime)) + limit > (int64_t)now) continue;
    {
      char* name = w_to_u8(fd.cFileName);
      if (name != NULL) {
        char* full = xstrdupf("%s\\%s", clip_temp_dir(), name);
        wchar_t* fp = u8_to_w(full);
        if (fp != NULL) {
          if (DeleteFileW(fp)) deleted++;
          TKMEM_FREE(fp);
        }
        TKMEM_FREE(full);
        TKMEM_FREE(name);
      }
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  if (deleted > 0) log_debug("piGui: 临时目录清掉 %d 个过期的粘贴文件\n", deleted);
}

/* ------------------------------------------------------------ DIB -> 位图 */

static uint32_t bits_of(uint32_t mask) {
  uint32_t c = 0;
  while (mask != 0) {
    c += (mask & 1);
    mask >>= 1;
  }
  return c;
}

static int32_t shift_of(uint32_t mask) {
  int32_t s = 0;
  if (mask == 0) return 0;
  while ((mask & 1) == 0) {
    mask >>= 1;
    s++;
  }
  return s;
}

static uint8_t scale_bits(uint32_t v, uint32_t bits) {
  if (bits >= 8) return (uint8_t)v;
  if (bits == 6) return (uint8_t)((v << 2) | (v >> 4));
  if (bits == 5) return (uint8_t)((v << 3) | (v >> 2));
  if (bits == 4) return (uint8_t)(v * 17);
  if (bits == 3) return (uint8_t)(v * 36);
  if (bits == 2) return (uint8_t)(v * 85);
  if (bits == 1) return (uint8_t)(v ? 255 : 0);
  return (uint8_t)v;
}

static uint8_t palette_at(const uint8_t* colors, uint32_t idx, int32_t which) {
  const uint8_t* e = colors + (size_t)idx * 4; /* RGBQUAD：b,g,r,reserved */
  return which == 0 ? e[2] : (which == 1 ? e[1] : e[0]);
}

/* 把一行像素转成 RGBA8888（行序由调用方决定上下） */
static void dib_row(const uint8_t* row, int32_t w, uint16_t bpp, uint32_t comp,
                    const uint8_t* colors, uint32_t ncolors, uint32_t rm, uint32_t gm, uint32_t bm,
                    uint32_t am, uint8_t* dst) {
  int32_t x;
  for (x = 0; x < w; x++) {
    uint8_t* p = dst + (size_t)x * 4; /* AWTK 的 RGBA8888 内存里就是 R,G,B,A */
    if (bpp == 32) {
      uint32_t v = *(const uint32_t*)(row + (size_t)x * 4);
      if (comp == BI_BITFIELDS && (rm | gm | bm) != 0) {
        p[0] = scale_bits((v & rm) >> shift_of(rm), bits_of(rm));
        p[1] = scale_bits((v & gm) >> shift_of(gm), bits_of(gm));
        p[2] = scale_bits((v & bm) >> shift_of(bm), bits_of(bm));
      } else {
        p[2] = row[(size_t)x * 4 + 0]; /* GDI 是 B,G,R[,A] */
        p[1] = row[(size_t)x * 4 + 1];
        p[0] = row[(size_t)x * 4 + 2];
      }
      p[3] = am != 0 ? scale_bits((v & am) >> shift_of(am), bits_of(am)) : row[(size_t)x * 4 + 3];
    } else if (bpp == 24) {
      p[2] = row[(size_t)x * 3 + 0];
      p[1] = row[(size_t)x * 3 + 1];
      p[0] = row[(size_t)x * 3 + 2];
      p[3] = 0xff;
    } else if (bpp == 16) {
      uint16_t v = *(const uint16_t*)(row + (size_t)x * 2);
      p[0] = scale_bits((v & rm) >> shift_of(rm), bits_of(rm));
      p[1] = scale_bits((v & gm) >> shift_of(gm), bits_of(gm));
      p[2] = scale_bits((v & bm) >> shift_of(bm), bits_of(bm));
      p[3] = 0xff;
    } else {
      uint32_t idx;
      if (bpp == 8) {
        idx = row[x];
      } else if (bpp == 4) {
        idx = (x & 1) ? (row[x >> 1] & 0x0f) : (row[x >> 1] >> 4);
      } else {
        idx = (row[x >> 3] >> (7 - (x & 7))) & 1;
      }
      if (idx >= ncolors) idx = ncolors - 1; /* 调色板没这么多项：不夹就读到表外 */
      p[0] = palette_at(colors, idx, 0);
      p[1] = palette_at(colors, idx, 1);
      p[2] = palette_at(colors, idx, 2);
      p[3] = 0xff;
    }
  }
}

static bitmap_t* bitmap_from_dib(const uint8_t* mem, size_t n) {
  const BITMAPINFOHEADER* h;
  uint32_t hdr;
  int32_t w, hh, y;
  bool_t topdown;
  uint16_t bpp;
  uint32_t comp;
  size_t stride;
  const uint8_t* colors;
  const uint8_t* pixels;
  uint32_t rm = 0, gm = 0, bm = 0, am = 0;
  bitmap_t* b;
  uint8_t* dst;
  uint32_t ncolors = 0;
  size_t pixel_extra = 0;

  if (mem == NULL || n < sizeof(BITMAPINFOHEADER)) return NULL;
  h = (const BITMAPINFOHEADER*)mem;
  hdr = h->biSize;
  if (hdr < sizeof(BITMAPINFOHEADER) || hdr > n) return NULL;
  w = h->biWidth;
  hh = h->biHeight;
  topdown = hh < 0;
  if (hh < 0) hh = -hh;
  bpp = h->biBitCount;
  comp = h->biCompression;
  if (w <= 0 || hh <= 0 || w > 16384 || hh > 16384) return NULL;
  if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) {
    log_debug("piGui: 剪贴板图片位深 %u 不支持\n", bpp);
    return NULL;
  }
  if (comp != BI_RGB && comp != BI_BITFIELDS) {
    log_debug("piGui: 剪贴板图片压缩方式 %u 不支持\n", comp);
    return NULL;
  }

  stride = ((size_t)w * bpp + 31) / 32 * 4;
  colors = mem + hdr;
  ncolors = (bpp <= 8) ? (h->biClrUsed != 0 ? h->biClrUsed : (1u << bpp)) : 0;
  pixel_extra = 0;
  if (comp == BI_BITFIELDS && (bpp == 16 || bpp == 32)) {
    if (hdr >= 108 /* BITMAPV4/V5：RGBA 掩码就在头里偏移 40 处，不是头后面 */) {
      rm = *(const uint32_t*)(mem + 40);
      gm = *(const uint32_t*)(mem + 44);
      bm = *(const uint32_t*)(mem + 48);
      am = *(const uint32_t*)(mem + 52);
    } else {
      if ((size_t)hdr + 12 > n) return NULL;
      rm = *(const uint32_t*)(mem + hdr + 0);
      gm = *(const uint32_t*)(mem + hdr + 4);
      bm = *(const uint32_t*)(mem + hdr + 8);
      if (bpp == 32) am = 0xff000000u;
      /* BI_BITFIELDS（旧式 40 字节头）：掩码占头后 12 字节，像素得跳过它们 */
      pixel_extra = 12;
    }
  } else if (bpp == 16) {
    rm = 0x7C00u;
    gm = 0x03E0u; /* 以前写成 0x003E：绿色通道全毁 */
    bm = 0x001Fu;
  }
  pixels = colors + (bpp <= 8 ? (size_t)ncolors * 4 : 0) + pixel_extra;
  if ((size_t)(pixels - mem) + stride * (size_t)hh > n) {
    log_debug("piGui: 剪贴板图片数据不完整：要 %u 只有 %u\n", (uint32_t)(stride * (size_t)hh),
              (uint32_t)n);
    return NULL;
  }

  b = bitmap_create_ex(w, hh, 0, BITMAP_FMT_RGBA8888);
  return_value_if_fail(b != NULL, NULL);
  dst = bitmap_lock_buffer_for_write(b);
  if (dst == NULL) {
    bitmap_destroy(b);
    return NULL;
  }
  for (y = 0; y < hh; y++) {
    const uint8_t* row = pixels + (size_t)(topdown ? y : (hh - 1 - y)) * stride;
    dib_row(row, w, bpp, comp, colors, ncolors, rm, gm, bm, am, dst + (size_t)y * b->line_length);
  }

  /* GDI 位图的 alpha 全是 0（不是真透明）。全 0 就当不透明，否则截图存出来一片空白。
     真带透明的（CF_DIBV5）里面有非 0 alpha，走原值。 */
  if (bpp == 32) {
    bool_t any = FALSE;
    int32_t i, y2;
    for (y2 = 0; y2 < hh && !any; y2++) {
      const uint8_t* p = dst + (size_t)y2 * b->line_length;
      for (i = 0; i < w; i++) {
        if (p[i * 4 + 3] != 0) {
          any = TRUE;
          break;
        }
      }
    }
    if (!any) {
      for (y2 = 0; y2 < hh; y2++) {
        uint8_t* p = dst + (size_t)y2 * b->line_length;
        for (i = 0; i < w; i++) p[i * 4 + 3] = 0xff;
      }
    }
  }
  bitmap_unlock_buffer(b); /* 得排在上面改完 dst 之后：提前解锁后再写就是野指针 */
  return b;
}

static bitmap_t* bitmap_from_hbitmap(HBITMAP hbmp) {
  BITMAP bm;
  BITMAPINFO bi;
  HDC dc;
  size_t stride;
  size_t pix;
  uint8_t* buf = NULL;
  bitmap_t* out = NULL;
  if (hbmp == NULL) return NULL;
  if (GetObjectW(hbmp, sizeof(bm), &bm) == 0) return NULL;
  if (bm.bmWidth <= 0 || bm.bmHeight <= 0) return NULL;
  if (bm.bmWidth > 16384 || bm.bmHeight > 16384) {
    log_debug("piGui: 剪贴板图片太大 %dx%d，不接\n", bm.bmWidth, bm.bmHeight);
    return NULL;
  }
  /* GetDIBits 按 biBitCount=32 写：每像素 4 字节，行 4 字节对齐。以前按 1 字节/像素
     算只分了约 1/4，GetDIBits 必堆溢出。 */
  stride = ((size_t)bm.bmWidth * 4 + 3) / 4 * 4;
  pix = stride * (size_t)bm.bmHeight;
  buf = (uint8_t*)TKMEM_ALLOC(sizeof(BITMAPINFOHEADER) + pix);
  if (buf == NULL) return NULL;
  memset(&bi, 0, sizeof(bi)); /* 不零初始化：biSizeImage/biClrUsed 留着栈上垃圾 */
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = bm.bmWidth;
  bi.bmiHeader.biHeight = -bm.bmHeight; /* top-down */
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  bi.bmiHeader.biSizeImage = (DWORD)pix;
  /* bitmap_from_dib 读的是 buf 里的头：不拷进去 biSize=0 必失败 */
  memcpy(buf, &bi.bmiHeader, sizeof(BITMAPINFOHEADER));
  dc = GetDC(NULL);
  if (dc == NULL) {
    TKMEM_FREE(buf);
    log_debug("piGui: 剪贴板 HBITMAP 转 DIB：拿不到 DC\n");
    return NULL;
  }
  if (GetDIBits(dc, hbmp, 0, (UINT)bm.bmHeight, buf + sizeof(BITMAPINFOHEADER), &bi,
                DIB_RGB_COLORS) == 0) {
    ReleaseDC(NULL, dc);
    TKMEM_FREE(buf);
    log_debug("piGui: 剪贴板 HBITMAP 转 DIB 失败\n");
    return NULL;
  }
  ReleaseDC(NULL, dc);
  out = bitmap_from_dib(buf, sizeof(BITMAPINFOHEADER) + pix);
  TKMEM_FREE(buf);
  return out;
}

/* 存成 PNG 到指定目录（dst_dir 为空则落到 clip_temp_dir），返回路径（调用方 TKMEM_FREE） */
static char* save_paste_png_to(bitmap_t* b, const char* dst_dir) {
  SYSTEMTIME st;
  char name[64];
  char path[MAX_PATH * 2];
  const char* dir = (dst_dir != NULL && dst_dir[0] != '\0') ? dst_dir : clip_temp_dir();
  static int32_t seq = 0;
  if (b == NULL) return NULL;
  mkdirs_u8(dir);
  GetLocalTime(&st);
  tk_snprintf(name, sizeof(name), "paste-%04d%02d%02d-%02d%02d%02d-%02d.png", st.wYear, st.wMonth,
              st.wDay, st.wHour, st.wMinute, st.wSecond, (int)(++seq % 100));
  tk_snprintf(path, sizeof(path), "%s\\%s", dir, name);
  if (!bitmap_save_png(b, path)) {
    log_debug("piGui: 存 PNG 失败：%s\n", path);
    return NULL;
  }
  log_debug("piGui: 剪贴板里的图片存成 %s（%dx%d）\n", path, b->w, b->h);
  return xstrdup(path);
}

/* 把剪贴板粘贴的文件复制到会话附件目录（已在该目录或是文件夹则直接沿用原路径） */
static char* copy_paste_file_to(const char* src_path, const char* dst_dir) {
  wchar_t* w_src = NULL;
  wchar_t* w_dst = NULL;
  DWORD attr;
  const char* base;
  char* cand = NULL;
  char* src_parent = NULL;
  static int32_t fseq = 0;

  if (src_path == NULL || src_path[0] == '\0') return NULL;
  if (dst_dir == NULL || dst_dir[0] == '\0') return xstrdup(src_path);

  w_src = u8_to_w(src_path);
  if (w_src == NULL) return xstrdup(src_path);
  attr = GetFileAttributesW(w_src);
  if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    TKMEM_FREE(w_src);
    return xstrdup(src_path);
  }

  src_parent = path_parent(src_path);
  if (src_parent != NULL && ascii_ieq(src_parent, dst_dir)) {
    TKMEM_FREE(src_parent);
    TKMEM_FREE(w_src);
    return xstrdup(src_path);
  }
  TKMEM_FREE(src_parent);

  mkdirs_u8(dst_dir);
  base = dir_basename(src_path);
  if (base == NULL || base[0] == '\0') {
    TKMEM_FREE(w_src);
    return xstrdup(src_path);
  }

  cand = path_join(dst_dir, base);
  if (cand != NULL && win_file_exists(cand)) {
    SYSTEMTIME st;
    const char* dot = strrchr(base, '.');
    char ts[32];
    GetLocalTime(&st);
    tk_snprintf(ts, sizeof(ts), "%04d%02d%02d-%02d%02d%02d-%02d", st.wYear, st.wMonth, st.wDay,
                st.wHour, st.wMinute, st.wSecond, (int)(++fseq % 100));
    TKMEM_FREE(cand);
    if (dot != NULL && dot > base) {
      char* stem = xstrndup(base, (size_t)(dot - base));
      cand = xstrdupf("%s\\%s-%s%s", dst_dir, stem == NULL ? "file" : stem, ts, dot);
      TKMEM_FREE(stem);
    } else {
      cand = xstrdupf("%s\\%s-%s", dst_dir, base, ts);
    }
  }
  if (cand == NULL) {
    TKMEM_FREE(w_src);
    return xstrdup(src_path);
  }

  w_dst = u8_to_w(cand);
  if (w_dst != NULL && CopyFileW(w_src, w_dst, FALSE)) {
    log_debug("piGui: 粘贴文件已归档到会话目录 %s\n", cand);
    TKMEM_FREE(w_dst);
    TKMEM_FREE(w_src);
    return cand;
  }
  TKMEM_FREE(w_dst);
  TKMEM_FREE(w_src);
  TKMEM_FREE(cand);
  return xstrdup(src_path);
}

/* ------------------------------------------------------------ 剪贴板 */

static bool_t fmt_available(UINT fmt) {
  return IsClipboardFormatAvailable(fmt) ? TRUE : FALSE;
}

bool_t clip_has_attachment(void) {
  return fmt_available(CF_HDROP) || fmt_available(CF_DIB) || fmt_available(CF_DIBV5) ||
         fmt_available(CF_BITMAP);
}

static char** push(char** list, int32_t* n, int32_t* cap, char* item) {
  if (item == NULL) return list;
  if (*n >= *cap) {
    char** nl;
    int32_t ncap = *cap == 0 ? 8 : (*cap) * 2;
    /* 不能 p = TKMEM_REALLOC(p,...)：失败时旧表指针就丢了（整表泄漏）。
     * 也不能先改 *cap：扩容失败时 *cap 已被改大，下一次 push 会以为“还宽”
     * 而跳过扩容，直接写 list[(*n)++] → 堆溢出 / 空指针解引用。 */
    nl = (char**)TKMEM_REALLOC(list, sizeof(char*) * (size_t)ncap);
    if (nl == NULL) {
      TKMEM_FREE(item);
      return list; /* 旧表、旧 cap 原封不动：下次 push 重试扩容，进不去就只是少一条 */
    }
    list = nl;
    *cap = ncap;
  }
  list[(*n)++] = item;
  return list;
}

static int32_t grab_hdrop(char*** out, int32_t n, int32_t* cap, const char* dst_dir) {
  HDROP hd = (HDROP)GetClipboardData(CF_HDROP);
  UINT i, total;
  if (hd == NULL) return n;
  total = DragQueryFileW(hd, 0xFFFFFFFF, NULL, 0);
  for (i = 0; i < total; i++) {
    UINT len = DragQueryFileW(hd, i, NULL, 0);
    wchar_t* buf;
    if (len == 0) continue;
    buf = (wchar_t*)TKMEM_ALLOC(sizeof(wchar_t) * (size_t)(len + 1));
    if (buf == NULL) continue;
    if (DragQueryFileW(hd, i, buf, len + 1) != 0) {
      char* orig = w_to_u8(buf);
      char* final_p = (dst_dir != NULL && dst_dir[0] != '\0') ? copy_paste_file_to(orig, dst_dir) : orig;
      if (final_p != orig) TKMEM_FREE(orig);
      *out = push(*out, &n, cap, final_p);
    }
    TKMEM_FREE(buf);
  }
  return n;
}

static int32_t grab_image(char*** out, int32_t n, int32_t* cap, const char* dst_dir) {
  HANDLE h;
  bitmap_t* b = NULL;
  char* path;
  h = GetClipboardData(CF_DIBV5);
  if (h != NULL) {
    uint8_t* mem = (uint8_t*)GlobalLock(h);
    if (mem != NULL) { /* 锁不住就别拿 GlobalUnlock 去碰一个没锁上的句柄 */
      b = bitmap_from_dib(mem, (size_t)GlobalSize(h));
      GlobalUnlock(h);
    }
  }
  if (b == NULL) {
    h = GetClipboardData(CF_DIB);
    if (h != NULL) {
      uint8_t* mem = (uint8_t*)GlobalLock(h);
      if (mem != NULL) {
        b = bitmap_from_dib(mem, (size_t)GlobalSize(h));
        GlobalUnlock(h);
      }
    }
  }
  if (b == NULL && fmt_available(CF_BITMAP)) {
    b = bitmap_from_hbitmap((HBITMAP)GetClipboardData(CF_BITMAP));
  }
  if (b == NULL) return n;
  path = save_paste_png_to(b, dst_dir);
  bitmap_destroy(b);
  if (path == NULL) return n;
  *out = push(*out, &n, cap, path);
  return n;
}

int32_t clip_paste_to(const char* dst_dir, char*** out) {
  char** list = NULL;
  int32_t n = 0;
  int32_t cap = 0;
  if (out != NULL) *out = NULL;
  if (!OpenClipboard(NULL)) {
    log_debug("piGui: 打不开剪贴板\n");
    return 0;
  }
  if (fmt_available(CF_HDROP)) n = grab_hdrop(&list, n, &cap, dst_dir);
  if (n == 0) n = grab_image(&list, n, &cap, dst_dir);
  CloseClipboard();
  if (out == NULL) {
    int32_t i;
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
    return n;
  }
  *out = list;
  return n;
}

int32_t clip_paste(char*** out) {
  return clip_paste_to(NULL, out);
}

/* ------------------------------------------------------------ 文件选择框 */

int32_t clip_pick(const char* init_dir, char*** out) {
  /* 64KB 缓冲够放几千个文件名 */
  static wchar_t buf[16384];
  OPENFILENAMEW ofn;
  wchar_t dir[MAX_PATH * 2] = L"";
  wchar_t* w;
  const wchar_t* p;
  const wchar_t* first_end;
  char** list = NULL;
  int32_t n = 0, cap = 0;
  if (out != NULL) *out = NULL;
  buf[0] = L'\0';
  if (init_dir != NULL) {
    w = u8_to_w(init_dir);
    if (w != NULL) {
      wcsncpy(dir, w, MAX_PATH * 2 - 1);
      dir[MAX_PATH * 2 - 1] = L'\0';
      TKMEM_FREE(w);
    }
  }
  memset(&ofn, 0, sizeof(ofn));
  ofn.lStructSize = sizeof(ofn);
  ofn.lpstrFilter = L"所有文件\0*.*\0";
  ofn.lpstrFile = buf;
  ofn.nMaxFile = (DWORD)(sizeof(buf) / sizeof(buf[0]));
  ofn.lpstrInitialDir = dir[0] != L'\0' ? dir : NULL;
  ofn.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
  if (!GetOpenFileNameW(&ofn)) return 0;

  /* 多选时格式是 "目录\0文件1\0文件2\0\0"；单选时是 "目录\文件\0\0" */
  first_end = buf + wcslen(buf);
  if (first_end + 1 >= buf + (sizeof(buf) / sizeof(buf[0]))) {
    /* 缓冲几乎填满（没地方放第二个 \0）：只能当单选处理 */
    list = push(list, &n, &cap, w_to_u8(buf));
  } else if (first_end[1] == L'\0') {
    list = push(list, &n, &cap, w_to_u8(buf));
  } else {
    p = first_end + 1;
    while (*p != L'\0') {
      size_t dn = wcslen(buf);
      size_t fn = wcslen(p);
      size_t sep = (dn > 0 && buf[dn - 1] == L'\\') ? 0 : 1; /* 根目录本身就带尾斜杠：别再叠一个 */
      wchar_t* full = (wchar_t*)TKMEM_ALLOC(sizeof(wchar_t) * (dn + fn + sep + 2));
      if (full != NULL) {
        memcpy(full, buf, sizeof(wchar_t) * dn);
        if (sep) full[dn] = L'\\';
        memcpy(full + dn + sep, p, sizeof(wchar_t) * (fn + 1));
        list = push(list, &n, &cap, w_to_u8(full));
        TKMEM_FREE(full);
      }
      p += fn + 1;
    }
  }
  if (out != NULL) {
    *out = list;
  } else {
    int32_t i;
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]); /* 没人接盘就得自己收：别泄 */
    TKMEM_FREE(list);
  }
  return n;
}

/* ------------------------------------------------------------ 写纯文本 */

bool_t clip_set_text_utf8(const char* utf8) {
  wchar_t* w;
  size_t wbytes;
  HGLOBAL h = NULL;
  void* p = NULL;
  if (utf8 == NULL) return FALSE;
  w = u8_to_w(utf8); /* 带结尾 \0：别的程序读 CF_UNICODETEXT 时按 \0 截断 */
  if (w == NULL) return FALSE;
  wbytes = (wcslen(w) + 1) * sizeof(wchar_t);
  if (!OpenClipboard(NULL)) {
    log_debug("piGui: 写剪贴板：打不开（正被别的进程占着？）\n");
    TKMEM_FREE(w);
    return FALSE;
  }
  if (EmptyClipboard() == 0) {
    log_debug("piGui: 写剪贴板：清空失败（没窗口焦点？）\n");
    CloseClipboard();
    TKMEM_FREE(w);
    return FALSE;
  }
  /* 必须是 GMEM_MOVEABLE：SetClipboardData 之后这块归系统所有，自己不能再动。 */
  h = GlobalAlloc(GMEM_MOVEABLE, wbytes);
  if (h == NULL) {
    CloseClipboard();
    TKMEM_FREE(w);
    return FALSE;
  }
  p = GlobalLock(h);
  if (p == NULL) {
    GlobalFree(h);
    CloseClipboard();
    TKMEM_FREE(w);
    return FALSE;
  }
  memcpy(p, w, wbytes);
  GlobalUnlock(h);
  TKMEM_FREE(w);
  if (SetClipboardData(CF_UNICODETEXT, h) == NULL) {
    /* 失败才自己收；成功之后句柄归系统，GlobalFree 就是踩别人内存。 */
    GlobalFree(h);
    CloseClipboard();
    log_debug("piGui: 写剪贴板：SetClipboardData 失败 err=%u\n", (unsigned)GetLastError());
    return FALSE;
  }
  CloseClipboard();
  return TRUE;
}

#else /*_WIN32*/

#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>

const char* clip_temp_dir(void) {
  static char s_dir[512];
  if (s_dir[0] == '\0') {
    const char* env = getenv("PIGUI_PASTE_DIR");
    if (env != NULL && env[0] != '\0') {
      tk_snprintf(s_dir, sizeof(s_dir), "%s", env);
    } else {
      const char* tmp = getenv("TMPDIR");
      if (tmp == NULL || tmp[0] == '\0') tmp = "/tmp";
      tk_snprintf(s_dir, sizeof(s_dir), "%s/piGui", tmp);
    }
    mkdir(s_dir, 0700);
  }
  return s_dir;
}

void clip_clean_temp(int32_t n) {
  (void)n;
}

static bool_t clip_run_capture(const char* exe, char* const argv[], sb_t* out);

/* ---------------- 非 Windows 的剪贴板：取文件 / 图片 ----------------
 * AWTK 在 SDL 上的剪贴板只有纯文本。Linux 下文件（文件管理器里复制）和图片（截图）
 * 得从系统剪贴板读：优先 wl-paste（Wayland），退而用 xclip（X11）。
 *   text/uri-list -> file:///path 列表（文件管理器复制的文件）
 *   image/png 等  -> 截图/复制的图片，落成文件再当附件
 * 没有这些工具/剪贴板里没附件就返回 0，照旧按普通文本粘贴。 */
static bool_t clip_buf_has(const sb_t* buf, const char* tok) {
  size_t tl;
  size_t i;
  if (buf == NULL || buf->p == NULL || buf->len == 0 || tok == NULL) return FALSE;
  tl = strlen(tok);
  if (tl == 0 || buf->len < tl) return FALSE;
  for (i = 0; i + tl <= buf->len; i++) {
    if (memcmp(buf->p + i, tok, tl) == 0) return TRUE;
  }
  return FALSE;
}

static char* clip_linux_cmd(const char* name, const char* const* args, sb_t* out) {
  char* exe = os_find_in_path(name);
  if (exe == NULL) return NULL;
  {
    char* argv[12];
    int k = 0;
    int i = 0;
    argv[k++] = exe;
    while (args != NULL && args[i] != NULL && k < 11) argv[k++] = (char*)args[i++];
    argv[k] = NULL;
    if (!clip_run_capture(exe, argv, out)) {
      TKMEM_FREE(exe);
      return NULL;
    }
  }
  return exe;
}

/* 列出剪贴板里有哪些 MIME 类型（wl-paste --list-types 或 xclip TARGETS） */
static bool_t clip_linux_types(sb_t* out) {
  bool_t ok = FALSE;
  if (getenv("WAYLAND_DISPLAY") != NULL) {
    static const char* const args[] = {"--list-types", NULL};
    char* exe = clip_linux_cmd("wl-paste", args, out);
    if (exe != NULL) {
      ok = out->len > 0 ? TRUE : FALSE;
      TKMEM_FREE(exe);
    }
  }
  if (!ok) {
    static const char* const args[] = {"-selection", "clipboard", "-t", "TARGETS", "-o", NULL};
    char* exe = clip_linux_cmd("xclip", args, out);
    if (exe != NULL) {
      ok = out->len > 0 ? TRUE : FALSE;
      TKMEM_FREE(exe);
    }
  }
  return ok;
}

/* 按指定 MIME 取剪贴板内容（二进制安全，放进 out.len/out.p） */
static bool_t clip_linux_get(const char* mime, sb_t* out) {
  sb_t types;
  bool_t ok = FALSE;
  sb_init(&types);
  if (!clip_linux_types(&types)) {
    sb_free(&types);
    return FALSE;
  }
  if (!clip_buf_has(&types, mime)) {
    sb_free(&types);
    return FALSE;
  }
  sb_free(&types);
  if (getenv("WAYLAND_DISPLAY") != NULL) {
    const char* args[4];
    args[0] = "--type";
    args[1] = mime;
    args[2] = "--no-newline";
    args[3] = NULL;
    {
      char* exe = clip_linux_cmd("wl-paste", args, out);
      if (exe != NULL) {
        ok = out->len > 0 ? TRUE : FALSE;
        TKMEM_FREE(exe);
      }
    }
  }
  if (!ok) {
    const char* args[6];
    args[0] = "-selection";
    args[1] = "clipboard";
    args[2] = "-t";
    args[3] = mime;
    args[4] = "-o";
    args[5] = NULL;
    {
      char* exe = clip_linux_cmd("xclip", args, out);
      if (exe != NULL) {
        ok = out->len > 0 ? TRUE : FALSE;
        TKMEM_FREE(exe);
      }
    }
  }
  return ok;
}

static int clip_hex_val(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* file:///home/a%20b.png -> /home/a b.png */
static char* clip_uri_to_path(const char* uri) {
  const char* p;
  sb_t out;
  if (uri == NULL || strncmp(uri, "file://", 7) != 0) return NULL;
  p = uri + 7;
  if (strncmp(p, "localhost/", 10) == 0) {
    p += 9;
  } else if (*p != '/') {
    const char* slash = strchr(p, '/');
    if (slash == NULL) return NULL;
    p = slash;
  }
  sb_init(&out);
  while (*p != '\0') {
    int h1, h2;
    if (*p == '%' && (h1 = clip_hex_val((unsigned char)p[1])) >= 0 &&
        (h2 = clip_hex_val((unsigned char)p[2])) >= 0) {
      sb_append_char(&out, (char)((h1 << 4) | h2));
      p += 3;
    } else {
      sb_append_char(&out, *p);
      p++;
    }
  }
  {
    char* path = out.p == NULL ? NULL : xstrdup(out.p);
    sb_free(&out);
    return path;
  }
}

static bool_t clip_linux_is_regular(const char* path) {
  struct stat st;
  if (path == NULL || path[0] == '\0') return FALSE;
  return stat(path, &st) == 0 && S_ISREG(st.st_mode) ? TRUE : FALSE;
}

static bool_t clip_linux_is_dir(const char* path) {
  struct stat st;
  if (path == NULL || path[0] == '\0') return FALSE;
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode) ? TRUE : FALSE;
}

/* 把剪贴板里的文件复制到会话附件目录（已经在里面就不动；重名就加时间戳） */
static char* clip_linux_archive_file(const char* src, const char* dst_dir) {
  char* parent;
  char* cand;
  const char* base;
  size_t len = 0;
  char* data;
  if (src == NULL || src[0] == '\0') return NULL;
  if (dst_dir == NULL || dst_dir[0] == '\0') return xstrdup(src);
  if (!clip_linux_is_regular(src)) return xstrdup(src);
  parent = path_parent(src);
  if (parent != NULL && strcmp(parent, dst_dir) == 0) {
    TKMEM_FREE(parent);
    return xstrdup(src);
  }
  TKMEM_FREE(parent);
  path_ensure_dir(dst_dir);
  base = dir_basename(src);
  if (base == NULL || base[0] == '\0') return xstrdup(src);
  cand = path_join(dst_dir, base);
  if (cand != NULL && os_file_exists(cand)) {
    static int32_t seq = 0;
    time_t t = time(NULL);
    struct tm tmv;
    char ts[32];
    const char* dot = strrchr(base, '.');
    tmv = *localtime(&t);
    tk_snprintf(ts, sizeof(ts), "%04d%02d%02d-%02d%02d%02d-%02d", tmv.tm_year + 1900, tmv.tm_mon + 1,
                tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, (int)(++seq % 100));
    TKMEM_FREE(cand);
    if (dot != NULL && dot > base) {
      char* stem = xstrndup(base, (size_t)(dot - base));
      cand = xstrdupf("%s/%s-%s%s", dst_dir, stem == NULL ? "file" : stem, ts, dot);
      TKMEM_FREE(stem);
    } else {
      cand = xstrdupf("%s/%s-%s", dst_dir, base, ts);
    }
  }
  if (cand == NULL) return xstrdup(src);
  data = read_file_all(src, &len);
  if (data != NULL && write_file_all(cand, data, len)) {
    TKMEM_FREE(data);
    log_debug("piGui: 粘贴文件已归档到会话目录 %s\n", cand);
    return cand;
  }
  TKMEM_FREE(data);
  TKMEM_FREE(cand);
  return xstrdup(src);
}

static char** clip_linux_push(char** list, int32_t* n, int32_t* cap, char* item) {
  if (item == NULL) return list;
  if (*n >= *cap) {
    int32_t ncap = *cap == 0 ? 8 : (*cap) * 2;
    char** nl = (char**)TKMEM_REALLOC(list, sizeof(char*) * (size_t)ncap);
    if (nl == NULL) {
      TKMEM_FREE(item);
      return list;
    }
    list = nl;
    *cap = ncap;
  }
  list[(*n)++] = item;
  return list;
}

bool_t clip_has_attachment(void) {
  sb_t types;
  bool_t ret = FALSE;
  sb_init(&types);
  if (clip_linux_types(&types)) {
    ret = clip_buf_has(&types, "text/uri-list") || clip_buf_has(&types, "image/png") ||
          clip_buf_has(&types, "image/jpeg") || clip_buf_has(&types, "image/bmp") ||
          clip_buf_has(&types, "image/gif");
  }
  sb_free(&types);
  return ret;
}

int32_t clip_paste_to(const char* dst_dir, char*** out) {
  char** list = NULL;
  int32_t n = 0;
  int32_t cap = 0;
  const char* dir = (dst_dir != NULL && dst_dir[0] != '\0') ? dst_dir : clip_temp_dir();
  sb_t buf;
  if (out != NULL) *out = NULL;
  sb_init(&buf);
  path_ensure_dir(dir);

  /* 1) 文件管理器里复制的文件：text/uri-list */
  if (clip_linux_get("text/uri-list", &buf)) {
    const char* p = buf.p;
    const size_t len = buf.len;
    size_t i = 0;
    while (i < len) {
      size_t start = i;
      while (i < len && p[i] != '\n' && p[i] != '\r' && p[i] != '\0') i++;
      if (i > start) {
        char* uri = xstrndup(p + start, i - start);
        if (uri != NULL) {
          char* path = clip_uri_to_path(uri);
          TKMEM_FREE(uri);
          if (path != NULL) {
            char* archived = clip_linux_archive_file(path, dir);
            TKMEM_FREE(path);
            if (archived != NULL) list = clip_linux_push(list, &n, &cap, archived);
          }
        }
      }
      while (i < len && (p[i] == '\n' || p[i] == '\r' || p[i] == '\0')) i++;
    }
    sb_clear(&buf);
  }

  /* 2) 剪贴板里是图片（截图/复制的图）：落成文件 */
  if (n == 0) {
    static const struct {
      const char* mime;
      const char* ext;
    } imgs[] = {{"image/png", ".png"},
                {"image/jpeg", ".jpg"},
                {"image/bmp", ".bmp"},
                {"image/gif", ".gif"},
                {NULL, NULL}};
    int32_t k;
    for (k = 0; imgs[k].mime != NULL && n == 0; k++) {
      if (clip_linux_get(imgs[k].mime, &buf)) {
        static int32_t seq = 0;
        time_t t = time(NULL);
        struct tm tmv = *localtime(&t);
        char name[96];
        char* path;
        tk_snprintf(name, sizeof(name), "paste-%04d%02d%02d-%02d%02d%02d-%02d%s",
                    tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min,
                    tmv.tm_sec, (int)(++seq % 100), imgs[k].ext);
        path = path_join(dir, name);
        if (path != NULL) {
          if (write_file_all(path, buf.p, buf.len)) {
            log_debug("piGui: 剪贴板里的图片存成 %s（%u 字节）\n", path, (unsigned)buf.len);
            list = clip_linux_push(list, &n, &cap, path);
          } else {
            TKMEM_FREE(path);
          }
        }
        sb_clear(&buf);
      }
    }
  }

  sb_free(&buf);
  if (out != NULL) {
    *out = list;
  } else {
    int32_t i;
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
  }
  return n;
}

int32_t clip_paste(char*** out) {
  return clip_paste_to(NULL, out);
}

#define CLIP_CAPTURE_TIMEOUT_MS 3000

static bool_t clip_run_capture(const char* exe, char* const argv[], sb_t* out) {
  int fd[2];
  pid_t pid;
  int st = 0;
  bool_t exited = FALSE;
  bool_t eof = FALSE;
  bool_t timed_out = FALSE;
  int64_t t0 = 0;
  char buf[1024];
  void (*p_sdl_pump)(void) = NULL;
  if (exe == NULL || argv == NULL || out == NULL) return FALSE;
  if (pipe(fd) != 0) return FALSE;
  pid = fork();
  if (pid < 0) {
    close(fd[0]);
    close(fd[1]);
    return FALSE;
  }
  if (pid == 0) {
    int devnull = open("/dev/null", O_WRONLY);
    close(fd[0]);
    dup2(fd[1], STDOUT_FILENO);
    close(fd[1]);
    if (devnull >= 0) {
      dup2(devnull, STDERR_FILENO);
      close(devnull);
    }
    execv(exe, argv);
    _exit(127);
  }
  close(fd[1]);
  fcntl(fd[0], F_SETFL, fcntl(fd[0], F_GETFL, 0) | O_NONBLOCK);
  p_sdl_pump = (void (*)(void))dlsym(RTLD_DEFAULT, "SDL_PumpEvents");
  t0 = now_ms();
  while (!eof || !exited) {
    /* 辅助工具（wl-paste/xclip）异常卡住时不能把粘贴无限期挂起：超时直接杀掉子进程 */
    if (now_ms() - t0 > CLIP_CAPTURE_TIMEOUT_MS) {
      timed_out = TRUE;
      break;
    }
    if (p_sdl_pump != NULL) p_sdl_pump();
    if (!eof) {
      struct pollfd pfd;
      pfd.fd = fd[0];
      pfd.events = POLLIN | POLLHUP;
      pfd.revents = 0;
      if (poll(&pfd, 1, 30) > 0) {
        for (;;) {
          ssize_t n = read(fd[0], buf, sizeof(buf));
          if (n > 0) {
            sb_append_n(out, buf, (size_t)n);
          } else if (n == 0) {
            eof = TRUE;
            break;
          } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            eof = TRUE;
            break;
          }
        }
      }
    } else {
      struct pollfd dummy;
      dummy.fd = -1;
      dummy.events = 0;
      poll(&dummy, 0, 30);
    }
    if (!exited) {
      pid_t r = waitpid(pid, &st, WNOHANG);
      if (r == pid || (r < 0 && errno != EINTR)) exited = TRUE;
    }
  }
  close(fd[0]);
  if (timed_out) {
    if (!exited) {
      kill(pid, SIGKILL);
      waitpid(pid, &st, 0);
    }
    sb_clear(out);
    log_debug("piGui: 剪贴板助手超时（%s），已放弃\n", exe);
    return FALSE;
  }
  return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? TRUE : FALSE;
}

int32_t clip_pick(const char* init_dir, char*** out) {
  /* 通过独立子进程调 zenity / kdialog（macOS 用 osascript），完全隔离进程地址空间，
     彻底避免与 AWTK 内置 HarfBuzz 撞库。 */
  sb_t buf;
  bool_t ok = FALSE;
  char** list = NULL;
  int32_t n = 0, cap = 0;
  if (out != NULL) *out = NULL;
  sb_init(&buf);
#ifdef __APPLE__
  {
    char* osa = os_find_in_path("osascript");
    if (osa != NULL) {
      char* argv[] = {osa, (char*)"-e", (char*)"POSIX path of (choose file)", NULL};
      ok = clip_run_capture(osa, argv, &buf);
      TKMEM_FREE(osa);
    }
  }
#else
  {
    char* zen = os_find_in_path("zenity");
    if (zen != NULL) {
      char* fn_arg = NULL;
      char* argv[9];
      int k = 0;
      argv[k++] = zen;
      argv[k++] = (char*)"--file-selection";
      argv[k++] = (char*)"--multiple";
      argv[k++] = (char*)"--separator=\n";
      if (init_dir != NULL && init_dir[0] != '\0') {
        size_t len = strlen(init_dir);
        fn_arg = xstrdupf("--filename=%s%s", init_dir,
                          (len > 0 && init_dir[len - 1] == '/') ? "" : "/");
        if (fn_arg != NULL) argv[k++] = fn_arg;
      }
      argv[k] = NULL;
      ok = clip_run_capture(zen, argv, &buf);
      TKMEM_FREE(fn_arg);
      TKMEM_FREE(zen);
    } else {
      char* kd = os_find_in_path("kdialog");
      if (kd != NULL) {
        char* start = (init_dir != NULL && init_dir[0] != '\0') ? xstrdup(init_dir)
                                                                 : user_profile_dir();
        char* argv[] = {kd, (char*)"--getopenfilename", start != NULL ? start : (char*)".",
                        (char*)"--multiple", (char*)"--separate-output", NULL};
        ok = clip_run_capture(kd, argv, &buf);
        TKMEM_FREE(start);
        TKMEM_FREE(kd);
      } else {
        log_warn("piGui: 未找到 zenity 或 kdialog，无法弹出选文件框（可安装 zenity）\n");
      }
    }
  }
#endif
  if (ok && buf.len > 0) {
    const char* p = sb_str(&buf);
    while (*p != '\0') {
      const char* nl = strchr(p, '\n');
      size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
      while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n')) len--;
      if (len > 0) {
        char* item = xstrndup(p, len);
        if (item != NULL) {
          if (n >= cap) {
            int32_t ncap = cap == 0 ? 8 : cap * 2;
            char** nl_arr = (char**)TKMEM_REALLOC(list, sizeof(char*) * (size_t)ncap);
            if (nl_arr != NULL) {
              list = nl_arr;
              cap = ncap;
            } else {
              TKMEM_FREE(item);
              item = NULL;
            }
          }
          if (item != NULL) list[n++] = item;
        }
      }
      if (nl == NULL) break;
      p = nl + 1;
    }
  }
  sb_free(&buf);
  if (out != NULL) {
    *out = list;
  } else {
    int32_t i;
    for (i = 0; i < n; i++) TKMEM_FREE(list[i]);
    TKMEM_FREE(list);
  }
  return n;
}

bool_t clip_set_text_utf8(const char* utf8) {
  /* 非 Windows：走 AWTK 自己的剪切板（SDL 后端 -> X11 CLIPBOARD 选区）。
     这个版本的 AWTK 没有 clip_board_set_text，只有 set_data(type, data, size)。 */
  clip_board_t* cb = clip_board();
  if (cb == NULL || utf8 == NULL) return FALSE;
  if (clip_board_set_data(cb, CLIP_BOARD_DATA_TYPE_TEXT, utf8, (uint32_t)strlen(utf8)) != RET_OK) {
    return FALSE;
  }
  return TRUE;
}

#endif /*_WIN32*/
