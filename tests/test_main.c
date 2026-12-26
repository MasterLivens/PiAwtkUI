/**
 * \file test_main.c
 * \brief piGui 无 GUI 单元测试入口。
 */
#include "test.h"
#include "app_log.h"

int g_tests_run = 0;
int g_tests_failed = 0;

static const char* s_temp_dir = NULL;

const char* test_temp_dir(void) {
  if (s_temp_dir == NULL) {
    static char buf[512];
    uint64_t now = platform_get_epoch_ms();
    int32_t seq = 0;
    char* base = platform_get_temp_dir();
    const char* root = (base != NULL && base[0] != '\0') ? base : ".";
    for (;;) {
      char* cand = xstrdupf("%s/pigui_unit_%llu_%d", root, (unsigned long long)now, (int)seq);
      if (cand == NULL) break;
      if (!path_exists(cand)) {
        tk_snprintf(buf, sizeof(buf), "%s", cand);
        TKMEM_FREE(cand);
        path_ensure_dir(buf);
        s_temp_dir = buf;
        break;
      }
      TKMEM_FREE(cand);
      seq++;
      if (seq > 1000) {
        tk_snprintf(buf, sizeof(buf), "%s/pigui_unit_fallback", root);
        path_ensure_dir(buf);
        s_temp_dir = buf;
        break;
      }
    }
    TKMEM_FREE(base);
  }
  return s_temp_dir;
}

const char* test_temp_path(const char* name) {
  static char buf[1024];
  tk_snprintf(buf, sizeof(buf), "%s/%s", test_temp_dir(), name == NULL ? "tmp" : name);
  return buf;
}

void test_temp_cleanup(void) {
  if (s_temp_dir != NULL) {
    fs_remove_dir_r(os_fs(), s_temp_dir);
    s_temp_dir = NULL;
  }
}

char* test_env_take(const char* name) {
  return platform_get_env(name);
}

void test_env_set(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value == NULL ? "" : value);
#else
  if (value == NULL) {
    unsetenv(name);
  } else {
    setenv(name, value, 1);
  }
#endif
}

void test_env_restore(const char* name, char* old_value) {
  test_env_set(name, old_value);
  TKMEM_FREE(old_value);
}

static void test_run(const char* name, void (*fn)(void)) {
  int failed_before = g_tests_failed;
  int run_before = g_tests_run;
  fn();
  printf("%s  %s\n", g_tests_failed == failed_before ? "[ok]  " : "[FAIL]", name);
  if (g_tests_failed != failed_before) {
    printf("      断言 %d 个，失败 %d 个\n", g_tests_run - run_before,
           g_tests_failed - failed_before);
  }
}

int main(void) {
  char* old_log = test_env_take("PIGUI_LOG");
  const char* log_path = test_temp_path("pigui_test.log");
  platform_prepare();
  test_env_set("PIGUI_LOG", log_path);
  app_log_open(NULL);
  app_log_install();
  TKMEM_FREE(old_log);

  printf("piGui unit tests\n");
  test_run("platform (awtk)", test_platform);
  test_run("util", test_util);
  test_run("app_log", test_app_log);
  test_run("pi_launch", test_pi_launch);
  test_run("installer", test_installer);
  test_run("image_viewer", test_image_viewer);
  test_run("imgview", test_imgview);
  test_run("session_route", test_session_route);
  test_run("mention", test_mention);
  test_run("updater", test_updater);
  test_run("crypto", test_crypto);
  test_run("ws & hub", test_ws);

  printf("\n合计：断言 %d 个，失败 %d 个\n", g_tests_run, g_tests_failed);
  test_temp_cleanup();
  return g_tests_failed == 0 ? 0 : 1;
}
