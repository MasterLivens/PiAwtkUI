/**
 * \file test_imgview.c
 * \brief imgview.c：从聊天/工具输出文本里收集本地图片路径。
 *
 * 重点回归：文本里的 http(s) 图片链接、协议相对 URL、UNC 路径不能被当成
 * 本地候选交给 path_exists()。Windows 会把 //host/... 当网络共享去连 SMB，
 * 主线程会卡死在系统调用里（界面“未响应”）。
 */
#include "test.h"
#include "imgview.h"

void test_imgview(void) {
  sb_t out;
  const char* remote =
      "pipeline_tag: image-text-to-text\n"
      "thumbnail: https://huggingface.co/Cyclade-AI/cyclade-1/resolve/main/assets/01-hero-cyclade.png\n"
      "![hero](https://huggingface.co/Cyclade-AI/cyclade-1/resolve/main/assets/01-hero-cyclade.png)\n"
      "![proto](//huggingface.co/Cyclade-AI/cyclade-1/resolve/main/assets/02.png)\n"
      "![unc](\\\\server\\share\\assets\\03.png)\n"
      "![file](file://host/share/assets/04.png)\n"
      "![reverse](https:\\\\host\\share\\assets\\05.png)\n"
      "![about](about://(redacted)/assets/06.png)\n"
      "![rel](./assets/07-hero.png)\n";
  const char* local_name = "local-test.png";
  const char* local_path = test_temp_path(local_name);

  sb_init(&out);

  /* 远程 URL / 协议相对 URL / UNC 路径都必须跳过，且不能阻塞 */
  TEST_ASSERT_INT_EQ(img_collect_from_text(remote, test_temp_dir(), &out, 12), 0);
  TEST_ASSERT_INT_EQ(out.len, 0);

  /* 本地真实存在的图片仍然要能收集到（防止过滤过头） */
  TEST_ASSERT_TRUE(write_file_all(local_path, "x", 1));
  sb_clear(&out);
  TEST_ASSERT_INT_EQ(
      img_collect_from_text("![local](./local-test.png)\nplain: ./local-test.png\n",
                            test_temp_dir(), &out, 12),
      1);
  TEST_ASSERT_STR_CONTAINS(sb_str(&out), local_name);

  /* 同一个文件不重复收集 */
  TEST_ASSERT_INT_EQ(img_collect_from_text("./local-test.png", test_temp_dir(), &out, 12), 0);
  TEST_ASSERT_INT_EQ(img_collect_from_text(remote, test_temp_dir(), &out, 12), 0);

  /* POSIX 允许路径中间出现连续斜杠：不能因为把所有 // 都当 UNC 而漏掉本地图片 */
  {
    char double_path[1200];
    char md[1400];
    tk_snprintf(double_path, sizeof(double_path), "%s//%s", test_temp_dir(), local_name);
    tk_snprintf(md, sizeof(md), "![dbl](%s)\n", double_path);
    sb_clear(&out);
#ifdef _WIN32
    /* Windows 上 // 会被系统当 UNC/网络路径风险，按设计跳过 */
    TEST_ASSERT_INT_EQ(img_collect_from_text(md, test_temp_dir(), &out, 12), 0);
#else
    TEST_ASSERT_INT_EQ(img_collect_from_text(md, test_temp_dir(), &out, 12), 1);
    TEST_ASSERT_STR_CONTAINS(sb_str(&out), local_name);
#endif
  }

  sb_free(&out);
}
