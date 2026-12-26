/**
 * \file mention.c
 * \brief 输入框 @文件补全的纯逻辑实现。
 */
#include "mention.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MENTION_MAX_DEPTH 12

/* ==================== 小工具 ==================== */

static uint32_t utf8_decode(const char* s, uint32_t cp_len) {
  const unsigned char* p = (const unsigned char*)s;
  if (cp_len == 0) return 0;
  if (p[0] < 0x80) return p[0];
  if ((p[0] & 0xE0) == 0xC0 && cp_len >= 2) {
    return ((uint32_t)(p[0] & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
  }
  if ((p[0] & 0xF0) == 0xE0 && cp_len >= 3) {
    return ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) |
           (uint32_t)(p[2] & 0x3F);
  }
  if ((p[0] & 0xF8) == 0xF0 && cp_len >= 4) {
    return ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
           ((uint32_t)(p[2] & 0x3F) << 6) | (uint32_t)(p[3] & 0x3F);
  }
  return p[0];
}

static uint32_t utf8_char_len(unsigned char c) {
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0) return 2;
  if ((c & 0xF0) == 0xE0) return 3;
  if ((c & 0xF8) == 0xF0) return 4;
  return 1;
}

/* CJK 标点（与 pi-tui 的补全边界大致一致）：中文正文后面直接打 @ 也能触发 */
static bool_t cp_is_cjk_punct(uint32_t cp) {
  switch (cp) {
    case 0x3001: /* 、 */
    case 0x3002: /* 。 */
    case 0x3008: /* 〈 */
    case 0x3009: /* 〉 */
    case 0x300A: /* 《 */
    case 0x300B: /* 》 */
    case 0x300C: /* 「 */
    case 0x300D: /* 」 */
    case 0x300E: /* 『 */
    case 0x300F: /* 』 */
    case 0x3010: /* 【 */
    case 0x3011: /* 】 */
    case 0x3014: /* 〔 */
    case 0x3015: /* 〕 */
    case 0x2018: /* ‘ */
    case 0x2019: /* ’ */
    case 0x201C: /* “ */
    case 0x201D: /* ” */
    case 0x2026: /* … */
    case 0x2014: /* — */
    case 0xFF0C: /* ， */
    case 0xFF0E: /* ． */
    case 0xFF1A: /* ： */
    case 0xFF1B: /* ； */
    case 0xFF01: /* ！ */
    case 0xFF1F: /* ？ */
    case 0xFF08: /* （ */
    case 0xFF09: /* ） */
    case 0xFF3B: /* ［ */
    case 0xFF3D: /* ］ */
    case 0xFF5B: /* ｛ */
    case 0xFF5D: /* ｝ */
      return TRUE;
    default:
      return FALSE;
  }
}

static bool_t cp_is_separator(uint32_t cp) {
  if (cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r') return TRUE;
  if (cp == '"' || cp == '\'' || cp == '=') return TRUE;
  return cp_is_cjk_punct(cp);
}

static bool_t token_start_ok(const char* text, uint32_t at) {
  uint32_t i = 0, prev_start = at;
  if (at == 0) return TRUE;
  while (i < at) {
    uint32_t len = utf8_char_len((unsigned char)text[i]);
    if (i + len > at) break;
    prev_start = i;
    i += len;
  }
  if (i != at) return FALSE;
  {
    uint32_t cp = utf8_decode(text + prev_start, at - prev_start);
    return cp_is_separator(cp);
  }
}

static void lower_copy(char* dst, size_t cap, const char* src) {
  size_t i = 0;
  if (cap == 0) return;
  for (; src != NULL && src[i] != '\0' && i + 1 < cap; i++) {
    dst[i] = (char)tolower((unsigned char)src[i]);
  }
  dst[i] = '\0';
}

static bool_t has_space_or_quote(const char* path) {
  const char* p = path;
  if (path == NULL) return FALSE;
  for (; *p != '\0'; p++) {
    if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '"') return TRUE;
  }
  return FALSE;
}

/* ==================== 索引扫描 ==================== */

void mention_index_init(mention_index_t* idx) {
  if (idx == NULL) return;
  memset(idx, 0, sizeof(*idx));
}

void mention_index_free(mention_index_t* idx) {
  int32_t i;
  if (idx == NULL) return;
  for (i = 0; i < idx->n; i++) TKMEM_FREE(idx->items[i].path);
  TKMEM_FREE(idx->items);
  memset(idx, 0, sizeof(*idx));
}

