/**
 * \file imgview.h
 * \brief 聊天里的图片缩略图 / 图片查看器公用的小工具：读图缓存 + 等比缩放绘制 + 从文本里找图片。
 */
#ifndef PIGUI_IMGVIEW_H
#define PIGUI_IMGVIEW_H

#include "awtk.h"
#include "util.h"
#include <cJSON.h>

/**
 * 按文件路径加载图片（带缓存，按路径去重；同时把宽高带出去）。
 * 失败（不是图片/文件没了/格式不支持）返回 NULL。返回的 bitmap 归缓存所有，调用方别释放。
 */
bitmap_t* img_file_bitmap(const char* path, int32_t* out_w, int32_t* out_h);

/**
 * 单独加载一份图片（不进共享缓存，全分辨率），返回的 bitmap 归调用方所有，
 * 用完必须 bitmap_destroy()。给图片查看器用：查看器开着的时候聊天还在刷新缩略图，
 * 不能把缓存里的 bitmap 指针一直攥在手里（缓存淘汰会把它 bitmap_destroy 掉）。
 * 失败返回 NULL。
 */
bitmap_t* img_load_owned(const char* path, int32_t* out_w, int32_t* out_h);

/**
 * 把 bitmap 等比缩放画进 (x, y, w, h) 这个矩形里（居中）。
 * upscale=FALSE 时小图不放大（缩略图用）。
 */
void img_draw_fit(canvas_t* c, bitmap_t* bmp, int32_t x, int32_t y, int32_t w, int32_t h,
                  bool_t upscale);

/** 从一段文本里扫出图片文件路径（末尾是 .png/.jpg/.jpeg/.gif/.bmp 且磁盘上真有），
 *  一行一个绝对路径追加到 out；base_dir 用于解析相对路径（可为 NULL）。
 *  最多加 max_add 个（<=0 用默认 12）。返回新加的个数。 */
int32_t img_collect_from_text(const char* text, const char* base_dir, sb_t* out, int32_t max_add);

/** 从 pi 的消息 content（纯文本或 content block 数组）里收集图片：
 *  文本里的图片路径 + type=image 的 base64 块（解码存到 app_state_dir()/images/ 后给路径）。
 *  一行一个绝对路径追加到 out。返回新加的个数。 */
int32_t img_collect_from_content(cJSON* content, const char* base_dir, sb_t* out);

/** sb_t 里有没有某一行 == path（给去重用）。 */
bool_t img_list_has(const sb_t* list, const char* path);

#endif /*PIGUI_IMGVIEW_H*/
