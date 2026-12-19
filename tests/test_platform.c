/**
 * \file test_platform.c
 * \brief awtk 平台接口（本次新增的安装计划/命令 + 平台基础行为）测试。
 */
#include "test.h"
#include "awtk.h"

void test_platform(void) {
  char* cmd = platform_build_pi_install_command();
  TEST_ASSERT_NOT_NULL(cmd);
#if defined(_WIN32)
  TEST_ASSERT_STR_CONTAINS(cmd, "install.ps1");
  TEST_ASSERT_STR_CONTAINS(cmd, "-NoProfile");
#else
  TEST_ASSERT_STR_CONTAINS(cmd, "pi.dev/install.sh");
#endif
  TKMEM_FREE(cmd);

  {
    char* lib = platform_get_lib_file_name("awtk");
    TEST_ASSERT_NOT_NULL(lib);
#if defined(_WIN32)
    TEST_ASSERT_STR_EQ(lib, "awtk.dll");
#elif defined(__APPLE__)
    TEST_ASSERT_STR_EQ(lib, "libawtk.dylib");
#else
    TEST_ASSERT_STR_EQ(lib, "libawtk.so");
#endif
    TKMEM_FREE(lib);
  }

  /* 墙钟与时间拆分 */
  {
    uint64_t ms = platform_get_epoch_ms();
    int32_t y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    TEST_ASSERT_TRUE(ms > 1000000000000ULL);
    TEST_ASSERT_TRUE(platform_get_time_parts((int64_t)(ms / 1000), FALSE, &y, &mo, &d, &h, &mi,
                                             &s));
    TEST_ASSERT_TRUE(y >= 2020 && y < 3000);
    TEST_ASSERT_TRUE(mo >= 1 && mo <= 12);
    TEST_ASSERT_TRUE(d >= 1 && d <= 31);
    TEST_ASSERT_TRUE(h >= 0 && h < 24);
    TEST_ASSERT_TRUE(mi >= 0 && mi < 60);
    TEST_ASSERT_TRUE(s >= 0 && s <= 60);
  }

  /* 环境变量接口 */
  {
    char* old = test_env_take("PIGUI_UNIT_TEST_ENV");
    test_env_set("PIGUI_UNIT_TEST_ENV", "on");
    TEST_ASSERT_TRUE(platform_env_exist("PIGUI_UNIT_TEST_ENV"));
    TEST_ASSERT_TRUE(platform_env_get_bool("PIGUI_UNIT_TEST_ENV"));
    {
      char* v = platform_get_env("PIGUI_UNIT_TEST_ENV");
      TEST_ASSERT_NOT_NULL(v);
      TEST_ASSERT_STR_EQ(v, "on");
      TKMEM_FREE(v);
    }
    test_env_restore("PIGUI_UNIT_TEST_ENV", old);
    TEST_ASSERT_FALSE(platform_env_exist("PIGUI_UNIT_TEST_ENV"));
  }

#if defined(_WIN32)
  /* PATH 还没刷新时：要能兜底找到 %LOCALAPPDATA%\Programs\nodejs 下的 node / npm，
   * 不能被 "%LOCALAPPDATA%" 里含 "APPDATA" 子串误判成 Roaming\npm。 */
  {
    char* old_path = test_env_take("PATH");
    char* old_appdata = test_env_take("APPDATA");
    char* old_local = test_env_take("LOCALAPPDATA");
    char* old_pf = test_env_take("ProgramFiles");
    char dir[1024];
    char file[1024];
    char* found;
    tk_snprintf(dir, sizeof(dir), "%s/Programs/nodejs", test_temp_dir());
    path_ensure_dir(dir);
    tk_snprintf(file, sizeof(file), "%s/pigui_probe_npm.cmd", dir);
    write_file_all(file, "@echo off\r\n", 11);
    test_env_set("PATH", "C:\\Windows\\System32");
    test_env_set("APPDATA", test_temp_path("no_appdata"));
    test_env_set("ProgramFiles", test_temp_path("no_program_files"));
    test_env_set("LOCALAPPDATA", test_temp_dir());
    found = platform_find_in_path("pigui_probe_npm");
    TEST_ASSERT_NOT_NULL(found);
    if (found != NULL) TEST_ASSERT_STR_CONTAINS(found, "Programs\\nodejs");
    TKMEM_FREE(found);
    test_env_restore("PATH", old_path);
    test_env_restore("APPDATA", old_appdata);
    test_env_restore("LOCALAPPDATA", old_local);
    test_env_restore("ProgramFiles", old_pf);
  }
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
  /* Linux 没有自动安装包管理器：必须清空输出参数并返回 UNSUPPORTED */
  {
    char dir[16] = "stale";
    bool_t low = TRUE;
    double gb = 12.5;
    char* tool = (char*)1;
    char* meta = (char*)1;
    char* out_cmd = (char*)1;
    platform_install_result_t res;
    res = platform_nodejs_install_plan(dir, (int32_t)sizeof(dir), &low, &gb, &tool, &meta, &out_cmd);
    TEST_ASSERT_INT_EQ((int)res, (int)PLATFORM_INSTALL_UNSUPPORTED);
    TEST_ASSERT_STR_EQ(dir, "");
    TEST_ASSERT_FALSE(low);
    TEST_ASSERT_TRUE(gb == 0.0);
    TEST_ASSERT_NULL(tool);
    TEST_ASSERT_NULL(meta);
    TEST_ASSERT_NULL(out_cmd);
  }
#endif
}
