/**
 * \file i18n.h
 * \brief 界面语言（多语言）：**代码里写的英文就是 key**，其它语言查 res/i18n/<代码>.txt。
 *
 * 例：代码里 `TR("Open")`，`res/i18n/zh.txt` 里写 `Open=打开`。
 * 缺一条翻译就显示英文原文（不会出空串、不会出乱码），所以加界面文案不会先把其它语言弄坏。
 * 翻译文件一行一条：`英文key=译文`；`#` 开头是注释；译文里用 \n 表示换行。
 * 表由 tools/gen_i18n.py 生成（那里维护所有语言的对照）。
 */
#ifndef PIGUI_I18N_H
#define PIGUI_I18N_H

#include "awtk.h"

/** 代码里用这个取文案（key = 英文原文）。 */
#define TR(s) i18n_tr(s)

typedef struct _lang_info {
  const char* code;    /* 语言代码：zh / en / ja / ... */
  const char* native;  /* 这个语言自己叫什么（选择列表里显示这个） */
  const char* english; /* 英文名（括号里的提示） */
} lang_info_t;

/** 支持的语言表。 */
const lang_info_t* i18n_langs(int32_t* n);
const lang_info_t* i18n_lang_info(const char* code);
/** 按界面上显示的名字（"English (en)"）反查语言。 */
const lang_info_t* i18n_lang_by_label(const char* label);
/** 列表里显示的名字，例：English (en)。返回静态缓冲区，下次调用会覆盖。 */
const char* i18n_lang_label(const lang_info_t* l);
/** 当前语言的显示名字（上面那个的便捷版）。 */
const char* i18n_current_label(void);

/** 当前语言代码（"en" = 不翻译，key 本身就是英文）。 */
const char* i18n_lang(void);

/**
 * 换语言。en 永远成功（就是 key 本身）；其它语言要 res/i18n/<代码>.txt 在，
 * 文件不在就不换（返回 FALSE），调用方决定要不要退回英文。
 */
bool_t i18n_set_lang(const char* code);

/** 换完顺手存到 %LOCALAPPDATA%/piGui/lang.txt（下次启动照用）。 */
bool_t i18n_set_and_save_lang(const char* code);

/** 这台机器的系统界面语言（"zh"/"ja"/…）；认不出就 "en"。 */
const char* i18n_system_lang(void);

/**
 * 启动时调：优先 PIGUI_LANG，其次 lang.txt，最后系统界面语言；然后加载那份表。
 * 加载不到表就退回英文。
 */
void i18n_init(const char* res_root);

/** 英文 key -> 当前语言；没翻译就原样返回传进来的指针。 */
const char* i18n_tr(const char* key);

/** 是不是拉丁/西里尔那种长单词语言（左侧竖栏要宽一点才放得下）。 */
bool_t i18n_wide_words(void);

/** 已加载的词条数（打日志用）。 */
int32_t i18n_entry_count(void);

#endif /*PIGUI_I18N_H*/
