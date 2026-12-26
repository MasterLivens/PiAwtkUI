/**
 * \file qrcode.h
 * \brief 轻量纯 C ISO/IEC 18004 二维码编码器（Byte 模式，EC Level M，Version 1..10，零外部依赖）。
 */
#ifndef PIGUI_QRCODE_H
#define PIGUI_QRCODE_H

#include "tkc/types_def.h"

#define PIGUI_QR_MAX_SIZE 57 /* Version 10 = 57x57 modules */

typedef struct _pigui_qr_t {
  int32_t size;
  uint8_t modules[PIGUI_QR_MAX_SIZE * PIGUI_QR_MAX_SIZE]; /* 1 = dark, 0 = light */
} pigui_qr_t;

/**
 * \brief 将 UTF-8 文本编码为 QR 矩阵（EC Level M，最长 213 字节）。
 */
bool_t pigui_qr_encode(const char* text, pigui_qr_t* out);

/**
 * \brief 查询 (x, y) 模块是否为黑点（越界返回 FALSE）。
 */
bool_t pigui_qr_get(const pigui_qr_t* qr, int32_t x, int32_t y);

#endif /* PIGUI_QRCODE_H */
