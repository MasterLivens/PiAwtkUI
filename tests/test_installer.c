/**
 * \file test_installer.c
 * \brief installer.c：安装计划、自定义安装命令与轮询。
 */
#include "test.h"
#include "installer.h"

#ifdef _WIN32
#define TEST_SHELL_OK "exit 0"
#else
#define TEST_SHELL_OK "true"
#endif

static bool_t wait_installer(installer_task_t* task, sb_t* out, int32_t* out_code) {
  bool_t done = FALSE;
  int32_t waited = 0;
  int32_t code = -1;
  while (!done && waited < 5000) {
    bool_t got = installer_poll(task, out, &done, &code);
    if (done) break;
    if (!got) sleep_ms(10);
    waited += 10;
  }
  if (out_code != NULL) *out_code = code;
  return done;
}

void test_installer(void) {
  char* old_no_node = test_env_take("PIGUI_SIMULATE_NO_NODE");
  char* old_no_pi = test_env_take("PIGUI_SIMULATE_NO_PI");
  char* old_node_cmd = test_env_take("PIGUI_NODE_INSTALL_CMD");
  char* old_pi_cmd = test_env_take("PIGUI_PI_INSTALL_CMD");

  /* plan init/clear 可重复调用，释放字符串 */
  {
    installer_plan_t plan;
    installer_plan_init(&plan);
    TEST_ASSERT_STR_EQ(plan.dir, "");
    TEST_ASSERT_FALSE(plan.drive_low);
    TEST_ASSERT_NULL(plan.tool);
    TEST_ASSERT_NULL(plan.meta);
    plan.tool = xstrdup("winget");
    plan.meta = xstrdup("install");
    tk_snprintf(plan.dir, sizeof(plan.dir), "D:\\nodejs");
    installer_plan_clear(&plan);
    TEST_ASSERT_NULL(plan.tool);
    TEST_ASSERT_NULL(plan.meta);
    TEST_ASSERT_STR_EQ(plan.dir, "");
    installer_plan_clear(&plan);
  }

  /* 模拟未安装 */
  test_env_set("PIGUI_SIMULATE_NO_NODE", "1");
  TEST_ASSERT_FALSE(installer_has_node());
  test_env_set("PIGUI_SIMULATE_NO_PI", "1");
  TEST_ASSERT_FALSE(installer_pi_installed());

  /* 自定义 Node.js 安装命令：立即返回任务并标记 custom */
  test_env_set("PIGUI_SIMULATE_NO_NODE", NULL);
  test_env_set("PIGUI_SIMULATE_NO_PI", NULL);
  test_env_set("PIGUI_NODE_INSTALL_CMD", TEST_SHELL_OK);
  {
    installer_plan_t plan;
    char* err = NULL;
    installer_task_t* task;
    sb_t out;
    int32_t code = -1;
    bool_t done;
    installer_plan_init(&plan);
    sb_init(&out);
    task = installer_node_start(&plan, &err);
    TEST_ASSERT_NOT_NULL(task);
    TEST_ASSERT_NULL(err);
    TEST_ASSERT_STR_EQ(plan.tool, "custom");
    TEST_ASSERT_STR_EQ(plan.meta, TEST_SHELL_OK);
    TEST_ASSERT_STR_EQ(plan.dir, "");
    TEST_ASSERT_FALSE(plan.drive_low);
    done = wait_installer(task, &out, &code);
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_INT_EQ((long long)code, 0);
    installer_close(task);
    installer_plan_clear(&plan);
    sb_free(&out);
  }

  /* 自定义 pi 安装命令 */
  test_env_set("PIGUI_NODE_INSTALL_CMD", NULL);
  test_env_set("PIGUI_PI_INSTALL_CMD", TEST_SHELL_OK);
  {
    char* err = NULL;
    installer_task_t* task;
    sb_t out;
    int32_t code = -1;
    bool_t done;
    sb_init(&out);
    task = installer_pi_start(&err);
    TEST_ASSERT_NOT_NULL(task);
    TEST_ASSERT_NULL(err);
    done = wait_installer(task, &out, &code);
    TEST_ASSERT_TRUE(done);
    TEST_ASSERT_INT_EQ((long long)code, 0);
    installer_close(task);
    sb_free(&out);
  }

  /* 空任务安全 */
  {
    sb_t out;
    bool_t done = FALSE;
    int32_t code = 123;
    sb_init(&out);
    TEST_ASSERT_FALSE(installer_poll(NULL, &out, &done, &code));
    installer_close(NULL);
    sb_free(&out);
  }

#if !defined(_WIN32) && !defined(__APPLE__)
  /* Linux 没有自动安装器：无自定义命令时必须返回 NULL 并给出可读错误 */
  test_env_set("PIGUI_NODE_INSTALL_CMD", NULL);
  {
    char* err = NULL;
    installer_task_t* task = installer_node_start(NULL, &err);
    TEST_ASSERT_NULL(task);
    TEST_ASSERT_NOT_NULL(err);
    TEST_ASSERT_TRUE(err != NULL && err[0] != '\0');
    TKMEM_FREE(err);
    installer_close(task);
  }
#endif

  test_env_restore("PIGUI_SIMULATE_NO_NODE", old_no_node);
  test_env_restore("PIGUI_SIMULATE_NO_PI", old_no_pi);
  test_env_restore("PIGUI_NODE_INSTALL_CMD", old_node_cmd);
  test_env_restore("PIGUI_PI_INSTALL_CMD", old_pi_cmd);
}
