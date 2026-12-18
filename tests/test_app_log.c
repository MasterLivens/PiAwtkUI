/**
 * \file test_app_log.c
 * \brief app_log.c：日志文件写入、路径与刷新。
 */
#include "test.h"
#include "app_log.h"

void test_app_log(void) {
  const char* path = app_log_path();
  TEST_ASSERT_NOT_NULL(path);
  TEST_ASSERT_STR_CONTAINS(path, "pigui_test.log");

  /* log_file_open 只生效一次（启动入口）；这里检查重复调用安全 */
  app_log_open(NULL);
  app_log_install();
  app_logf("unit-test-line %d", 42);
  app_log_flush();

  {
    char* text = read_file_all(path, NULL);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_STR_CONTAINS(text, "unit-test-line 42");
    TKMEM_FREE(text);
  }
}
