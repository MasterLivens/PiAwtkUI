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
    /* 宽字符版 env_get：getenv 是 ANSI，中文用户名下 TEMP 路径会损坏 */
    char* env = env_get("PIGUI_PASTE_DIR");
    char* t = NULL;
    if (env != NULL && env[0] != '\0') {
      tk_strncpy(dir, env, sizeof(dir) - 1);
      TKMEM_FREE(env);
    } else {
      TKMEM_FREE(env);
      t = env_get("TEMP");
      if (t == NULL || t[0] == '\0') {
        TKMEM_FREE(t);
        t = env_get("TMP");
      }
      if (t == NULL || t[0] == '\0') {
        TKMEM_FREE(t);
        tk_snprintf(dir, sizeof(dir), ".\\piGui");
      } else {
        tk_snprintf(dir, sizeof(dir), "%s\\piGui", t);
        TKMEM_FREE(t);
      }
    }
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

/* 调色板边界：idx 超出 colors 实际字节数时返回 0，避免越界读。
 * colors 为 NULL 时（biClrUsed==0 的低色深 DIB 本该带表，缺表就当黑）。 */
static uint8_t palette_safe(const uint8_t* colors, size_t colors_bytes, uint32_t idx,
                            int32_t which) {
  if (colors == NULL || (size_t)idx * 4 + 4 > colors_bytes) return 0;
  return palette_at(colors, idx, which);
}

/* 把一行像素转成 RGBA8888（行序由调用方决定上下） */
static void dib_row(const uint8_t* row, int32_t w, uint16_t bpp, uint32_t comp,
                    const uint8_t* colors, size_t colors_bytes, uint32_t rm, uint32_t gm,
                    uint32_t bm, uint32_t am, uint8_t* dst) {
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
      p[0] = palette_safe(colors, colors_bytes, idx, 0);
      p[1] = palette_safe(colors, colors_bytes, idx, 1);
      p[2] = palette_safe(colors, colors_bytes, idx, 2);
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
  size_t dib_row_colors_bytes = 0;
  bitmap_t* b;
  uint8_t* dst;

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
  if (comp == BI_BITFIELDS && (bpp == 16 || bpp == 32)) {
    if (hdr >= 108) {
      /* BITMAPV4/V5：掩码在头内偏移 40（biMaskField），调色板紧跟在头之后 */
      if ((size_t)hdr > n || (size_t)40 + 12 > n) return NULL;
      rm = *(const uint32_t*)(mem + 40 + 0);
      gm = *(const uint32_t*)(mem + 40 + 4);
      bm = *(const uint32_t*)(mem + 40 + 8);
      if (bpp == 32) am = *(const uint32_t*)(mem + 40 + 12);
    } else {
      /* BITMAPINFOHEADER：掩码紧跟在头之后，像素要再跳过这 12 字节 */
      if ((size_t)hdr + 12 > n) return NULL;
      rm = *(const uint32_t*)(mem + hdr + 0);
      gm = *(const uint32_t*)(mem + hdr + 4);
      bm = *(const uint32_t*)(mem + hdr + 8);
      if (bpp == 32) am = 0xff000000u;
      colors += 12;
    }
  } else if (bpp == 16) {
    rm = 0x7C00u;
    gm = 0x03E0u;
    bm = 0x001Fu;
  }
  {
    size_t pal_entries = bpp <= 8 ? (size_t)(h->biClrUsed != 0 ? h->biClrUsed : (1u << bpp)) : 0;
    size_t pal_bytes = pal_entries * 4;
    size_t pal_off = (size_t)(colors - mem);
    if (pal_off > n || pal_bytes > n - pal_off) return NULL;
    pixels = colors + pal_bytes;
    if (bpp <= 8) {
      /* 调色板字节数要传给 dib_row 做 idx 边界检查；用局部变量传递 */
      dib_row_colors_bytes = pal_bytes;
    }
  }
  if ((size_t)(pixels - mem) + stride * (size_t)hh > n ||
      stride * (size_t)hh / (size_t)hh != stride) {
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
    dib_row(row, w, bpp, comp, colors, dib_row_colors_bytes, rm, gm, bm, am,
            dst + (size_t)y * b->line_length);
  }

  /* GDI 位图的 alpha 全是 0（不是真透明）。全 0 就当不透明，否则截图存出来一片空白。
     真带透明的（CF_DIBV5）里面有非 0 alpha，走原值。必须在 unlock 之前改。 */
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
  bitmap_unlock_buffer(b);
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
  if (bm.bmWidth <= 0 || bm.bmHeight <= 0 || bm.bmWidth > 16384 || bm.bmHeight > 16384)
    return NULL;
  /* 32bpp：GetDIBits 每像素写 4 字节，行宽 = bmWidth * 4（以前按 1 字节/像素
   * 算，只分了约 1/4 的空间，必然堆溢出）。 */
  stride = (size_t)bm.bmWidth * 4;
  pix = stride * (size_t)bm.bmHeight;
  buf = (uint8_t*)TKMEM_ALLOC(sizeof(BITMAPINFOHEADER) + pix);
  if (buf == NULL) return NULL;
  memset(&bi, 0, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = bm.bmWidth;
  bi.bmiHeader.biHeight = -bm.bmHeight; /* top-down */
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  dc = GetDC(NULL);
  if (dc == NULL) {
    TKMEM_FREE(buf);
    return NULL;
  }
  /* buf 头就是 BITMAPINFOHEADER：把 bi 拷进去，bitmap_from_dib 才能读到 biSize */
  memcpy(buf, &(bi.bmiHeader), sizeof(BITMAPINFOHEADER));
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

/* 存成临时 PNG，返回路径（调用方 TKMEM_FREE） */
static char* save_paste_png(bitmap_t* b) {
  SYSTEMTIME st;
  char name[64];
  char path[MAX_PATH * 2];
  static int32_t seq = 0;
  if (b == NULL) return NULL;
  GetLocalTime(&st);
  tk_snprintf(name, sizeof(name), "paste-%04d%02d%02d-%02d%02d%02d-%02d.png", st.wYear, st.wMonth,
              st.wDay, st.wHour, st.wMinute, st.wSecond, (int)(++seq % 100));
  tk_snprintf(path, sizeof(path), "%s\\%s", clip_temp_dir(), name);
  if (!bitmap_save_png(b, path)) {
    log_debug("piGui: 存 PNG 失败：%s\n", path);
    return NULL;
  }
  log_debug("piGui: 剪贴板里的图片存成 %s（%dx%d）\n", path, b->w, b->h);
  return xstrdup(path);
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
    *cap = *cap == 0 ? 8 : (*cap) * 2;
    list = (char**)TKMEM_REALLOC(list, sizeof(char*) * (size_t)(*cap));
    if (list == NULL) {
      TKMEM_FREE(item);
      return NULL;
    }
  }
  list[(*n)++] = item;
  return list;
}

static int32_t grab_hdrop(char*** out, int32_t n, int32_t* cap) {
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
      *out = push(*out, &n, cap, w_to_u8(buf));
    }
    TKMEM_FREE(buf);
  }
  return n;
}

