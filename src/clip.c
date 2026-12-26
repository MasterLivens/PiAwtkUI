/**
 * File: clip.c
 * Brief: 剪贴板附件与文件选择的薄封装（平台实现已迁入 awtk：clip_board / platform_pick_files）。
 */
#include "clip.h"
#include "util.h"

#include <string.h>

static void clip_now_parts(int* y, int* mo, int* d, int* hh, int* mi, int* ss) {
  int32_t yy = 0, mm = 0, dd = 0, h = 0, m = 0, s = 0;
  platform_get_time_parts((int64_t)(platform_get_epoch_ms() / 1000), TRUE, &yy, &mm, &dd, &h, &m, &s);
  *y = yy;
  *mo = mm;
  *d = dd;
  *hh = h;
  *mi = m;
  *ss = s;
}

const char* clip_temp_dir(void) {
  static char dir[MAX_PATH * 2] = {0};
  if (dir[0] != '\0') return dir;
  {
    char* env = platform_get_env("PIGUI_PASTE_DIR");
    if (env != NULL && env[0] != '\0') {
      tk_strncpy(dir, env, sizeof(dir) - 1);
      TKMEM_FREE(env);
    } else {
      char* t = platform_get_temp_dir();
      const char* base = (t != NULL && t[0] != '\0') ? t : ".";
      tk_snprintf(dir, sizeof(dir), "%s/piGui", base);
      TKMEM_FREE(t);
    }
    path_ensure_dir(dir);
  }
  return dir;
}

void clip_clean_temp(int32_t n) {
  fs_dir_t* d = NULL;
  fs_item_t item;
  int64_t now_ms;
  int64_t limit_ms;
  int32_t deleted = 0;
  if (n < 1) n = 1;
  d = fs_open_dir(os_fs(), clip_temp_dir());
  if (d == NULL) return;
  now_ms = now_epoch_ms();
  limit_ms = (int64_t)n * 24 * 3600 * 1000LL;
  while (fs_dir_read(d, &item) == RET_OK) {
    char* full;
    fs_stat_info_t st;
    if (!item.is_reg_file) continue;
    if (strncmp(item.name, "paste-", 6) != 0) continue;
    full = path_join(clip_temp_dir(), item.name);
    if (full == NULL) continue;
    if (fs_stat(os_fs(), full, &st) == RET_OK) {
      int64_t mtime_ms = (int64_t)st.mtime * 1000LL;
      if (mtime_ms + limit_ms <= now_ms) {
        if (file_remove(full) == RET_OK) deleted++;
      }
    }
    TKMEM_FREE(full);
  }
  fs_dir_close(d);
  if (deleted > 0) log_debug("piGui: 临时目录清掉 %d 个过期的粘贴文件\n", deleted);
}

static ret_t clip_free_item(void* data) {
  TKMEM_FREE(data);
  return RET_OK;
}

