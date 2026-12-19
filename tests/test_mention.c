/**
 * \file test_mention.c
 * \brief 输入框 @文件补全纯逻辑测试：上下文解析、补全文本、目录索引/过滤排序。
 */
#include "test.h"
#include "mention.h"

static void touch_file(const char* path, const char* text) {
  char* parent = path_parent(path);
  if (parent != NULL && parent[0] != '\0') path_ensure_dir(parent);
  TKMEM_FREE(parent);
  write_file_all(path, text, strlen(text));
}

static bool_t filter_has(const mention_index_t* idx, const char* query, const char* want) {
  mention_suggestion_t out[MENTION_RESULT_MAX];
  int32_t n = mention_filter(idx, query, out, MENTION_RESULT_MAX), i;
  for (i = 0; i < n; i++) {
    if (tk_str_eq(out[i].path, want)) return TRUE;
  }
  return FALSE;
}

static int32_t filter_pos(const mention_index_t* idx, const char* query, const char* want) {
  mention_suggestion_t out[MENTION_RESULT_MAX];
  int32_t n = mention_filter(idx, query, out, MENTION_RESULT_MAX), i;
  for (i = 0; i < n; i++) {
    if (tk_str_eq(out[i].path, want)) return i;
  }
  return -1;
}

void test_mention(void) {
  mention_token_t tok;
  char out[512];

  /* 上下文解析：行首 / 空白后 / 中文标点后触发；邮箱不触发 */
  TEST_ASSERT_TRUE(mention_token_parse("@", 1, &tok));
  TEST_ASSERT_TRUE(tok.active);
  TEST_ASSERT_FALSE(tok.quoted);
  TEST_ASSERT_INT_EQ((long long)tok.at_byte, 0);
  TEST_ASSERT_STR_EQ(tok.query, "");

  TEST_ASSERT_TRUE(mention_token_parse("请看 @src/ap", (uint32_t)strlen("请看 @src/ap"), &tok));
  TEST_ASSERT_STR_EQ(tok.query, "src/ap");
  TEST_ASSERT_FALSE(mention_token_parse("mail a@b.com", (uint32_t)strlen("mail a@b.com"), &tok));
  TEST_ASSERT_FALSE(mention_token_parse("请看@src/ap", (uint32_t)strlen("请看@src/ap"), &tok));
  TEST_ASSERT_TRUE(mention_token_parse("请看，@src/ap", (uint32_t)strlen("请看，@src/ap"), &tok));
  TEST_ASSERT_STR_EQ(tok.query, "src/ap");

  /* 带空格的引号路径 */
  {
    const char* s = "look @\"my docs/a b";
    TEST_ASSERT_TRUE(mention_token_parse(s, (uint32_t)strlen(s), &tok));
    TEST_ASSERT_TRUE(tok.quoted);
    TEST_ASSERT_STR_EQ(tok.query, "my docs/a b");
    TEST_ASSERT_INT_EQ((long long)tok.at_byte, (long long)strlen("look "));
  }
  {
    const char* s = "@\"my docs/a b\"";
    TEST_ASSERT_FALSE(mention_token_parse(s, (uint32_t)strlen(s), &tok));
  }
  /* 光标只在引号中间时仍算补全 */
  {
    const char* s = "@\"my docs/a b\"";
    TEST_ASSERT_TRUE(mention_token_parse(s, (uint32_t)strlen("@\"my docs/a b"), &tok));
    TEST_ASSERT_STR_EQ(tok.query, "my docs/a b");
  }

  /* 插入文本生成 */
  TEST_ASSERT_INT_EQ(mention_build_completion("src/app.c", FALSE, FALSE, out, sizeof(out)),
                     (long long)strlen("@src/app.c "));
  TEST_ASSERT_STR_EQ(out, "@src/app.c ");
  TEST_ASSERT_TRUE(mention_build_completion("src", TRUE, FALSE, out, sizeof(out)) > 0);
  TEST_ASSERT_STR_EQ(out, "@src/");
  TEST_ASSERT_TRUE(mention_build_completion("my docs/a b.md", FALSE, FALSE, out, sizeof(out)) > 0);
  TEST_ASSERT_STR_EQ(out, "@\"my docs/a b.md\" ");
  TEST_ASSERT_TRUE(mention_build_completion("my docs", TRUE, FALSE, out, sizeof(out)) > 0);
  TEST_ASSERT_STR_EQ(out, "@\"my docs/");
  TEST_ASSERT_TRUE(mention_build_completion("src", TRUE, TRUE, out, sizeof(out)) > 0);
  TEST_ASSERT_STR_EQ(out, "@\"src/");
  TEST_ASSERT_TRUE(mention_build_completion("src/app.c", FALSE, TRUE, out, sizeof(out)) > 0);
  TEST_ASSERT_STR_EQ(out, "@\"src/app.c\" ");

  /* 目录扫描/过滤 */
  {
    const char* proj = test_temp_path("mention_proj");
    mention_index_t idx;
    mention_suggestion_t res[MENTION_RESULT_MAX];
    int32_t n;
    fs_remove_dir_r(os_fs(), proj);
    path_ensure_dir(proj);
    {
      char* p = path_join(proj, "src/app.c");
      touch_file(p, "int main(){}");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, "src/main.c");
      touch_file(p, "int main(){}");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, "src/util/foo.c");
      touch_file(p, "void foo(){}");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, "docs/guide.md");
      touch_file(p, "# guide");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, "my docs/a b.md");
      touch_file(p, "hello");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, ".git/config");
      touch_file(p, "ignored");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, "node_modules/pkg/index.js");
      touch_file(p, "ignored");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, "build_fix/tmp.o");
      touch_file(p, "ignored");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, "dist/app.js");
      touch_file(p, "ignored");
      TKMEM_FREE(p);
    }
    {
      char* p = path_join(proj, "README.md");
      touch_file(p, "# readme");
      TKMEM_FREE(p);
    }

    mention_index_init(&idx);
    TEST_ASSERT_TRUE(mention_scan(&idx, proj, MENTION_SCAN_MAX, NULL));
    TEST_ASSERT_TRUE(idx.n > 0);
    TEST_ASSERT_FALSE(filter_has(&idx, "", ".git/config"));
    TEST_ASSERT_FALSE(filter_has(&idx, "config", ".git/config"));
    TEST_ASSERT_FALSE(filter_has(&idx, "index", "node_modules/pkg/index.js"));
    TEST_ASSERT_FALSE(filter_has(&idx, "tmp", "build_fix/tmp.o"));
    TEST_ASSERT_FALSE(filter_has(&idx, "app.js", "dist/app.js"));
    TEST_ASSERT_TRUE(filter_has(&idx, "", "src"));
    TEST_ASSERT_TRUE(filter_has(&idx, "", "docs"));
    TEST_ASSERT_TRUE(filter_has(&idx, "", "my docs"));
    /* 空查询只出顶层：嵌套文件不该冒出来 */
    TEST_ASSERT_FALSE(filter_has(&idx, "", "src/app.c"));
    /* 目录优先 */
    n = mention_filter(&idx, "", res, MENTION_RESULT_MAX);
    TEST_ASSERT_TRUE(n >= 3);
    if (n >= 3) {
      int32_t i, dirs = 0;
      for (i = 0; i < n && res[i].is_dir; i++) dirs++;
      TEST_ASSERT_TRUE(dirs >= 3);
    }
    /* 文件名匹配、路径匹配、模糊匹配 */
    TEST_ASSERT_INT_EQ(filter_pos(&idx, "app", "src/app.c"), 0);
    TEST_ASSERT_TRUE(filter_pos(&idx, "src/", "src/app.c") >= 0);
    TEST_ASSERT_TRUE(filter_pos(&idx, "src/ap", "src/app.c") >= 0);
    TEST_ASSERT_TRUE(filter_pos(&idx, "util/foo", "src/util/foo.c") >= 0);
    TEST_ASSERT_TRUE(filter_pos(&idx, "my docs/", "my docs/a b.md") >= 0);
    TEST_ASSERT_TRUE(filter_pos(&idx, "gd", "docs/guide.md") >= 0);
    TEST_ASSERT_TRUE(filter_pos(&idx, "main", "src/main.c") >= 0);

    /* 扫描上限和取消 */
    {
      mention_index_t small;
      volatile int32_t cancel = 0;
      mention_index_init(&small);
      TEST_ASSERT_TRUE(mention_scan(&small, proj, 2, &cancel));
      TEST_ASSERT_TRUE(small.n <= 2);
      TEST_ASSERT_TRUE(small.truncated);
      cancel = 1;
      {
        mention_index_t none;
        mention_index_init(&none);
        TEST_ASSERT_FALSE(mention_scan(&none, proj, 100, &cancel));
        mention_index_free(&none);
      }
      mention_index_free(&small);
    }

    mention_index_free(&idx);
    fs_remove_dir_r(os_fs(), proj);
  }
}
