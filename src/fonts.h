/**
 * \file fonts.h
 * \brief 字体覆盖检测 + 把系统字体文件注册进 AWTK 的 font_manager。
 *
 * AWTK 的 stb 字体加载器只会用一种字体画一个控件，缺字形就画成空白（看起来就是“乱码”）。
 * 这里自己解析 TTF/TTC 的 cmap，判断某个字符能不能画；缺字形时从系统字体目录里
 * 找覆盖最广的字体，用 font_stb_create + font_manager_add_font 注册成 "sys"/"syms"。
 */
#ifndef PIGUI_FONTS_H
#define PIGUI_FONTS_H

#include "awtk.h"
#include "util.h"

/** 一个字体文件的字形覆盖（自己解析 cmap，支持 ttf/otf/ttc）。 */
typedef struct _font_cov font_cov_t;

font_cov_t* font_cov_open(const char* path);
void font_cov_close(font_cov_t* fc);
/** 把 cmap 覆盖收成小区间表并放掉整份字体字节（回退链常驻，不然每张字体存两遍） */
void font_cov_shrink(font_cov_t* fc);
bool_t font_cov_has(font_cov_t* fc, uint32_t cp);
/** 文本里有多少码点这个字体能画（按字符数）。 */
int32_t font_cov_covered(font_cov_t* fc, const char* utf8);
/** 文本里有多少码点这个字体画不出来。 */
int32_t font_cov_missing(font_cov_t* fc, const char* utf8);
/** 该字体自己的信息（文件名/覆盖统计），用于日志。 */
const char* font_cov_path(font_cov_t* fc);

typedef struct _fonts_info {
  char ui_name[32];   /* 正文用字体名（"default" 或注册进来的 "sys"） */
  char sym_name[32];  /* 符号用字体名（"" 表示没有额外符号字体） */
  char mono_name[32]; /* 等宽字体名（"mono"） */
  char mono_cjk_name[32]; /* 等宽且含中日韩的字体名（可能为空） */
  char emoji_name[32];    /* emoji 字体名（"" 表示没找到 emoji 字体） */
  char color_name[32];    /* 彩色 emoji 字体名（"" 表示只有黑白 emoji） */
  char ui_file[MAX_PATH + 1];
  char mono_file[MAX_PATH + 1];
  char mono_cjk_file[MAX_PATH + 1];
  char sym_file[MAX_PATH + 1];
  char emoji_file[MAX_PATH + 1];
  char bold_name[32];
  char bold_mono_name[32];
  char bold_file[MAX_PATH + 1];
  char bold_mono_file[MAX_PATH + 1];
  bool_t has_bold;
  bool_t ui_installed; /* TRUE = 用了系统字体（覆盖比内置的好） */
  int32_t ui_cov;
  int32_t ui_total;
  int32_t bundled_cov; /* 内置 default 字体的覆盖数，用于对比 */
} fonts_info_t;

/** 扫描系统字体目录，注册更宽的字体；幂等，启动时调一次。 */
const fonts_info_t* fonts_install(const char* res_root);
const fonts_info_t* fonts_info(void);

/** 当前正文字体名（给样式/控件用）。 */
const char* fonts_ui_font(void);
/** 当前符号字体名，可能为 NULL。 */
const char* fonts_sym_font(void);
/** 等宽且含中日韩的字体名（代码块用），可能为 NULL。 */
const char* fonts_mono_cjk_font(void);

/** 文本能否被等宽字体完整画出来（决定代码块用 mono 还是正文字体）。 */
bool_t fonts_mono_covers(const char* utf8);
/** 文本能否被正文字体完整画出来。 */
bool_t fonts_ui_covers(const char* utf8);
/** 文本能否被符号字体（syms）完整画出来。 */
bool_t fonts_sym_covers(const char* utf8);
/** 文本能否被“正文 + 符号 + 等宽”三者合起来画出来。 */
bool_t fonts_text_covers(const char* utf8);

/**
 * 把画不出来的字符去掉（或换成近似 ASCII），避免界面上出现空白/方框。
 * 只影响显示，不改发送给 pi 的内容。
 */
void fonts_sanitize(const char* in, sb_t* out);

/** 开发用：打印文本里每个码点对各字体的覆盖情况（PIGUI_PROBE）。 */
void fonts_probe(const char* text);

#endif /*PIGUI_FONTS_H*/
