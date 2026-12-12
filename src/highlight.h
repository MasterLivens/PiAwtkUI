/**
 * \file highlight.h
 * \brief 轻量级代码块与工具行词法着色器（零外部依赖，供 chat.c 自绘使用）。
 */
#ifndef PIGUI_HIGHLIGHT_H
#define PIGUI_HIGHLIGHT_H

#include "awtk.h"

typedef enum _hl_tok_kind_t {
  HL_PLAIN = 0, /* 普通文本/标点        #DCDCDC */
  HL_KW,        /* 关键字 / 布尔        #C678DD */
  HL_TYPE,      /* 类型 / 预处理 / 参数 #56B6C2 */
  HL_FUNC,      /* 函数名 / 命令 / 键名 #61AFEF */
  HL_STR,       /* 字符串 / diff +行    #98C379 */
  HL_NUM,       /* 数字 / 十六进制      #D19A66 */
  HL_COMMENT,   /* 注释 / 弱化辅助      #7A8490 */
  HL_TERM,      /* 无语言输出/终端绿    #89C98E */
  HL_DEL,       /* diff -行 / 错误      #E06C75 */
  HL_ACCENT,    /* 品红强调 / 行内代码  #DF7DBB */
  HL_BRIGHT,    /* 亮白（粗体/强调）    #F5F5F5 */
  HL_KIND_N
} hl_tok_kind_t;

typedef struct _hl_span_t {
  uint32_t off; /* 在 doc->text 中的字节偏移 */
  uint32_t len; /* 字节长度 */
  uint8_t kind; /* hl_tok_kind_t */
} hl_span_t;

typedef struct _hl_line_t {
  uint32_t first; /* 本行首 span 在 doc->spans 中的下标 */
  uint32_t count; /* 本行 span 个数 */
} hl_line_t;

typedef struct _hl_doc_t {
  char* text;
  char lang[24];
  hl_span_t* spans;
  uint32_t n_spans;
  uint32_t cap_spans;
  hl_line_t* lines;
  uint32_t n_lines;
  uint32_t cap_lines;
} hl_doc_t;

/** 解析代码文本（支持 C/C++/Java/Go/Rust、JS/TS、Python、Shell、JSON、XML、Diff、YAML/TOML/INI、CSS、SQL、CMake/Make）。 */
hl_doc_t* hl_parse(const char* text, const char* lang);

/** 为 IT_TOOL 摘要行生成着色文档（bash/shell 命令走 bash 语法高亮，其他工具高亮工具名与路径）。 */
hl_doc_t* hl_parse_tool_line(const char* status_mark, uint8_t status_kind, const char* tool,
                             const char* meta, const char* dur, const char* toggle);

/** 释放 hl_parse / hl_parse_tool_line 返回的文档对象。 */
void hl_doc_free(hl_doc_t* doc);

/** 取各 token 类型对应的深色主题颜色。 */
color_t hl_color(uint8_t kind);

#endif /* PIGUI_HIGHLIGHT_H */
