/**
 * \file util.h
 * \brief 小工具：动态字符串、路径、时间、Markdown 分块。
 * 平台相关实现已迁入 awtk：tkc/platform.h、tkc/log_file.h、tkc/process.h、base/clip_board.h。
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

/** 文件或目录是否存在。 */
bool_t path_exists(const char* path);

/** 字符串占几个“格”（CJK/全角/emoji 记 2，组合符号 0），用来对齐表格。 */
int32_t utf8_disp_width(const char* s);
/* 单个字占的显示格（0=组合符，2=全角）；*used 带出字节长 */
int32_t utf8_char_cells(const char* s, int32_t* used);

bool_t str_contains_ci(const char* haystack, const char* needle);

/** 大小写不敏感的后缀匹配。 */
bool_t str_ends_with(const char* text, const char* suffix);

/** base64（用于把图片附件交给 pi 的 images 字段）。 */
char* base64_encode(const void* data, int32_t len);

/** 读整个文件（返回 TKMEM_ALLOC 内存，需自己释放）。 */
char* file_read_all(const char* path, int32_t* out_len);

/** 去掉末尾被切一半的 UTF-8 序列（按字节截断后调）。返回修剪后的长度。 */
size_t utf8_trim_partial(char* s, size_t len);

/** 根据扩展名猜测图片 MIME；不是图片返回 NULL。 */
const char* mime_from_ext(const char* path);

/** ASCII 不区分大小写比较。 */
bool_t ascii_ieq(const char* a, const char* b);

/** 应用状态目录：%LOCALAPPDATA%/piGui 或 ~/piGui。 */
char* app_state_dir(void);

/* 启动日志：每次都写一个文件（AWTK 的日志也钩进去），崩了记异常代码和模块偏移 */
void app_log_open(const char* argv0);
void app_log_install(void);
void app_logf(const char* fmt, ...);
const char* app_log_path(void);
void app_log_flush(void);

void platform_mem_probe(const char* tag);

int64_t now_ms(void);      /* 单调时钟：只用来量时长（隔了多久） */
int64_t now_epoch_ms(void); /* 墙钟（自 1970 的毫秒）：跟文件 mtime / 会话时间同一个基准 */
/* "刚刚" / "3 分钟前" / "昨天" / "2026-11-22" */
void format_relative_time(int64_t epoch_ms, char* out, size_t size);
void format_duration(int64_t ms, char* out, size_t size);

/* Markdown 解析用 md4c（third_party/md4c，MIT）；原来自研的分块器已删（和 md4c 的 md_parse 同名）。 */

#endif /*PIGUI_UTIL_H*/
