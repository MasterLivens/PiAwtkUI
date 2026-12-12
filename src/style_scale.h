/**
 * \file style_scale.h
 * \brief 运行时行距缩放：不换主题，改控件自己的样式。
 *
 * 字号不在这里：样式里的字号是 100% 基准像素，放大全走 AWTK 原生的
 * system_info()->font_scale（app.c 的 scale_compute 里设）。
 * 样式里只有 line_gap（行距）不吃 font_scale，需要在这里按比例覆盖。
 *
 * 换主题（assets_manager_set_theme）会 assets_manager_clear_all_cache()：
 * 样式数据被释放、font_manager 还会上门 unload_all 把注册的字体摘掉，
 * 而界面上活着的控件手里全是旧样式里的指针 —— 不停缩放必崩（实测 20 多次必崩）。
 * 所以这里按“样式名 → 主题里的原始字号/行距”记一张表，
 * 再往每个控件身上覆盖按比例算出来的值（widget_set_style_int 会给控件建自己的 mutable 样式，
 * 随控件销毁一起释放，不碰主题、不碰缓存）。
 */
#ifndef PIGUI_STYLE_SCALE_H
#define PIGUI_STYLE_SCALE_H

#include "awtk.h"

BEGIN_C_DECLS

/** 设置当前比例（屏幕 DPI × 用户倍数）。 */
void style_scale_set(float scale);

/** 按当前比例换算一个原始值（四舍五入，最小 1）。用于行距这种像素量。 */
int32_t style_scale_value(int32_t orig);

/** 处理一个控件：记下原始行距（第一次）并覆盖成缩放后的值。 */
void style_scale_visit(widget_t* w);

/** 整棵树来一遍（含 root 自己）。 */
void style_scale_apply_tree(widget_t* root);

/** 打印整棵树上每个控件当前的字号（磅）/行距（PIGUI_SCALE_DEBUG=1 才干活），排查"改了没生效"用。 */
void style_scale_dump(widget_t* root);

END_C_DECLS

#endif /*PIGUI_STYLE_SCALE_H*/
