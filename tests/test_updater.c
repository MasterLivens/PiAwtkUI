/**
 * \file test_updater.c
 * \brief 升级模块纯函数测试（版本比较 / 平台资源匹配）。
 */
#include "test.h"
#include "updater.h"

void test_updater(void) {
  TEST_ASSERT_INT_EQ(updater_compare_versions("0.0.13", "0.0.12"), 1);
  TEST_ASSERT_INT_EQ(updater_compare_versions("0.0.12", "0.0.13"), -1);
  TEST_ASSERT_INT_EQ(updater_compare_versions("0.0.12", "0.0.12"), 0);
  TEST_ASSERT_INT_EQ(updater_compare_versions("v0.1.0", "0.0.99"), 1);
  TEST_ASSERT_INT_EQ(updater_compare_versions("1.0", "1.0.0"), 0);
  TEST_ASSERT_INT_EQ(updater_compare_versions("1.0.0", "1.0.0-rc1"), 1);
  TEST_ASSERT_INT_EQ(updater_compare_versions("1.0.0-beta", "1.0.0"), -1);
  TEST_ASSERT_INT_EQ(updater_compare_versions("0.0.10", "0.0.9"), 1);

  TEST_ASSERT_TRUE(updater_asset_matches("piGui-0.0.13-win-x64.zip", "0.0.13", 0));
  TEST_ASSERT_TRUE(updater_asset_matches("piGui-0.0.13-linux-x64.tar.gz", "0.0.13", 1));
  TEST_ASSERT_TRUE(updater_asset_matches("piGui-0.0.13-macos-arm64.tar.gz", "0.0.13", 2));
  TEST_ASSERT_FALSE(updater_asset_matches("piGui-0.0.13-win-x64.zip", "0.0.13", 1));
  TEST_ASSERT_FALSE(updater_asset_matches("piGui-0.0.14-win-x64.zip", "0.0.13", 0));
  TEST_ASSERT_FALSE(updater_asset_matches("piGui-0.0.13-win-x64.tar.gz", "0.0.13", 0));
  TEST_ASSERT_FALSE(updater_asset_matches("something-else.zip", "0.0.13", 0));
}