static int32_t grab_image(char*** out, int32_t n, int32_t* cap) {
  HANDLE h;
  bitmap_t* b = NULL;
  char* path;
  h = GetClipboardData(CF_DIBV5);
  if (h != NULL) {
    uint8_t* mem = (uint8_t*)GlobalLock(h);
    if (mem != NULL) {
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
  path = save_paste_png(b);
  bitmap_destroy(b);
  if (path == NULL) return n;
  *out = push(*out, &n, cap, path);
  return n;
}

int32_t clip_paste(char*** out) {
  char** list = NULL;
  int32_t n = 0;
  int32_t cap = 0;
  if (out != NULL) *out = NULL;
  if (!OpenClipboard(NULL)) {
    log_debug("piGui: 打不开剪贴板\n");
    return 0;
  }
  if (fmt_available(CF_HDROP)) n = grab_hdrop(&list, n, &cap);
  if (n == 0) n = grab_image(&list, n, &cap);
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
  if (first_end[1] == L'\0') {
    char* s = w_to_u8(buf);
    if (s != NULL) list = push(list, &n, &cap, s);
    else if (out != NULL) *out = NULL;
  } else {
    p = first_end + 1;
    while (*p != L'\0') {
      size_t dn = wcslen(buf);
      size_t fn = wcslen(p);
      wchar_t* full = (wchar_t*)TKMEM_ALLOC(sizeof(wchar_t) * (dn + fn + 2));
      if (full != NULL) {
        size_t sep = (dn > 0 && buf[dn - 1] == L'\\') ? 0 : 1; /* 根目录 C:\ 不再加第二个 */
        memcpy(full, buf, sizeof(wchar_t) * dn);
        if (sep) full[dn] = L'\\';
        memcpy(full + dn + sep, p, sizeof(wchar_t) * (fn + 1));
        list = push(list, &n, &cap, w_to_u8(full));
        TKMEM_FREE(full);
      }
      p += fn + 1;
    }
  }
  if (out != NULL) *out = list;
  return n;
}

#endif /*_WIN32*/
