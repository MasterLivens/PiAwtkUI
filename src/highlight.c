/**
 * \file highlight.c
 * \brief 轻量级多语言代码与工具行词法着色器。
 */
#include "highlight.h"
#include "util.h"
#include <string.h>

#define HL_MAX_LINES 4000u
#define HL_MAX_SPANS 65536u

typedef enum _hl_lang_t {
  HL_LANG_NONE = 0,
  HL_LANG_C,
  HL_LANG_JS,
  HL_LANG_PY,
  HL_LANG_SH,
  HL_LANG_JSON,
  HL_LANG_XML,
  HL_LANG_DIFF,
  HL_LANG_YAML,
  HL_LANG_CSS,
  HL_LANG_SQL,
  HL_LANG_CMAKE
} hl_lang_t;

static bool_t is_alpha_u(unsigned char c) {
  return ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') ? TRUE : FALSE;
}

static bool_t is_digit_u(unsigned char c) {
  return (c >= '0' && c <= '9') ? TRUE : FALSE;
}

static bool_t is_alnum_u(unsigned char c) {
  return (is_alpha_u(c) || is_digit_u(c)) ? TRUE : FALSE;
}

static bool_t is_hex_u(unsigned char c) {
  return (is_digit_u(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) ? TRUE : FALSE;
}

static bool_t word_in_list(const char* s, uint32_t len, const char* const* list) {
  int32_t i = 0;
  for (i = 0; list[i] != NULL; i++) {
    if (strlen(list[i]) == len && memcmp(s, list[i], len) == 0) return TRUE;
  }
  return FALSE;
}

static bool_t word_in_list_ci(const char* s, uint32_t len, const char* const* list) {
  int32_t i = 0;
  for (i = 0; list[i] != NULL; i++) {
    uint32_t k = 0;
    if (strlen(list[i]) != len) continue;
    for (k = 0; k < len; k++) {
      unsigned char a = (unsigned char)s[k];
      unsigned char b = (unsigned char)list[i][k];
      if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
      if (a != b) break;
    }
    if (k == len) return TRUE;
  }
  return FALSE;
}

static const char* const KW_C[] = {
    "auto",      "break",    "case",      "catch",    "class",    "const",    "continue",
    "default",   "defer",    "delete",    "do",       "else",     "enum",     "extern",
    "false",     "fn",       "for",       "func",     "go",       "goto",     "if",
    "impl",      "import",   "in",        "inline",   "let",      "match",    "mod",
    "mut",       "namespace","new",       "nil",      "null",     "nullptr",  "package",
    "private",   "protected","pub",       "public",   "register", "return",   "sizeof",
    "static",    "struct",   "switch",    "template", "this",     "throw",    "trait",
    "true",      "try",      "typedef",   "typename", "union",    "unsigned", "use",
    "using",     "virtual",  "volatile",  "where",    "while",    NULL};

static const char* const TYPE_C[] = {
    "void",    "bool",    "bool_t",  "char",    "short",   "int",     "long",    "float",
    "float_t", "double",  "signed",  "size_t",  "ssize_t", "ptrdiff_t","int8_t", "int16_t",
    "int32_t", "int64_t", "uint8_t", "uint16_t","uint32_t","uint64_t","wchar_t", "ret_t",
    "FILE",    "HWND",    "DWORD",   "HANDLE",  "LPVOID",  "BOOL",    "string",  "str",
    "i32",     "u32",     "i64",     "u64",     "usize",   "f32",     "f64",     "NULL",
    "TRUE",    "FALSE",   NULL};

static const char* const KW_JS[] = {
    "async",    "await",    "break",     "case",      "catch",    "class",    "const",
    "continue", "debugger", "default",   "delete",    "do",       "else",     "enum",
    "export",   "extends",  "false",     "finally",   "for",      "from",     "function",
    "if",       "import",   "in",        "instanceof","interface","let",      "new",
    "null",     "of",       "return",    "static",    "super",    "switch",   "this",
    "throw",    "true",     "try",       "type",      "typeof",   "undefined","var",
    "void",     "while",    "with",      "yield",     NULL};

static const char* const KW_PY[] = {
    "False",  "None",   "True",   "and",    "as",     "assert", "async",  "await",
    "break",  "class",  "continue","def",   "del",    "elif",   "else",   "except",
    "finally","for",    "from",   "global", "if",     "import", "in",     "is",
    "lambda", "nonlocal","not",   "or",     "pass",   "raise",  "return", "try",
    "while",  "with",   "yield",  NULL};

static const char* const KW_SH[] = {
    "if",     "then",   "else",   "elif",   "fi",     "for",    "in",     "do",
    "done",   "while",  "until",  "case",   "esac",   "function","local", "export",
    "return", "exit",   "set",    "unset",  "true",   "false",  "param",  "foreach",
    NULL};

static const char* const CMD_SH[] = {
    "git",   "gcc",    "g++",   "clang", "cmake", "make",   "ninja",  "npm",
    "pnpm",  "yarn",   "node",  "python","python3","pip",   "cargo",  "go",
    "cd",    "ls",     "dir",   "rm",    "cp",    "mv",     "mkdir",  "cat",
    "echo",  "printf", "grep",  "sed",   "awk",   "find",   "curl",   "wget",
    "ssh",   "scp",    "tar",   "zip",   "unzip", "chmod",  "chown",  "sudo",
    "docker","kubectl","bash",  "sh",    "powershell","pwsh",NULL};

static const char* const KW_SQL[] = {
    "select", "from",   "where",  "insert", "into",   "values", "update", "set",
    "delete", "create", "table",  "drop",   "alter",  "index",  "view",   "join",
    "left",   "right",  "inner",  "outer",  "on",     "as",     "and",    "or",
    "not",    "in",     "is",     "null",   "like",   "group",  "order",  "by",
    "having", "limit",  "offset", "distinct","primary","key",   "foreign","references",
    "default","union",  "all",    "case",   "when",   "then",   "else",   "end",
    "asc",    "desc",   "true",   "false",  NULL};

static const char* const KW_CMAKE[] = {
    "if",      "elseif",  "else",      "endif",     "foreach", "endforeach","while",
    "endwhile","function","endfunction","macro",    "endmacro","return",    "break",
    "continue","PRIVATE", "PUBLIC",    "INTERFACE", "ON",      "OFF",       "TRUE",
    "FALSE",   "REQUIRED","QUIET",     "STATIC",    "SHARED",  "CACHE",     "STRING",
    "BOOL",    "PATH",    "FILEPATH",  "AND",       "OR",      "NOT",       "STREQUAL",
    "MATCHES", "EXISTS",  "TARGET",    NULL};

static hl_lang_t detect_lang(const char* lang) {
  char low[24];
  size_t i = 0;
  if (lang == NULL || *lang == '\0') return HL_LANG_NONE;
  for (i = 0; i < sizeof(low) - 1 && lang[i] != '\0'; i++) {
    unsigned char c = (unsigned char)lang[i];
    if (c == ' ' || c == '\t' || c == '{') break;
    low[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : (char)c;
  }
  low[i] = '\0';
  if (strcmp(low, "c") == 0 || strcmp(low, "h") == 0 || strcmp(low, "cpp") == 0 ||
      strcmp(low, "c++") == 0 || strcmp(low, "cc") == 0 || strcmp(low, "cxx") == 0 ||
      strcmp(low, "hpp") == 0 || strcmp(low, "java") == 0 || strcmp(low, "cs") == 0 ||
      strcmp(low, "csharp") == 0 || strcmp(low, "go") == 0 || strcmp(low, "rs") == 0 ||
      strcmp(low, "rust") == 0) {
    return HL_LANG_C;
  }
  if (strcmp(low, "js") == 0 || strcmp(low, "jsx") == 0 || strcmp(low, "ts") == 0 ||
      strcmp(low, "tsx") == 0 || strcmp(low, "javascript") == 0 || strcmp(low, "typescript") == 0) {
    return HL_LANG_JS;
  }
  if (strcmp(low, "py") == 0 || strcmp(low, "python") == 0 || strcmp(low, "python3") == 0) {
    return HL_LANG_PY;
  }
  if (strcmp(low, "sh") == 0 || strcmp(low, "bash") == 0 || strcmp(low, "zsh") == 0 ||
      strcmp(low, "shell") == 0 || strcmp(low, "ps1") == 0 || strcmp(low, "powershell") == 0 ||
      strcmp(low, "cmd") == 0 || strcmp(low, "bat") == 0) {
    return HL_LANG_SH;
  }
  if (strcmp(low, "json") == 0 || strcmp(low, "jsonl") == 0 || strcmp(low, "jsonc") == 0) {
    return HL_LANG_JSON;
  }
  if (strcmp(low, "xml") == 0 || strcmp(low, "html") == 0 || strcmp(low, "svg") == 0) {
    return HL_LANG_XML;
  }
  if (strcmp(low, "diff") == 0 || strcmp(low, "patch") == 0) {
    return HL_LANG_DIFF;
  }
  if (strcmp(low, "yaml") == 0 || strcmp(low, "yml") == 0 || strcmp(low, "toml") == 0 ||
      strcmp(low, "ini") == 0 || strcmp(low, "cfg") == 0 || strcmp(low, "conf") == 0) {
    return HL_LANG_YAML;
  }
  if (strcmp(low, "css") == 0 || strcmp(low, "scss") == 0 || strcmp(low, "less") == 0) {
    return HL_LANG_CSS;
  }
  if (strcmp(low, "sql") == 0) {
    return HL_LANG_SQL;
  }
  if (strcmp(low, "cmake") == 0 || strcmp(low, "makefile") == 0 || strcmp(low, "make") == 0 ||
      strcmp(low, "mk") == 0) {
    return HL_LANG_CMAKE;
  }
  return HL_LANG_NONE;
}

static bool_t doc_push_span(hl_doc_t* doc, uint32_t off, uint32_t len, uint8_t kind) {
  if (len == 0 || doc->n_spans >= HL_MAX_SPANS) return FALSE;
  if (doc->n_lines > 0) {
    hl_line_t* cur = doc->lines + (doc->n_lines - 1);
    if (cur->count > 0) {
      hl_span_t* prev = doc->spans + (cur->first + cur->count - 1);
      if (prev->kind == kind && prev->off + prev->len == off) {
        prev->len += len;
        return TRUE;
      }
    }
  }
  if (doc->n_spans >= doc->cap_spans) {
    uint32_t ncap = doc->cap_spans == 0 ? 128u : doc->cap_spans * 2u;
    hl_span_t* ns = (hl_span_t*)TKMEM_REALLOC(doc->spans, sizeof(hl_span_t) * (size_t)ncap);
    if (ns == NULL) return FALSE;
    doc->spans = ns;
    doc->cap_spans = ncap;
  }
  doc->spans[doc->n_spans].off = off;
  doc->spans[doc->n_spans].len = len;
  doc->spans[doc->n_spans].kind = kind;
  doc->n_spans++;
  if (doc->n_lines > 0) doc->lines[doc->n_lines - 1].count++;
  return TRUE;
}

static bool_t doc_begin_line(hl_doc_t* doc) {
  if (doc->n_lines >= HL_MAX_LINES) return FALSE;
  if (doc->n_lines >= doc->cap_lines) {
    uint32_t ncap = doc->cap_lines == 0 ? 32u : doc->cap_lines * 2u;
    hl_line_t* nl = (hl_line_t*)TKMEM_REALLOC(doc->lines, sizeof(hl_line_t) * (size_t)ncap);
    if (nl == NULL) return FALSE;
    doc->lines = nl;
    doc->cap_lines = ncap;
  }
  doc->lines[doc->n_lines].first = doc->n_spans;
  doc->lines[doc->n_lines].count = 0;
  doc->n_lines++;
  return TRUE;
}

static uint32_t scan_string(const char* s, uint32_t i, uint32_t end, char quote) {
  i++;
  while (i < end) {
    if (s[i] == '\\' && i + 1 < end) {
      i += 2;
      continue;
    }
    if (s[i] == quote) {
      i++;
      break;
    }
    i++;
  }
  return i;
}

static uint32_t scan_number(const char* s, uint32_t i, uint32_t end) {
  if (s[i] == '0' && i + 1 < end && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
    i += 2;
    while (i < end && (is_hex_u((unsigned char)s[i]) || s[i] == '_')) i++;
  } else {
    while (i < end && (is_digit_u((unsigned char)s[i]) || s[i] == '.' || s[i] == '_')) i++;
    if (i < end && (s[i] == 'e' || s[i] == 'E')) {
      i++;
      if (i < end && (s[i] == '+' || s[i] == '-')) i++;
      while (i < end && is_digit_u((unsigned char)s[i])) i++;
    }
  }
  while (i < end && (s[i] == 'u' || s[i] == 'U' || s[i] == 'l' || s[i] == 'L' || s[i] == 'f' ||
                     s[i] == 'F')) {
    i++;
  }
  return i;
}

static uint32_t next_utf8(const char* s, uint32_t i, uint32_t end) {
  unsigned char b = (unsigned char)s[i];
  uint32_t step = 1;
  if (b >= 0xF0) step = 4;
  else if (b >= 0xE0) step = 3;
  else if (b >= 0xC0) step = 2;
  if (i + step > end) step = 1;
  return i + step;
}

static void tokenize_c_js(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end,
                          hl_lang_t lang, bool_t* in_blk_comment) {
  uint32_t i = start;
  bool_t at_line_head = TRUE;

  while (i < end) {
    if (*in_blk_comment) {
      uint32_t p = i;
      while (i < end) {
        if (s[i] == '*' && i + 1 < end && s[i + 1] == '/') {
          i += 2;
          *in_blk_comment = FALSE;
          break;
        }
        i++;
      }
      doc_push_span(doc, p, i - p, HL_COMMENT);
      continue;
    }

    if (s[i] == ' ' || s[i] == '\t') {
      uint32_t p = i;
      while (i < end && (s[i] == ' ' || s[i] == '\t')) i++;
      doc_push_span(doc, p, i - p, HL_PLAIN);
      continue;
    }

    if (lang == HL_LANG_C && at_line_head && s[i] == '#') {
      uint32_t p = i++;
      while (i < end && (s[i] == ' ' || s[i] == '\t')) i++;
      while (i < end && is_alnum_u((unsigned char)s[i])) i++;
      doc_push_span(doc, p, i - p, HL_TYPE);
      at_line_head = FALSE;
      while (i < end && (s[i] == ' ' || s[i] == '\t')) {
        doc_push_span(doc, i, 1, HL_PLAIN);
        i++;
      }
      if (i < end && s[i] == '<') {
        uint32_t q = i++;
        while (i < end && s[i] != '>') i++;
        if (i < end && s[i] == '>') i++;
        doc_push_span(doc, q, i - q, HL_STR);
      }
      continue;
    }
    at_line_head = FALSE;

    if (s[i] == '/' && i + 1 < end && s[i + 1] == '/') {
      doc_push_span(doc, i, end - i, HL_COMMENT);
      break;
    }
    if (s[i] == '/' && i + 1 < end && s[i + 1] == '*') {
      *in_blk_comment = TRUE;
      continue;
    }
    if (s[i] == '"' || s[i] == '\'' || (lang == HL_LANG_JS && s[i] == '`')) {
      uint32_t p = i;
      i = scan_string(s, i, end, s[i]);
      doc_push_span(doc, p, i - p, HL_STR);
      continue;
    }
    if (is_digit_u((unsigned char)s[i])) {
      uint32_t p = i;
      i = scan_number(s, i, end);
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (is_alpha_u((unsigned char)s[i])) {
      uint32_t p = i;
      uint32_t len = 0;
      uint32_t k = 0;
      uint8_t kind = HL_PLAIN;
      while (i < end && is_alnum_u((unsigned char)s[i])) i++;
      len = i - p;
      if (lang == HL_LANG_C) {
        if (word_in_list(s + p, len, KW_C)) kind = HL_KW;
        else if (word_in_list(s + p, len, TYPE_C) ||
                 (len > 2 && s[i - 2] == '_' && s[i - 1] == 't')) {
          kind = HL_TYPE;
        }
      } else {
        if (word_in_list(s + p, len, KW_JS)) kind = HL_KW;
      }
      if (kind == HL_PLAIN) {
        k = i;
        while (k < end && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < end && s[k] == '(') kind = HL_FUNC;
      }
      doc_push_span(doc, p, len, kind);
      continue;
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

static void tokenize_py(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end) {
  uint32_t i = start;
  while (i < end) {
    if (s[i] == '#') {
      doc_push_span(doc, i, end - i, HL_COMMENT);
      break;
    }
    if (s[i] == '"' || s[i] == '\'') {
      uint32_t p = i;
      i = scan_string(s, i, end, s[i]);
      doc_push_span(doc, p, i - p, HL_STR);
      continue;
    }
    if (is_digit_u((unsigned char)s[i])) {
      uint32_t p = i;
      i = scan_number(s, i, end);
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (is_alpha_u((unsigned char)s[i])) {
      uint32_t p = i;
      uint32_t len = 0;
      uint32_t k = 0;
      uint8_t kind = HL_PLAIN;
      while (i < end && is_alnum_u((unsigned char)s[i])) i++;
      len = i - p;
      if (word_in_list(s + p, len, KW_PY)) {
        kind = HL_KW;
      } else {
        k = i;
        while (k < end && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < end && s[k] == '(') kind = HL_FUNC;
      }
      doc_push_span(doc, p, len, kind);
      continue;
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

static void tokenize_sh(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end) {
  uint32_t i = start;
  while (i < end) {
    if (s[i] == '#' && (i == start || s[i - 1] == ' ' || s[i - 1] == '\t')) {
      doc_push_span(doc, i, end - i, HL_COMMENT);
      break;
    }
    if (s[i] == '"' || s[i] == '\'') {
      uint32_t p = i;
      i = scan_string(s, i, end, s[i]);
      doc_push_span(doc, p, i - p, HL_STR);
      continue;
    }
    if (s[i] == '$') {
      uint32_t p = i++;
      if (i < end && s[i] == '{') {
        while (i < end && s[i] != '}') i++;
        if (i < end) i++;
      } else {
        while (i < end && is_alnum_u((unsigned char)s[i])) i++;
      }
      doc_push_span(doc, p, i - p, HL_TYPE);
      continue;
    }
    if ((s[i] == '&' && i + 1 < end && s[i + 1] == '&') ||
        (s[i] == '|' && i + 1 < end && s[i + 1] == '|')) {
      doc_push_span(doc, i, 2, HL_KW);
      i += 2;
      continue;
    }
    if (s[i] == '-' && (i == start || s[i - 1] == ' ' || s[i - 1] == '\t') && i + 1 < end &&
        (is_alpha_u((unsigned char)s[i + 1]) || s[i + 1] == '-')) {
      uint32_t p = i++;
      while (i < end && (is_alnum_u((unsigned char)s[i]) || s[i] == '-')) i++;
      doc_push_span(doc, p, i - p, HL_TYPE);
      continue;
    }
    if (is_digit_u((unsigned char)s[i]) &&
        (i == start || s[i - 1] == ' ' || s[i - 1] == '=' || s[i - 1] == '&')) {
      uint32_t p = i;
      i = scan_number(s, i, end);
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (is_alpha_u((unsigned char)s[i])) {
      uint32_t p = i;
      uint32_t len = 0;
      uint8_t kind = HL_PLAIN;
      while (i < end && (is_alnum_u((unsigned char)s[i]) || s[i] == '+' || s[i] == '-')) i++;
      len = i - p;
      if (word_in_list(s + p, len, KW_SH)) kind = HL_KW;
      else if (word_in_list(s + p, len, CMD_SH)) kind = HL_FUNC;
      doc_push_span(doc, p, len, kind);
      continue;
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

static void tokenize_json(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end) {
  uint32_t i = start;
  while (i < end) {
    if (s[i] == '"') {
      uint32_t p = i;
      uint32_t k = 0;
      i = scan_string(s, i, end, '"');
      k = i;
      while (k < end && (s[k] == ' ' || s[k] == '\t')) k++;
      doc_push_span(doc, p, i - p, (k < end && s[k] == ':') ? HL_FUNC : HL_STR);
      continue;
    }
    if (is_digit_u((unsigned char)s[i]) ||
        (s[i] == '-' && i + 1 < end && is_digit_u((unsigned char)s[i + 1]))) {
      uint32_t p = i;
      if (s[i] == '-') i++;
      i = scan_number(s, i, end);
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (is_alpha_u((unsigned char)s[i])) {
      uint32_t p = i;
      uint32_t len = 0;
      uint8_t kind = HL_PLAIN;
      while (i < end && is_alpha_u((unsigned char)s[i])) i++;
      len = i - p;
      if ((len == 4 && memcmp(s + p, "true", 4) == 0) ||
          (len == 5 && memcmp(s + p, "false", 5) == 0) ||
          (len == 4 && memcmp(s + p, "null", 4) == 0)) {
        kind = HL_KW;
      }
      doc_push_span(doc, p, len, kind);
      continue;
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

static void tokenize_xml(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end,
                         bool_t* in_comment) {
  uint32_t i = start;
  bool_t in_tag = FALSE;
  while (i < end) {
    if (*in_comment) {
      uint32_t p = i;
      while (i < end) {
        if (i + 2 < end && s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>') {
          i += 3;
          *in_comment = FALSE;
          break;
        }
        i++;
      }
      doc_push_span(doc, p, i - p, HL_COMMENT);
      continue;
    }
    if (i + 3 < end && memcmp(s + i, "<!--", 4) == 0) {
      *in_comment = TRUE;
      continue;
    }
    if (s[i] == '<') {
      uint32_t p = i++;
      if (i < end && (s[i] == '/' || s[i] == '?')) i++;
      while (i < end && (is_alnum_u((unsigned char)s[i]) || s[i] == '-' || s[i] == ':')) i++;
      doc_push_span(doc, p, i - p, HL_KW);
      in_tag = TRUE;
      continue;
    }
    if (in_tag) {
      if (s[i] == '>') {
        doc_push_span(doc, i, 1, HL_KW);
        i++;
        in_tag = FALSE;
        continue;
      }
      if (s[i] == '"' || s[i] == '\'') {
        uint32_t p = i;
        i = scan_string(s, i, end, s[i]);
        doc_push_span(doc, p, i - p, HL_STR);
        continue;
      }
      if (is_alpha_u((unsigned char)s[i])) {
        uint32_t p = i;
        while (i < end && (is_alnum_u((unsigned char)s[i]) || s[i] == '-' || s[i] == ':')) i++;
        doc_push_span(doc, p, i - p, HL_TYPE);
        continue;
      }
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

static void tokenize_diff(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end) {
  uint32_t len = end - start;
  if (len >= 3 && (memcmp(s + start, "+++", 3) == 0 || memcmp(s + start, "---", 3) == 0 ||
                   memcmp(s + start, "dif", 3) == 0 || memcmp(s + start, "ind", 3) == 0)) {
    doc_push_span(doc, start, len, HL_TYPE);
  } else if (len >= 2 && memcmp(s + start, "@@", 2) == 0) {
    doc_push_span(doc, start, len, HL_KW);
  } else if (s[start] == '+') {
    doc_push_span(doc, start, len, HL_STR);
  } else if (s[start] == '-') {
    doc_push_span(doc, start, len, HL_DEL);
  } else {
    doc_push_span(doc, start, len, HL_PLAIN);
  }
}

static void tokenize_yaml(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end) {
  uint32_t i = start;
  while (i < end && (s[i] == ' ' || s[i] == '\t')) i++;
  if (i > start) doc_push_span(doc, start, i - start, HL_PLAIN);
  if (i >= end) return;
  if (s[i] == '#' || s[i] == ';') {
    doc_push_span(doc, i, end - i, HL_COMMENT);
    return;
  }
  if (s[i] == '[') {
    doc_push_span(doc, i, end - i, HL_KW);
    return;
  }
  /* 检查行首 key: 或 key = */
  {
    uint32_t k = i;
    if (s[k] == '-' && k + 1 < end && s[k + 1] == ' ') {
      doc_push_span(doc, k, 2, HL_KW);
      i = k + 2;
      k = i;
    }
    while (k < end && (is_alnum_u((unsigned char)s[k]) || s[k] == '-' || s[k] == '.')) k++;
    if (k > i) {
      uint32_t m = k;
      while (m < end && (s[m] == ' ' || s[m] == '\t')) m++;
      if (m < end && (s[m] == ':' || s[m] == '=')) {
        doc_push_span(doc, i, k - i, HL_FUNC);
        doc_push_span(doc, k, m - k + 1, HL_PLAIN);
        i = m + 1;
      }
    }
  }
  while (i < end) {
    if (s[i] == '#' && (i == start || s[i - 1] == ' ' || s[i - 1] == '\t')) {
      doc_push_span(doc, i, end - i, HL_COMMENT);
      break;
    }
    if (s[i] == '"' || s[i] == '\'') {
      uint32_t p = i;
      i = scan_string(s, i, end, s[i]);
      doc_push_span(doc, p, i - p, HL_STR);
      continue;
    }
    if (is_digit_u((unsigned char)s[i])) {
      uint32_t p = i;
      i = scan_number(s, i, end);
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (is_alpha_u((unsigned char)s[i])) {
      uint32_t p = i;
      uint32_t len = 0;
      uint8_t kind = HL_PLAIN;
      while (i < end && is_alnum_u((unsigned char)s[i])) i++;
      len = i - p;
      if ((len == 4 && memcmp(s + p, "true", 4) == 0) ||
          (len == 5 && memcmp(s + p, "false", 5) == 0) ||
          (len == 4 && memcmp(s + p, "null", 4) == 0)) {
        kind = HL_KW;
      }
      doc_push_span(doc, p, len, kind);
      continue;
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

static void tokenize_css(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end,
                         bool_t* in_blk_comment) {
  uint32_t i = start;
  while (i < end) {
    if (*in_blk_comment) {
      uint32_t p = i;
      while (i < end) {
        if (s[i] == '*' && i + 1 < end && s[i + 1] == '/') {
          i += 2;
          *in_blk_comment = FALSE;
          break;
        }
        i++;
      }
      doc_push_span(doc, p, i - p, HL_COMMENT);
      continue;
    }
    if (s[i] == '/' && i + 1 < end && s[i + 1] == '*') {
      *in_blk_comment = TRUE;
      continue;
    }
    if (s[i] == '"' || s[i] == '\'') {
      uint32_t p = i;
      i = scan_string(s, i, end, s[i]);
      doc_push_span(doc, p, i - p, HL_STR);
      continue;
    }
    if (s[i] == '#' && i + 1 < end && is_hex_u((unsigned char)s[i + 1])) {
      uint32_t p = i++;
      while (i < end && is_hex_u((unsigned char)s[i])) i++;
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (is_digit_u((unsigned char)s[i])) {
      uint32_t p = i;
      i = scan_number(s, i, end);
      while (i < end && (is_alpha_u((unsigned char)s[i]) || s[i] == '%')) i++;
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (s[i] == '@') {
      uint32_t p = i++;
      while (i < end && (is_alnum_u((unsigned char)s[i]) || s[i] == '-')) i++;
      doc_push_span(doc, p, i - p, HL_KW);
      continue;
    }
    if (is_alpha_u((unsigned char)s[i]) || s[i] == '.') {
      uint32_t p = i;
      uint32_t k = 0;
      uint8_t kind = (s[i] == '.') ? HL_KW : HL_PLAIN;
      if (s[i] == '.') i++;
      while (i < end && (is_alnum_u((unsigned char)s[i]) || s[i] == '-')) i++;
      if (kind == HL_PLAIN) {
        k = i;
        while (k < end && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < end && s[k] == ':') kind = HL_FUNC;
      }
      doc_push_span(doc, p, i - p, kind);
      continue;
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

static void tokenize_sql(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end,
                         bool_t* in_blk_comment) {
  uint32_t i = start;
  while (i < end) {
    if (*in_blk_comment) {
      uint32_t p = i;
      while (i < end) {
        if (s[i] == '*' && i + 1 < end && s[i + 1] == '/') {
          i += 2;
          *in_blk_comment = FALSE;
          break;
        }
        i++;
      }
      doc_push_span(doc, p, i - p, HL_COMMENT);
      continue;
    }
    if (s[i] == '-' && i + 1 < end && s[i + 1] == '-') {
      doc_push_span(doc, i, end - i, HL_COMMENT);
      break;
    }
    if (s[i] == '/' && i + 1 < end && s[i + 1] == '*') {
      *in_blk_comment = TRUE;
      continue;
    }
    if (s[i] == '\'' || s[i] == '"') {
      uint32_t p = i;
      i = scan_string(s, i, end, s[i]);
      doc_push_span(doc, p, i - p, HL_STR);
      continue;
    }
    if (is_digit_u((unsigned char)s[i])) {
      uint32_t p = i;
      i = scan_number(s, i, end);
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (is_alpha_u((unsigned char)s[i])) {
      uint32_t p = i;
      uint32_t len = 0;
      uint32_t k = 0;
      uint8_t kind = HL_PLAIN;
      while (i < end && is_alnum_u((unsigned char)s[i])) i++;
      len = i - p;
      if (word_in_list_ci(s + p, len, KW_SQL)) {
        kind = HL_KW;
      } else {
        k = i;
        while (k < end && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < end && s[k] == '(') kind = HL_FUNC;
      }
      doc_push_span(doc, p, len, kind);
      continue;
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

static void tokenize_cmake(hl_doc_t* doc, const char* s, uint32_t start, uint32_t end) {
  uint32_t i = start;
  while (i < end) {
    if (s[i] == '#') {
      doc_push_span(doc, i, end - i, HL_COMMENT);
      break;
    }
    if (s[i] == '"' || s[i] == '\'') {
      uint32_t p = i;
      i = scan_string(s, i, end, s[i]);
      doc_push_span(doc, p, i - p, HL_STR);
      continue;
    }
    if (s[i] == '$' && i + 1 < end && (s[i + 1] == '{' || s[i + 1] == '(')) {
      char close = (s[i + 1] == '{') ? '}' : ')';
      uint32_t p = i;
      i += 2;
      while (i < end && s[i] != close) i++;
      if (i < end) i++;
      doc_push_span(doc, p, i - p, HL_TYPE);
      continue;
    }
    if (is_digit_u((unsigned char)s[i])) {
      uint32_t p = i;
      i = scan_number(s, i, end);
      doc_push_span(doc, p, i - p, HL_NUM);
      continue;
    }
    if (is_alpha_u((unsigned char)s[i])) {
      uint32_t p = i;
      uint32_t len = 0;
      uint32_t k = 0;
      uint8_t kind = HL_PLAIN;
      while (i < end && is_alnum_u((unsigned char)s[i])) i++;
      len = i - p;
      if (word_in_list(s + p, len, KW_CMAKE)) {
        kind = HL_KW;
      } else {
        k = i;
        while (k < end && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k < end && s[k] == '(') kind = HL_FUNC;
      }
      doc_push_span(doc, p, len, kind);
      continue;
    }
    {
      uint32_t p = i;
      i = next_utf8(s, i, end);
      doc_push_span(doc, p, i - p, HL_PLAIN);
    }
  }
}

hl_doc_t* hl_parse(const char* text, const char* lang) {
  hl_doc_t* doc = NULL;
  hl_lang_t lid = detect_lang(lang);
  uint32_t n = 0;
  uint32_t i = 0;
  bool_t in_blk_comment = FALSE;

  if (text == NULL) return NULL;
  doc = (hl_doc_t*)TKMEM_ZALLOC(hl_doc_t);
  if (doc == NULL) return NULL;
  doc->text = xstrdup(text);
  if (doc->text == NULL) {
    TKMEM_FREE(doc);
    return NULL;
  }
  if (lang != NULL && *lang != '\0') {
    size_t k = 0;
    for (k = 0; k < sizeof(doc->lang) - 1 && lang[k] != '\0'; k++) {
      if (lang[k] == ' ' || lang[k] == '\t' || lang[k] == '{') break;
      doc->lang[k] = lang[k];
    }
    doc->lang[k] = '\0';
  }

  n = (uint32_t)strlen(doc->text);
  while (n > 0 && (doc->text[n - 1] == '\n' || doc->text[n - 1] == '\r')) {
    doc->text[--n] = '\0';
  }

  while (i <= n) {
    uint32_t start = i;
    uint32_t end = i;
    while (end < n && doc->text[end] != '\n') end++;
    {
      uint32_t line_end = end;
      if (line_end > start && doc->text[line_end - 1] == '\r') line_end--;
      if (!doc_begin_line(doc)) break;
      if (line_end > start) {
        if (lid == HL_LANG_NONE) {
          doc_push_span(doc, start, line_end - start, HL_TERM);
        } else if (lid == HL_LANG_C || lid == HL_LANG_JS) {
          tokenize_c_js(doc, doc->text, start, line_end, lid, &in_blk_comment);
        } else if (lid == HL_LANG_PY) {
          tokenize_py(doc, doc->text, start, line_end);
        } else if (lid == HL_LANG_SH) {
          tokenize_sh(doc, doc->text, start, line_end);
        } else if (lid == HL_LANG_JSON) {
          tokenize_json(doc, doc->text, start, line_end);
        } else if (lid == HL_LANG_XML) {
          tokenize_xml(doc, doc->text, start, line_end, &in_blk_comment);
        } else if (lid == HL_LANG_DIFF) {
          tokenize_diff(doc, doc->text, start, line_end);
        } else if (lid == HL_LANG_YAML) {
          tokenize_yaml(doc, doc->text, start, line_end);
        } else if (lid == HL_LANG_CSS) {
          tokenize_css(doc, doc->text, start, line_end, &in_blk_comment);
        } else if (lid == HL_LANG_SQL) {
          tokenize_sql(doc, doc->text, start, line_end, &in_blk_comment);
        } else if (lid == HL_LANG_CMAKE) {
          tokenize_cmake(doc, doc->text, start, line_end);
        }
      }
    }
    if (end >= n) break;
    i = end + 1;
  }

  return doc;
}

hl_doc_t* hl_parse_tool_line(const char* status_mark, uint8_t status_kind, const char* tool,
                             const char* meta, const char* dur, const char* toggle) {
  hl_doc_t* doc = NULL;
  sb_t full;
  uint32_t off_status = 0, len_status = 0;
  uint32_t off_tool = 0, len_tool = 0;
  uint32_t off_sep1 = 0, len_sep1 = 0;
  uint32_t off_meta = 0, len_meta = 0;
  uint32_t off_dur = 0, len_dur = 0;
  uint32_t off_tog = 0, len_tog = 0;
  bool_t is_sh = FALSE;

  sb_init(&full);
  if (status_mark != NULL && *status_mark != '\0') {
    off_status = (uint32_t)full.len;
    sb_append(&full, status_mark);
    len_status = (uint32_t)full.len - off_status;
    sb_append_char(&full, ' ');
  }
  off_tool = (uint32_t)full.len;
  sb_append(&full, tool == NULL ? "Tool" : tool);
  len_tool = (uint32_t)full.len - off_tool;

  if (meta != NULL && *meta != '\0') {
    off_sep1 = (uint32_t)full.len;
    sb_append(&full, " \xc2\xb7 ");
    len_sep1 = (uint32_t)full.len - off_sep1;
    off_meta = (uint32_t)full.len;
    sb_append(&full, meta);
    len_meta = (uint32_t)full.len - off_meta;
  }
  if (dur != NULL && *dur != '\0') {
    off_dur = (uint32_t)full.len;
    sb_append(&full, " \xc2\xb7 ");
    sb_append(&full, dur);
    len_dur = (uint32_t)full.len - off_dur;
  }
  if (toggle != NULL && *toggle != '\0') {
    off_tog = (uint32_t)full.len;
    sb_append(&full, "  ");
    sb_append(&full, toggle);
    len_tog = (uint32_t)full.len - off_tog;
  }

  doc = (hl_doc_t*)TKMEM_ZALLOC(hl_doc_t);
  if (doc == NULL) {
    sb_free(&full);
    return NULL;
  }
  doc->text = xstrdup(sb_str(&full));
  sb_free(&full);
  if (doc->text == NULL || !doc_begin_line(doc)) {
    hl_doc_free(doc);
    return NULL;
  }

  if (len_status > 0) {
    doc_push_span(doc, off_status, len_status, status_kind);
    doc_push_span(doc, off_status + len_status, 1, HL_PLAIN);
  }
  if (len_tool > 0) {
    doc_push_span(doc, off_tool, len_tool, HL_ACCENT);
  }
  if (len_sep1 > 0) {
    doc_push_span(doc, off_sep1, len_sep1, HL_COMMENT);
  }
  if (len_meta > 0) {
    if (tool != NULL && (tk_str_eq(tool, "bash") || tk_str_eq(tool, "shell") ||
                         tk_str_eq(tool, "exec") || tk_str_eq(tool, "sh"))) {
      is_sh = TRUE;
    }
    if (is_sh) {
      tokenize_sh(doc, doc->text, off_meta, off_meta + len_meta);
    } else {
      doc_push_span(doc, off_meta, len_meta, HL_TYPE);
    }
  }
  if (len_dur > 0) {
    doc_push_span(doc, off_dur, len_dur, HL_COMMENT);
  }
  if (len_tog > 0) {
    doc_push_span(doc, off_tog, len_tog, HL_COMMENT);
  }
  return doc;
}

void hl_doc_free(hl_doc_t* doc) {
  if (doc == NULL) return;
  TKMEM_FREE(doc->text);
  TKMEM_FREE(doc->spans);
  TKMEM_FREE(doc->lines);
  TKMEM_FREE(doc);
}

color_t hl_color(uint8_t kind) {
  switch (kind) {
    case HL_KW:
      return color_init(0xC6, 0x78, 0xDD, 0xFF); /* 紫红 */
    case HL_TYPE:
      return color_init(0x56, 0xB6, 0xC2, 0xFF); /* 青色 */
    case HL_FUNC:
      return color_init(0x61, 0xAF, 0xEF, 0xFF); /* 亮蓝 */
    case HL_STR:
      return color_init(0x98, 0xC3, 0x79, 0xFF); /* 翠绿 */
    case HL_NUM:
      return color_init(0xD1, 0x9A, 0x66, 0xFF); /* 暖橙 */
    case HL_COMMENT:
      return color_init(0x7A, 0x84, 0x90, 0xFF); /* 灰绿 */
    case HL_TERM:
      return color_init(0x89, 0xC9, 0x8E, 0xFF); /* 柔和终端绿 */
    case HL_DEL:
      return color_init(0xE0, 0x6C, 0x75, 0xFF); /* 柔红 */
    case HL_ACCENT:
      return color_init(0xDF, 0x7D, 0xBB, 0xFF); /* 品红 */
    case HL_BRIGHT:
      return color_init(0xF5, 0xF5, 0xF5, 0xFF); /* 亮白 */
    case HL_PLAIN:
    default:
      return color_init(0xDC, 0xDC, 0xDC, 0xFF); /* 浅灰 */
  }
}
