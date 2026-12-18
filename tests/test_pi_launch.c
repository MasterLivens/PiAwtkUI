/**
 * \file test_pi_launch.c
 * \brief pi_launch.c：命令拆词、argv 拼装、自定义 Node 目录保存。
 */
#include "test.h"
#include "pi_launch.h"

void test_pi_launch(void) {
  char* old_cmd = test_env_take("PIGUI_PI_CMD");
  char* old_xdg = test_env_take("XDG_DATA_HOME");
  char* old_local = test_env_take("LOCALAPPDATA");

  /* 自定义命令：带引号参数 + RPC/附加参数 */
  test_env_set("PIGUI_PI_CMD", "my-pi --flag \"two words\"");
  {
    char* describe = NULL;
    char** argv = pi_build_argv("--session \"/tmp/a b\"", TRUE, &describe);
    TEST_ASSERT_NOT_NULL(argv);
    TEST_ASSERT_NOT_NULL(describe);
    if (argv != NULL) {
      TEST_ASSERT_INT_EQ(argv[0] != NULL ? 1 : 0, 1);
      /* PIGUI_PI_CMD 是完整命令，不再额外插入 --mode；extra_args 直接追加 */
      TEST_ASSERT_STR_EQ(argv[0], "my-pi");
      TEST_ASSERT_STR_EQ(argv[1], "--flag");
      TEST_ASSERT_STR_EQ(argv[2], "two words");
      TEST_ASSERT_STR_EQ(argv[3], "--session");
      TEST_ASSERT_STR_EQ(argv[4], "/tmp/a b");
      TEST_ASSERT_NULL(argv[5]);
    }
    TEST_ASSERT_STR_CONTAINS(describe, "my-pi");
    TEST_ASSERT_STR_CONTAINS(describe, "\"two words\"");
    pi_free_argv(argv);
    TKMEM_FREE(describe);
  }

  /* 不带 RPC 时只追加 extra_args */
  {
    char* describe = NULL;
    char** argv = pi_build_argv("--list", FALSE, &describe);
    TEST_ASSERT_NOT_NULL(argv);
    if (argv != NULL) {
      TEST_ASSERT_STR_EQ(argv[0], "my-pi");
      TEST_ASSERT_STR_EQ(argv[3], "--list");
      TEST_ASSERT_NULL(argv[4]);
    }
    pi_free_argv(argv);
    TKMEM_FREE(describe);
  }

  /* 只有空白：无法解析出可执行文件，返回 NULL */
  test_env_set("PIGUI_PI_CMD", "   ");
  {
    char* describe = (char*)1;
    char** argv = pi_build_argv(NULL, FALSE, &describe);
    TEST_ASSERT_NULL(argv);
    TEST_ASSERT_NULL(describe);
    pi_free_argv(argv); /* NULL 安全 */
  }

  /* 保存自定义 Node.js 目录到状态目录 node_dir.txt */
  test_env_set("PIGUI_PI_CMD", NULL);
  test_env_set("XDG_DATA_HOME", test_temp_dir());
  test_env_set("LOCALAPPDATA", test_temp_dir());
  {
    char* file = path_join(test_temp_path(""), "piGui/node_dir.txt");
    char* text;
    pi_save_custom_node_dir("/opt/custom/node");
    TEST_ASSERT_NOT_NULL(file);
    text = read_file_all(file, NULL);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_STR_EQ(text, "/opt/custom/node\n");
    TKMEM_FREE(text);
    TKMEM_FREE(file);
  }

  test_env_restore("PIGUI_PI_CMD", old_cmd);
  test_env_restore("XDG_DATA_HOME", old_xdg);
  test_env_restore("LOCALAPPDATA", old_local);
}