bool_t mention_index_push(mention_index_t* idx, const char* rel, bool_t is_dir, int32_t max_items) {
  if (idx == NULL || rel == NULL || rel[0] == '\0') return FALSE;
  if (max_items <= 0) max_items = MENTION_SCAN_MAX;
  if (idx->n >= max_items) {
    idx->truncated = TRUE;
    return FALSE;
  }
  if (idx->n == idx->cap) {
    int32_t ncap = idx->cap == 0 ? 128 : idx->cap * 2;
    mention_item_t* ni;
    if (ncap > max_items) ncap = max_items;
    ni = (mention_item_t*)TKMEM_REALLOC(idx->items, sizeof(mention_item_t) * (size_t)ncap);
    if (ni == NULL) return FALSE;
    idx->items = ni;
    idx->cap = ncap;
  }
  idx->items[idx->n].path = xstrdup(rel);
  idx->items[idx->n].is_dir = is_dir;
  if (idx->items[idx->n].path == NULL) return FALSE;
  idx->n++;
  return TRUE;
}

static bool_t index_push(mention_index_t* idx, const char* rel, bool_t is_dir, int32_t max_items) {
  return mention_index_push(idx, rel, is_dir, max_items);
}

static bool_t dir_ignored(const char* name) {
  if (name == NULL) return TRUE;
  if (tk_str_eq(name, ".git") || tk_str_eq(name, "node_modules") || tk_str_eq(name, "dist") ||
      tk_str_eq(name, ".venv") || tk_str_eq(name, "__pycache__") || tk_str_eq(name, "target")) {
    return TRUE;
  }
  /* build / build_xxx / build-xxx（这个仓库里 build_fix 之类很多） */
  if (strncmp(name, "build", 5) == 0) {
    char c = name[5];
    if (c == '\0' || c == '_' || c == '-') return TRUE;
  }
  return FALSE;
}

static bool_t mention_scan_rec(mention_index_t* idx, const char* cwd, const char* rel,
                               int32_t depth, int32_t max_items, const volatile int32_t* cancel) {
  char* full;
  fs_dir_t* d;
  fs_item_t item;
  if (cancel != NULL && *cancel) return FALSE;
  if (depth > MENTION_MAX_DEPTH || idx->n >= max_items) return TRUE;
  full = (rel == NULL || rel[0] == '\0') ? xstrdup(cwd) : path_join(cwd, rel);
  if (full == NULL) return TRUE;
  d = fs_open_dir(os_fs(), full);
  TKMEM_FREE(full);
  if (d == NULL) return TRUE;
  while (fs_dir_read(d, &item) == RET_OK) {
    if (cancel != NULL && *cancel) break;
    if (idx->n >= max_items) {
      idx->truncated = TRUE;
      break;
    }
    if (item.name[0] == '\0') continue;
    if (tk_str_eq(item.name, ".") || tk_str_eq(item.name, "..")) continue;
    if (item.is_dir && dir_ignored(item.name)) continue;
    {
      char* child_rel = (rel == NULL || rel[0] == '\0') ? xstrdup(item.name)
                                                        : xstrdupf("%s/%s", rel, item.name);
      if (child_rel == NULL) continue;
      index_push(idx, child_rel, item.is_dir ? TRUE : FALSE, max_items);
      if (item.is_dir && !item.is_link) {
        mention_scan_rec(idx, cwd, child_rel, depth + 1, max_items, cancel);
      }
      TKMEM_FREE(child_rel);
    }
  }
  fs_dir_close(d);
  return (cancel != NULL && *cancel) ? FALSE : TRUE;
}

bool_t mention_scan(mention_index_t* idx, const char* cwd, int32_t max_items,
                    const volatile int32_t* cancel) {
  if (idx == NULL) return FALSE;
  if (max_items <= 0) max_items = MENTION_SCAN_MAX;
  if (cwd == NULL || cwd[0] == '\0') return FALSE;
  if (!path_is_dir(cwd)) return FALSE;
  return mention_scan_rec(idx, cwd, "", 0, max_items, cancel);
}

/* ==================== @ 上下文解析 ==================== */