static char** push_path(char** list, int32_t* n, int32_t* cap, char* item) {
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

/* 把剪贴板粘贴的文件复制到会话附件目录（已在里面或是文件夹/不存在则沿用原路径，重名加时间戳） */
static char* archive_file(const char* src, const char* dst_dir) {
  fs_stat_info_t st;
  char* parent = NULL;
  char* cand = NULL;
  const char* base = NULL;
  static int32_t seq = 0;

  if (src == NULL || src[0] == '\0') return NULL;
  if (dst_dir == NULL || dst_dir[0] == '\0') return xstrdup(src);
  if (fs_stat(os_fs(), src, &st) != RET_OK || !st.is_reg_file) return xstrdup(src);

  parent = path_parent(src);
  if (parent != NULL && tk_str_ieq(parent, dst_dir)) {
    TKMEM_FREE(parent);
    return xstrdup(src);
  }
  TKMEM_FREE(parent);

  path_ensure_dir(dst_dir);
  base = dir_basename(src);
  if (base == NULL || base[0] == '\0') return xstrdup(src);

  cand = path_join(dst_dir, base);
  if (cand != NULL && path_exists(cand)) {
    int y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
    const char* dot = strrchr(base, '.');
    char ts[40];
    clip_now_parts(&y, &mo, &d, &hh, &mi, &ss);
    tk_snprintf(ts, sizeof(ts), "%04d%02d%02d-%02d%02d%02d-%02d", y, mo, d, hh, mi, ss,
                (int)(++seq % 100));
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
  if (fs_copy_file(os_fs(), src, cand) == RET_OK) {
    log_debug("piGui: 粘贴文件已归档到会话目录 %s\n", cand);
    return cand;
  }
  TKMEM_FREE(cand);
  return xstrdup(src);
}

static char* save_image_png(bitmap_t* b, const char* dst_dir) {
  static int32_t seq = 0;
  int y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
  char name[96];
  char* path;
  if (b == NULL) return NULL;
  path_ensure_dir(dst_dir);
  clip_now_parts(&y, &mo, &d, &hh, &mi, &ss);
  tk_snprintf(name, sizeof(name), "paste-%04d%02d%02d-%02d%02d%02d-%02d.png", y, mo, d, hh, mi,
              ss, (int)(++seq % 100));
  path = path_join(dst_dir, name);
  if (path == NULL) return NULL;
  if (!bitmap_save_png(b, path) || !file_exist(path)) {
    log_debug("piGui: 存 PNG 失败：%s\n", path);
    TKMEM_FREE(path);
    return NULL;
  }
  log_debug("piGui: 剪贴板里的图片存成 %s（%dx%d）\n", path, b->w, b->h);
  return path;
}

bool_t clip_has_attachment(void) {
  clip_board_t* cl = clip_board();
  darray_t files;
  bool_t has = FALSE;
  bitmap_t* bmp = NULL;
  if (cl == NULL) return FALSE;
  darray_init(&files, 8, clip_free_item, NULL);
  if (clip_board_get_files(cl, &files) == RET_OK && files.size > 0) {
    has = TRUE;
  }
  darray_deinit(&files);
  if (has) return TRUE;
  bmp = clip_board_get_image(cl);
  if (bmp != NULL) {
    bitmap_destroy(bmp);
    has = TRUE;
  }
  return has;
}

int32_t clip_paste_to(const char* dst_dir, char*** out) {
  clip_board_t* cl = clip_board();
  const char* dir = (dst_dir != NULL && dst_dir[0] != '\0') ? dst_dir : clip_temp_dir();
  darray_t files;
  char** list = NULL;
  int32_t n = 0;
  int32_t cap = 0;
  if (out != NULL) *out = NULL;
  if (cl == NULL) return 0;
  path_ensure_dir(dir);

  darray_init(&files, 8, clip_free_item, NULL);
  if (clip_board_get_files(cl, &files) == RET_OK) {
    int32_t i;
    for (i = 0; i < files.size; i++) {
      const char* src = (const char*)darray_get(&files, i);
      char* final_p = archive_file(src, dir);
      list = push_path(list, &n, &cap, final_p);
    }
  }
  darray_deinit(&files);

  if (n == 0) {
    bitmap_t* b = clip_board_get_image(cl);
    if (b != NULL) {
      char* path = save_image_png(b, dir);
      if (path == NULL && dst_dir != NULL && dst_dir[0] != '\0') {
        path = save_image_png(b, clip_temp_dir());
      }
      bitmap_destroy(b);
      list = push_path(list, &n, &cap, path);
    }
  }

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

int32_t clip_pick(const char* init_dir, char*** out) {
  int32_t n = 0;
  char** list = platform_pick_files(init_dir, &n);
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
  clip_board_t* cb = clip_board();
  if (cb == NULL || utf8 == NULL) return FALSE;
  return clip_board_set_text(utf8) == RET_OK ? TRUE : FALSE;
}
