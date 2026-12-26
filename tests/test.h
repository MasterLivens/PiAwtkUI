/**
 * \file test.h
 * \brief 无 GUI 单元测试用的小断言与临时环境工具。
 */
#ifndef PIGUI_TEST_H
#define PIGUI_TEST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "awtk.h"
#include "util.h"

extern int g_tests_run;
extern int g_tests_failed;

#define TEST_ASSERT(cond)                                                          \
  do {                                                                             \
    g_tests_run++;                                                                 \
    if (!(cond)) {                                                                 \
      g_tests_failed++;                                                            \
      fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
    }                                                                              \
  } while (0)

#define TEST_ASSERT_TRUE(cond) TEST_ASSERT((cond) != 0)
#define TEST_ASSERT_FALSE(cond) TEST_ASSERT((cond) == 0)
#define TEST_ASSERT_NULL(p) TEST_ASSERT((p) == NULL)
#define TEST_ASSERT_NOT_NULL(p) TEST_ASSERT((p) != NULL)

#define TEST_ASSERT_INT_EQ(actual, expected)                                       \
  do {                                                                             \
    long long _a = (long long)(actual);                                            \
    long long _e = (long long)(expected);                                          \
    g_tests_run++;                                                                 \
    if (_a != _e) {                                                                \
      g_tests_failed++;                                                            \
      fprintf(stderr, "  FAIL %s:%d: %s == %s (%lld != %lld)\n", __FILE__,         \
              __LINE__, #actual, #expected, _a, _e);                               \
    }                                                                              \
  } while (0)

#define TEST_ASSERT_STR_EQ(actual, expected)                                       \
  do {                                                                             \
    const char* _a = (actual);                                                     \
    const char* _e = (expected);                                                   \
    g_tests_run++;                                                                 \
    if (_a == NULL || _e == NULL || strcmp(_a, _e) != 0) {                         \
      g_tests_failed++;                                                            \
      fprintf(stderr, "  FAIL %s:%d: %s == %s (got %s)\n", __FILE__, __LINE__,     \
              #actual, #expected, _a == NULL ? "(null)" : _a);                     \
    }                                                                              \
  } while (0)

#define TEST_ASSERT_STR_CONTAINS(haystack, needle)                                 \
  do {                                                                             \
    const char* _h = (haystack);                                                   \
    const char* _n = (needle);                                                     \
    g_tests_run++;                                                                 \
    if (_h == NULL || _n == NULL || strstr(_h, _n) == NULL) {                      \
      g_tests_failed++;                                                            \
      fprintf(stderr, "  FAIL %s:%d: \"%s\" does not contain \"%s\"\n", __FILE__,  \
              __LINE__, _h == NULL ? "(null)" : _h, _n == NULL ? "(null)" : _n);   \
    }                                                                              \
  } while (0)

/** 测试自己的临时目录（首次调用时创建，结束时会递归清理）。 */
const char* test_temp_dir(void);
/** 临时目录下的一个路径（返回静态缓冲区，下一次调用会覆盖）。 */
const char* test_temp_path(const char* name);
void test_temp_cleanup(void);

/** 环境变量备份/恢复：take 返回当前值（可能 NULL），restore 负责释放。 */
char* test_env_take(const char* name);
void test_env_set(const char* name, const char* value);
void test_env_restore(const char* name, char* old_value);

void test_util(void);
void test_pi_launch(void);
void test_installer(void);
void test_app_log(void);
void test_image_viewer(void);
void test_imgview(void);
void test_platform(void);
void test_session_route(void);
void test_mention(void);
void test_updater(void);
void test_crypto(void);
void test_ws(void);

#endif /*PIGUI_TEST_H*/