bool_t mention_token_parse(const char* text, uint32_t cursor_byte, mention_token_t* out) {
  uint32_t i = 0;
  uint32_t last_delim_end = 0;
  uint32_t quote_start = 0;
  bool_t in_quote = FALSE;
  if (out != NULL) memset(out, 0, sizeof(*out));
  if (text == NULL || out == NULL) return FALSE;
  if (cursor_byte > (uint32_t)strlen(text)) cursor_byte = (uint32_t)strlen(text);

  while (i < cursor_byte) {
    uint32_t len = utf8_char_len((unsigned char)text[i]);
    uint32_t cp;
    if (i + len > cursor_byte) break;
    cp = utf8_decode(text + i, len);
    if (cp == '"') {
      if (!in_quote) {
        quote_start = i;
        in_quote = TRUE;
      } else {
        in_quote = FALSE;
        last_delim_end = i + len;
      }
    } else if (!in_quote && cp_is_separator(cp)) {
      last_delim_end = i + len;
    }
    i += len;
  }

  if (in_quote) {
    /* 未闭合引号：前面紧跟 @ 才触发，如 @"my docs/a */
    if (quote_start > 0 && text[quote_start - 1] == '@' &&
        token_start_ok(text, quote_start - 1)) {
      uint32_t qstart = quote_start + 1;
      size_t qlen = cursor_byte > qstart ? (size_t)(cursor_byte - qstart) : 0;
      if (qlen >= MENTION_QUERY_MAX) qlen = MENTION_QUERY_MAX - 1;
      out->active = TRUE;
      out->quoted = TRUE;
      out->at_byte = quote_start - 1;
      out->query_start = qstart;
      out->cursor_byte = cursor_byte;
      memcpy(out->query, text + qstart, qlen);
      out->query[qlen] = '\0';
      return TRUE;
    }
    return FALSE;
  }

  {
    uint32_t start = last_delim_end;
    /* 去掉包在路径前面的 ( [ { < ` 之类 wrappers（对应 pi-tui stripLeadingWrappers） */
    while (start < cursor_byte) {
      char c = text[start];
      const char* closer = NULL;
      if (c == '(') closer = ")";
      else if (c == '[') closer = "]";
      else if (c == '{') closer = "}";
      else if (c == '<') closer = ">";
      else if (c == '`') closer = "`";
      if (closer == NULL || strstr(text + start + 1, closer) != NULL) break;
      start++;
    }
    if (start < cursor_byte && text[start] == '@' && token_start_ok(text, start)) {
      uint32_t qstart = start + 1;
      size_t qlen = cursor_byte > qstart ? (size_t)(cursor_byte - qstart) : 0;
      if (qlen >= MENTION_QUERY_MAX) qlen = MENTION_QUERY_MAX - 1;
      out->active = TRUE;
      out->quoted = FALSE;
      out->at_byte = start;
      out->query_start = qstart;
      out->cursor_byte = cursor_byte;
      memcpy(out->query, text + qstart, qlen);
      out->query[qlen] = '\0';
      return TRUE;
    }
  }
  return FALSE;
}

/* ==================== 过滤排序 ==================== */

static int32_t path_depth(const char* path) {
  int32_t d = 1;
  const char* p = path;
  for (; p != NULL && *p != '\0'; p++) {
    if (*p == '/') d++;
  }
  return d;
}

static int32_t fuzzy_score(const char* hay_lower, const char* needle_lower) {
  size_t hi = 0, ni = 0;
  if (needle_lower == NULL || needle_lower[0] == '\0') return 0;
  for (; hay_lower[hi] != '\0' && needle_lower[ni] != '\0'; hi++) {
    if (hay_lower[hi] == needle_lower[ni]) ni++;
  }
  if (needle_lower[ni] != '\0') return 0;
  {
    size_t nlen = strlen(needle_lower);
    size_t hlen = strlen(hay_lower);
    return (int32_t)(20 + (nlen * 10) / (hlen > 0 ? hlen : 1));
  }
}

