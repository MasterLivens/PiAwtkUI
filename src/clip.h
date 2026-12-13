#ifndef CLIP_H
#define CLIP_H

#include "awtk.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @method clip_temp_dir
 * 粘贴图片的临时目录（不存在就创建）。默认 `%TEMP%\piGui`，可用 `PIGUI_PASTE_DIR` 覆盖。
 * @return 目录（UTF-8，进程内常驻）
 */
const char* clip_temp_dir(void);

/**
 * @method clip_clean_temp
 * 删掉临时目录里 `paste-` 开头且超过 n 天没动的文件（只碰自己生成的那些）。
 * @param n 天数
 */
void clip_clean_temp(int32_t n);

/**
 * @method clip_has_attachment
 * 剪贴板里有没有能当附件的东西（文件或图片）。用来决定 Ctrl+V 是贴附件还是贴文字。
 * @return 有则 TRUE
 */
bool_t clip_has_attachment(void);

/**
 * @method clip_paste
 * 取剪贴板里的附件路径：
 * - 复制的是文件（资源管理器复制、CF_HDROP）：直接给原路径；
 * - 复制的是图片（截图、CF_DIB/CF_DIBV5/CF_BITMAP，只在内存里没有文件）：
 *   存成临时 PNG，给那个文件的路径。
 * @param out 输出：TKMEM_ALLOC 的字符串数组（每项 TKMEM_FREE，数组本身也 TKMEM_FREE）
 * @return 路径个数（0 表示剪贴板里没有附件，此时调用方应当按普通文本粘贴处理）
 */
int32_t clip_paste(char*** out);

/**
 * @method clip_paste_to
 * 同 clip_paste，但把剪贴板里的图片与文件保存到 dst_dir（例如 pi 会话目录下的 attachments/），
 * 避免放进系统临时目录后历史文件丢失。dst_dir 为 NULL 时退回 clip_temp_dir()。
 */
int32_t clip_paste_to(const char* dst_dir, char*** out);

/**
 * @method clip_pick
 * 弹系统文件选择框（支持多选），返回选中的路径。
 * @param init_dir 初始目录（可为 NULL）
 * @param out 输出数组，同 clip_paste
 * @return 路径个数
 */
int32_t clip_pick(const char* init_dir, char*** out);

/**
 * @method clip_set_text_utf8
 * 把 UTF-8 文本写进系统剪贴板。Windows 走 CF_UNICODETEXT（不写 CF_TEXT，否则中文乱码）。
 * @param utf8 要写的文本（NUL 结尾）
 * @return 成功则 TRUE
 */
bool_t clip_set_text_utf8(const char* utf8);

#ifdef __cplusplus
}
#endif

#endif /*CLIP_H*/
