/**
 * \file util.h
 * \brief 小工具：动态字符串、路径、时间、Markdown 分块。
 */
#ifndef PIGUI_UTIL_H
#define PIGUI_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include "awtk.h"

typedef struct _sb_t {
  char* p;
  size_t len;
  size_t cap;
} sb_t;

void sb_init(sb_t* s);
void sb_free(sb_t* s);
void sb_clear(sb_t* s);
void sb_set(sb_t* s, const char* text);
void sb_set_n(sb_t* s, const char* text, size_t n);
void sb_append(sb_t* s, const char* text);
void sb_append_n(sb_t* s, const char* text, size_t n);
void sb_appendf(sb_t* s, const char* fmt, ...);
void sb_append_char(sb_t* s, char c);
const char* sb_str(const sb_t* s);

char* xstrdup(const char* s);
char* xstrndup(const char* s, size_t n);
char* xstrdupf(const char* fmt, ...);

/* 读文件全部内容，返回 malloc 的缓冲区（失败返回 NULL）。 */
char* read_file_all(const char* path, size_t* out_len);
bool_t write_file_all(const char* path, const char* data, size_t len);

const char* dir_basename(const char* path);
char* path_parent(const char* path);
bool_t path_is_dir(const char* path);

/** 递归创建目录（已存在时返回 TRUE）。 */
bool_t path_ensure_dir(const char* path);
char* path_join(const char* a, const char* b);

#ifdef _WIN32
/* UTF-8 <-> UTF-16（返回 malloc 的缓冲区，调用者 free/TKMEM_FREE） */
void* win_utf8_to_utf16(const char* s);
char* win_utf16_to_utf8(const void* w);
bool_t win_file_exists(const char* path_utf8);
char* win_find_in_path(const char* name_utf8);
/** 不区分大小写的子串匹配（ASCII 大小写折叠，其余按字节）。 */
bool_t str_contains_ci(const char* haystack, const char* needle);

/** 大小写不敏感的后缀匹配。 */
bool_t str_ends_with(const char* text, const char* suffix);

#endif

/* 环境/路径 */
char* env_get(const char* name);

/** 读取布尔环境变量（1/true/on/yes）。 */
bool_t env_get_bool(const char* name);

/** 把当前进程的主窗口最大化（Windows）。 */
bool_t os_maximize_window(void);

/** 设成 DPI 感知（Per-Monitor V2，失败逐级降级）。必须在创建窗口前调。 */
bool_t os_set_dpi_aware(void);

/** 当前窗口所在显示器的 DPI 比例（96dpi = 1.0）。跨屏拖动后会变。 */
float os_window_dpi_scale(void);

/** 系统 DPI 缩放比例（>=1）。AWTK 只认像素字号，需要自己按比例放大。 */
float os_dpi_scale(void);

/** base64（用于把图片附件交给 pi 的 images 字段）。 */
char* base64_encode(const void* data, int32_t len);

/** 读整个文件（返回 TKMEM_ALLOC 内寸，需自己释放）。 */
char* file_read_all(const char* path, int32_t* out_len);

/** 去掉末尾被切一半的 UTF-8 序列（按字节截断后调）。返回修剪后的长度。 */
size_t utf8_trim_partial(char* s, size_t len);

/** 根据扩展名猜测图片 MIME；不是图片返回 NULL。 */
const char* mime_from_ext(const char* path);

/** ASCII 不区分大小写比较。 */
bool_t ascii_ieq(const char* a, const char* b);
char* user_profile_dir(void);
char* app_state_dir(void);   /* %LOCALAPPDATA%/piGui */

int64_t now_ms(void);
/* "刚刚" / "3 分钟前" / "昨天" / "2026-11-22" */
void format_relative_time(int64_t epoch_ms, char* out, size_t size);
void format_duration(int64_t ms, char* out, size_t size);

/* ---------------- Markdown 轻量分块 ---------------- */
typedef enum _md_block_type {
  MD_PARA = 0,
  MD_HEADING,
  MD_CODE,
  MD_LIST,
  MD_QUOTE
} md_block_type_t;

typedef struct _md_block {
  md_block_type_t type;
  int level;
  sb_t text;
} md_block_t;

typedef struct _md_doc {
  md_block_t* v;
  int n;
  int cap;
} md_doc_t;

void md_doc_init(md_doc_t* d);
void md_doc_free(md_doc_t* d);
void md_parse(const char* text, md_doc_t* out);

#endif /*PIGUI_UTIL_H*/