static int32_t score_entry(const char* path, bool_t is_dir, const char* query_lower) {
  char plow[1024];
  const char* base;
  int32_t score = 0;
  if (query_lower == NULL || query_lower[0] == '\0') {
    /* 空查询只给项目顶层项，目录优先 */
    if (strchr(path, '/') != NULL) return 0;
    return is_dir ? 11 : 1;
  }
  lower_copy(plow, sizeof(plow), path);
  base = strrchr(plow, '/');
  base = base == NULL ? plow : base + 1;

  {
    const char* slash = strrchr(query_lower, '/');
    if (slash != NULL) {
      size_t dir_len = (size_t)(slash - query_lower) + 1;
      const char* leaf = slash + 1;
      const char* hit = NULL;
      const char* scan = plow;
      const char* rest;
      const char* rbase0;
      const char* rbase;
      while ((scan = strstr(scan, query_lower)) != NULL) {
        if (scan == plow || scan[-1] == '/') {
          hit = scan;
          break;
        }
        scan++;
      }
      if (hit == NULL) return 0;
      rest = hit + dir_len;
      rbase0 = strrchr(rest, '/');
      rbase = rbase0 == NULL ? rest : rbase0 + 1;
      if (leaf[0] != '\0') {
        if (tk_str_eq(rbase, leaf)) score = 100;
        else if (strncmp(rbase, leaf, strlen(leaf)) == 0) score = 80;
        else if (strstr(rbase, leaf) != NULL) score = 50;
        else if (strstr(rest, leaf) != NULL) score = 30;
        else score = fuzzy_score(rest, leaf);
      } else {
        score = 70;
        if (strchr(rest, '/') == NULL) score += 20; /* 当前目录的直接子项优先 */
      }
    } else {
      if (tk_str_eq(base, query_lower)) score = 100;
      else if (strncmp(base, query_lower, strlen(query_lower)) == 0) score = 80;
      else if (strstr(base, query_lower) != NULL) score = 50;
      else if (strstr(plow, query_lower) != NULL) score = 30;
      else score = fuzzy_score(plow, query_lower);
    }
  }
  if (is_dir && score > 0) score += 10;
  return score;
}

typedef struct _mention_cand_t {
  const mention_item_t* item;
  int32_t score;
  int32_t depth;
} mention_cand_t;

static int cand_cmp(const void* pa, const void* pb) {
  const mention_cand_t* a = (const mention_cand_t*)pa;
  const mention_cand_t* b = (const mention_cand_t*)pb;
  if (a->score != b->score) return b->score > a->score ? 1 : -1;
  if (a->depth != b->depth) return a->depth < b->depth ? -1 : 1;
  {
    size_t la = strlen(a->item->path), lb = strlen(b->item->path);
    if (la != lb) return la < lb ? -1 : 1;
  }
  return tk_str_icmp(a->item->path, b->item->path);
}

int32_t mention_filter(const mention_index_t* idx, const char* query, mention_suggestion_t* out,
                       int32_t max) {
  char qlower[MENTION_QUERY_MAX];
  mention_cand_t* cands;
  int32_t n = 0, i;
  if (idx == NULL || out == NULL || max <= 0) return 0;
  cands = (mention_cand_t*)TKMEM_ALLOC(sizeof(mention_cand_t) * (size_t)(idx->n > 0 ? idx->n : 1));
  if (cands == NULL) return 0;
  /* 去掉开头 ./ 方便用户输入 @./src/ */
  while (query != NULL && query[0] == '.' && query[1] == '/') query += 2;
  lower_copy(qlower, sizeof(qlower), query == NULL ? "" : query);
  for (i = 0; i < idx->n; i++) {
    const mention_item_t* it = &idx->items[i];
    int32_t sc = score_entry(it->path, it->is_dir, qlower);
    if (sc <= 0) continue;
    cands[n].item = it;
    cands[n].score = sc;
    cands[n].depth = path_depth(it->path);
    n++;
  }
  if (n > 1) qsort(cands, (size_t)n, sizeof(mention_cand_t), cand_cmp);
  if (n > max) n = max;
  for (i = 0; i < n; i++) {
    out[i].path = cands[i].item->path;
    out[i].is_dir = cands[i].item->is_dir;
    out[i].score = cands[i].score;
  }
  TKMEM_FREE(cands);
  return n;
}

/* ==================== 插入文本 ==================== */

int32_t mention_build_completion(const char* path, bool_t is_dir, bool_t quoted, char* out,
                                 int32_t cap) {
  int32_t n;
  if (path == NULL || out == NULL || cap <= 0) return 0;
  if (quoted || has_space_or_quote(path)) {
    if (is_dir) {
      /* 目录：不闭合引号，接着在引号里补全子项 */
      n = tk_snprintf(out, (size_t)cap, "@\"%s/", path);
    } else {
      n = tk_snprintf(out, (size_t)cap, "@\"%s\" ", path);
    }
  } else {
    if (is_dir) {
      n = tk_snprintf(out, (size_t)cap, "@%s/", path);
    } else {
      n = tk_snprintf(out, (size_t)cap, "@%s ", path);
    }
  }
  if (n < 0) {
    out[0] = '\0';
    return 0;
  }
  if (n >= cap) {
    /* 截断了也别把半截路径插进去 */
    out[0] = '\0';
    return 0;
  }
  return n;
}
