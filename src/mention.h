/**
 * \file mention.h
 * \brief 输入框 @文件补全的纯逻辑：@ 上下文解析、目录索引、过滤排序、插入文本生成。
 */
#ifndef PIGUI_MENTION_H
#define PIGUI_MENTION_H

#include "awtk.h"

#define MENTION_QUERY_MAX 512
#define MENTION_SCAN_MAX 5000
#define MENTION_RESULT_MAX 100

typedef struct _mention_item_t {
  char* path;    /* 相对项目目录，统一用 '/'，不含开头 ./ 和结尾 / */
  bool_t is_dir;
} mention_item_t;

typedef struct _mention_index_t {
  mention_item_t* items;
  int32_t n;
  int32_t cap;
  bool_t truncated;
} mention_index_t;

typedef struct _mention_token_t {
  bool_t active;
  bool_t quoted;       /* 用户输入的是 @"..." 形式 */
  uint32_t at_byte;    /* '@' 在 UTF-8 文本里的字节偏移 */
  uint32_t query_start;/* 查询串起点：'@' 后或 '@"' 后 */
  uint32_t cursor_byte;/* 光标字节偏移（替换范围到光标结束） */
  char query[MENTION_QUERY_MAX];
} mention_token_t;

typedef struct _mention_suggestion_t {
  const char* path;
  bool_t is_dir;
  int32_t score;
} mention_suggestion_t;

void mention_index_init(mention_index_t* idx);
void mention_index_free(mention_index_t* idx);
bool_t mention_index_push(mention_index_t* idx, const char* rel, bool_t is_dir, int32_t max_items);

/**
 * 扫描项目目录（递归，排除 .git / node_modules / build* / dist 等）。
 * cancel 非 NULL 时每次循环检查，变成非 0 就提前结束。
 * 返回 TRUE 表示正常扫完（未取消）。
 */
bool_t mention_scan(mention_index_t* idx, const char* cwd, int32_t max_items,
                    const volatile int32_t* cancel);

/**
 * 解析光标前的 @ 补全上下文。cursor_byte 是 UTF-8 字节偏移。
 * 只有 token 以 @ 开头（行首 / 空白 / CJK 标点 / 引号等分隔之后）才算。
 */
bool_t mention_token_parse(const char* text, uint32_t cursor_byte, mention_token_t* out);

/**
 * 在索引里按 query 过滤并排序，最多填 max 个结果。
 * 返回写入 out 的条数。
 */
int32_t mention_filter(const mention_index_t* idx, const char* query, mention_suggestion_t* out,
                       int32_t max);

/**
 * 生成插入输入框的替换文本（含前导 @，文件末尾带一个空格；目录带 /）。
 * 有空格或输入本来就是 @"..." 时用引号：文件是 @"path" ，目录是 @"dir/（不闭合引号，
 * 方便继续在引号里补全子文件）。
 * 返回写入长度（不含结尾 NUL），失败返回 0。
 */
int32_t mention_build_completion(const char* path, bool_t is_dir, bool_t quoted, char* out,
                                 int32_t cap);

#endif /*PIGUI_MENTION_H*/
