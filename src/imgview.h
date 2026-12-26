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

/** 查询缓存里是否已有这张图片（不触发磁盘读取）。 */
bool_t img_cache_has(const char* path);

/** 供 WASM 端把浏览器原生解码后的 ImageCache ID 直接注册进缩略图缓存（零像素拷贝）。 */
bool_t img_cache_put_web_handle(const char* key, int32_t web_id, int32_t w, int32_t h);

/** 从一段文本里扫出图片文件路径（末尾是 .png/.jpg/.jpeg/.gif/.bmp/.webp），
 *  require_exists=TRUE 时仅收本机磁盘存在的文件；FALSE 时用于远端/网页端按路径异步拉取。 */
int32_t img_collect_from_text_ex(const char* text, const char* base_dir, sb_t* out, int32_t max_add,
                                 bool_t require_exists);

/** 从一段文本里扫出图片文件路径（末尾是 .png/.jpg/.jpeg/.gif/.bmp 且磁盘上真有），
 *  一行一个绝对路径追加到 out；base_dir 用于解析相对路径（可为 NULL）。
 *  最多加 max_add 个（<=0 用默认 12）。返回新加的个数。 */
int32_t img_collect_from_text(const char* text, const char* base_dir, sb_t* out, int32_t max_add);

/** 从 pi 的消息 content 里收集图片；require_exists=FALSE 用于远端/网页端。 */
int32_t img_collect_from_content_ex(cJSON* content, const char* base_dir, sb_t* out,
                                    bool_t require_exists);

/** 从 pi 的消息 content（纯文本或 content block 数组）里收集图片：
 *  文本里的图片路径 + type=image 的 base64 块（解码存到 app_state_dir()/images/ 后给路径）。
 *  一行一个绝对路径追加到 out。返回新加的个数。 */
int32_t img_collect_from_content(cJSON* content, const char* base_dir, sb_t* out);

/** 解码一段 base64 文本（返回 TKMEM 分配字节缓冲，调用方 TKMEM_FREE）。 */
uint8_t* img_base64_decode(const char* s, int32_t* out_len);

/** 根据 MIME 类型返回图片扩展名（含前导点，未知返回 NULL）。 */
const char* img_mime_to_ext(const char* mime);

/** sb_t 里有没有某一行 == path（给去重用）。 */
bool_t img_list_has(const sb_t* list, const char* path);

#endif /*PIGUI_IMGVIEW_H*/
