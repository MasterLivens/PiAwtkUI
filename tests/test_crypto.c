/**
 * \file test_crypto.c
 * \brief 加密通道基础原语测试（HMAC-SHA256 / AES-256-GCM / 随机数）。
 */
#include "test.h"
#include "tkc/crypto.h"

void test_crypto(void) {
  uint8_t mac[32];
  const uint8_t key[32] = {0x11, 0x22, 0x33, 0x44};
  const uint8_t nonce[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  const uint8_t aad[4] = {0, 0, 0, 20};
  const char* msg = "hello encrypted remote";
  uint8_t ct[64];
  uint8_t pt[64];
  uint8_t tag[16];
  uint8_t bad_tag[16];
  uint8_t rnd1[16];
  uint8_t rnd2[16];
  uint32_t len = (uint32_t)strlen(msg);

  TEST_ASSERT_INT_EQ(tk_crypto_hmac_sha256((const uint8_t*)"key", 3,
                                           (const uint8_t*)"The quick brown fox jumps over the lazy dog",
                                           43, mac), RET_OK);
  {
    static const char* expect_hex =
        "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8";
    int i;
    for (i = 0; i < 32; i++) {
      char b[3];
      tk_snprintf(b, sizeof(b), "%02x", mac[i]);
      TEST_ASSERT(strncmp(b, expect_hex + i * 2, 2) == 0);
    }
  }

  TEST_ASSERT_INT_EQ(tk_crypto_aes_gcm_encrypt(key, nonce, aad, sizeof(aad),
                                               (const uint8_t*)msg, len, ct, tag), RET_OK);
  TEST_ASSERT_INT_EQ(tk_crypto_aes_gcm_decrypt(key, nonce, aad, sizeof(aad), ct, len, tag, pt),
                     RET_OK);
  pt[len] = '\0';
  TEST_ASSERT_STR_EQ((const char*)pt, msg);

  memcpy(bad_tag, tag, sizeof(tag));
  bad_tag[0] ^= 0x01;
  TEST_ASSERT(tk_crypto_aes_gcm_decrypt(key, nonce, aad, sizeof(aad), ct, len, bad_tag, pt) !=
              RET_OK);

  TEST_ASSERT_INT_EQ(tk_crypto_random(rnd1, sizeof(rnd1)), RET_OK);
  TEST_ASSERT_INT_EQ(tk_crypto_random(rnd2, sizeof(rnd2)), RET_OK);
  TEST_ASSERT(memcmp(rnd1, rnd2, sizeof(rnd1)) != 0);
}
