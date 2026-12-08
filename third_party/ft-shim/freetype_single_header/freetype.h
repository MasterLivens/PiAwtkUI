/* 转接头：AWTK 的 font_loader 里写的是
 *     #include "freetype_single_header/freetype.h"
 * 原本命中 3rd/freetype_single_header 里那份 2013 年的 FreeType 2.4.11 amalgamation。
 * 本文件（配合 cmake 的 AWTK_FREETYPE_SHIM，把本目录排在 3rd 之前）把同一个 include
 * 名字转到外部的新版 FreeType 公开头文件。
 *
 * 这样 AWTK 源码一行不用改，就能用 third_party/freetype（2.13.3）。
 * 新版才有 FT_Get_Color_Glyph_Layer / FT_Palette_Select（彩色 emoji 要用）。 */
#ifndef PIGUI_FREETYPE_SHIM_H
#define PIGUI_FREETYPE_SHIM_H

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_IMAGE_H
#include FT_TYPES_H
#include FT_OUTLINE_H
#include FT_SIZES_H
#include FT_MODULE_H
#include FT_BBOX_H
#include FT_BITMAP_H
#include FT_COLOR_H
#include FT_TRIGONOMETRY_H
#include FT_ERRORS_H

#endif /*PIGUI_FREETYPE_SHIM_H*/
