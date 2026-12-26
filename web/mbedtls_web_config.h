/* 最小 mbedtls 配置：仅启用 PIGUI2 安全层所需的 HMAC-SHA256 与 AES-256-GCM */
#ifndef PIGUI_MBEDTLS_WEB_CONFIG_H
#define PIGUI_MBEDTLS_WEB_CONFIG_H

#define MBEDTLS_AES_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_GCM_C
#define MBEDTLS_MD_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_PLATFORM_C

#include "mbedtls/check_config.h"

#endif /* PIGUI_MBEDTLS_WEB_CONFIG_H */
