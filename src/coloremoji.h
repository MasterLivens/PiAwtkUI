/**
 * \file coloremoji.h
 * \brief 彩色 emoji：COLRv0（图层轮廓 + CPAL 调色板）合成 RGBA 位图，交给 AWTK 画。
 *
 * 字体是一张 COLRv0 的 emoji 字体（res/assets/default/raw/fonts/twemoji.ttf）。
 * 光栅化用 third_party/freetype（新版 FreeType；AWTK 自带的 2.4.11 没有
 * FT_Get_Color_Glyph_Layer / FT_Palette_Select）。
 *
 * 产出的字模是 GLYPH_FMT_RGBA（预乘 alpha），由 awtk 的
 * third_party/awtk-rgba-glyph.patch 里那条 RGBA 绘制路径画。
 * 系统自带的 Segoe UI Emoji 是 COLRv1（FreeType 2.12 起不再提供 COLRv1 接口），
 * 所以它只能当黑白轮廓用，彩色靠这张字体。
 */
#ifndef PIGUI_COLOR_EMOJI_H
#define PIGUI_COLOR_EMOJI_H

#include "awtk.h"
#include "fonts.h"

#define CE_EMOJI_NAME "piColorEmoji"

/** 载入彩色 emoji 字体（内部常驻）。失败返回 FALSE，界面上退回黑白 emoji。 */
bool_t ce_init(const char* font_path);

/** 这一版能不能上真彩色 emoji：软件渲染那条路（AGGE）只认 8 位 alpha，
    GLYPH_FMT_RGBA 的彩色字模画不出来，所以软件渲染版直接不上这条路。 */
bool_t ce_supported(void);

/** 彩色 emoji 是否可用。 */
bool_t ce_ready(void);

/** 回退链用的常驻 font_t（不可用返回 NULL）。 */
font_t* ce_font(void);

/** 这张字体的 cmap 覆盖（给回退链/缺字检测用），不可用返回 NULL。 */
font_cov_t* ce_cov(void);

/** 这个码点是否该用彩色 emoji 画（只接 emoji，不抢普通符号/文字）。 */
bool_t ce_accept(uint32_t cp);

const char* ce_file(void);
int32_t ce_cached(void);

#endif /*PIGUI_COLOR_EMOJI_H*/
