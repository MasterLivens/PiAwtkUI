/**
 * \file test_util.c
 * \brief util.c 通用工具函数的单元测试。
 */
#include "test.h"

static void test_sb(void) {
  sb_t s;
  sb_init(&s);
  TEST_ASSERT_STR_EQ(sb_str(&s), "");
  TEST_ASSERT_TRUE(s.len == 0);

  sb_append(&s, "hello");
  sb_append_char(&s, ' ');
  sb_appendf(&s, "world %d", 42);
  TEST_ASSERT_STR_EQ(sb_str(&s), "hello world 42");

  sb_set_n(&s, "abcdef", 3);
  TEST_ASSERT_STR_EQ(sb_str(&s), "abc");
  TEST_ASSERT_TRUE(s.len == 3);

  sb_set(&s, "xyz");
  TEST_ASSERT_STR_EQ(sb_str(&s), "xyz");
  sb_clear(&s);
  TEST_ASSERT_STR_EQ(sb_str(&s), "");
  sb_free(&s);
  TEST_ASSERT_NULL(s.p);
  sb_free(&s); /* 可重复释放 */
}

static void test_strings(void) {
  {
    char* a = xstrdup("abc");
    char* b = xstrndup("abcdef", 3);
    char* c = xstrdupf("%s-%d", "x", 7);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_STR_EQ(a, "abc");
    TEST_ASSERT_STR_EQ(b, "abc");
    TEST_ASSERT_STR_EQ(c, "x-7");
    TKMEM_FREE(a);
    TKMEM_FREE(b);
    TKMEM_FREE(c);
  }
  TEST_ASSERT_NULL(xstrdup(NULL));
  TEST_ASSERT_NULL(xstrndup(NULL, 3));

  TEST_ASSERT_TRUE(ascii_ieq("Hello", "hELLo"));
  TEST_ASSERT_FALSE(ascii_ieq("Hello", "Hell"));
  TEST_ASSERT_TRUE(str_contains_ci("Hello World", "WORLD"));
  TEST_ASSERT_FALSE(str_contains_ci("Hello World", "xyz"));
  TEST_ASSERT_TRUE(str_contains_ci("abc", ""));
  TEST_ASSERT_TRUE(str_ends_with("file.JSONL", ".jsonl"));
  TEST_ASSERT_FALSE(str_ends_with("file.json", ".jsonl"));

  TEST_ASSERT_STR_EQ(mime_from_ext("a/b/pic.PNG"), "image/png");
  TEST_ASSERT_STR_EQ(mime_from_ext("x.jpeg"), "image/jpeg");
  TEST_ASSERT_STR_EQ(mime_from_ext("x.webp"), "image/webp");
  TEST_ASSERT_NULL(mime_from_ext("x.txt"));
  TEST_ASSERT_NULL(mime_from_ext("noext"));
}

static void test_paths(void) {
  TEST_ASSERT_STR_EQ(dir_basename("/a/b/c.txt"), "c.txt");
  TEST_ASSERT_STR_EQ(dir_basename("C:\\a\\b.txt"), "b.txt");
  TEST_ASSERT_STR_EQ(dir_basename("plain"), "plain");
  TEST_ASSERT_STR_EQ(dir_basename(NULL), "");

  {
    char* p;
    p = path_parent("/a/b/c");
    TEST_ASSERT_STR_EQ(p, "/a/b");
    TKMEM_FREE(p);
    p = path_parent("a/b");
    TEST_ASSERT_STR_EQ(p, "a");
    TKMEM_FREE(p);
    p = path_parent("abc");
    TEST_ASSERT_STR_EQ(p, ".");
    TKMEM_FREE(p);
    p = path_parent("/abc");
    TEST_ASSERT_STR_EQ(p, "/abc");
    TKMEM_FREE(p);
    TEST_ASSERT_NULL(path_parent(NULL));
  }

  {
    char* p = path_join("a/", "b");
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_STR_EQ(p, "a/b");
    TKMEM_FREE(p);
    p = path_join("a", "b");
    TEST_ASSERT_STR_EQ(p, "a/b");
    TKMEM_FREE(p);
    p = path_join(NULL, "b");
    TEST_ASSERT_STR_EQ(p, "b");
    TKMEM_FREE(p);
  }

  /* 文件读写、目录创建与存在性判断 */
  {
    char* dir = xstrdup(test_temp_path("fs_case"));
    char* file;
    size_t len = 0;
    char* text;
    TEST_ASSERT_NOT_NULL(dir);
    TEST_ASSERT_FALSE(path_exists(dir));
    TEST_ASSERT_TRUE(path_ensure_dir(dir));
    TEST_ASSERT_TRUE(path_is_dir(dir));
    TEST_ASSERT_TRUE(path_exists(dir));
    file = path_join(dir, "a.txt");
    TEST_ASSERT_NOT_NULL(file);
    TEST_ASSERT_TRUE(write_file_all(file, "hello\n", 6));
    TEST_ASSERT_TRUE(path_exists(file));
    text = read_file_all(file, &len);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_INT_EQ((long long)len, 6);
    TEST_ASSERT_STR_EQ(text, "hello\n");
    TKMEM_FREE(text);
    text = file_read_all(file, NULL);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_STR_EQ(text, "hello\n");
    TKMEM_FREE(text);
    file_remove(file);
    TEST_ASSERT_FALSE(path_exists(file));
    TKMEM_FREE(file);
    TKMEM_FREE(dir);
  }
}

static void test_encoding(void) {
  char* b;
  b = base64_encode("Man", 3);
  TEST_ASSERT_STR_EQ(b, "TWFu");
  TKMEM_FREE(b);
  b = base64_encode("Ma", 2);
  TEST_ASSERT_STR_EQ(b, "TWE=");
  TKMEM_FREE(b);
  b = base64_encode("M", 1);
  TEST_ASSERT_STR_EQ(b, "TQ==");
  TKMEM_FREE(b);
  b = base64_encode("", 0);
  TEST_ASSERT_STR_EQ(b, "");
  TKMEM_FREE(b);
  TEST_ASSERT_NULL(base64_encode(NULL, 1));

  TEST_ASSERT_INT_EQ(utf8_disp_width("abc"), 3);
  TEST_ASSERT_INT_EQ(utf8_disp_width("\xE4\xB8\xAD"), 2); /* 中 */
  TEST_ASSERT_INT_EQ(utf8_disp_width("A\xE4\xB8\xAD\xF0\x9F\x98\x80"), 5);
  TEST_ASSERT_INT_EQ(utf8_disp_width(NULL), 0);

  {
    int32_t used = 0;
    TEST_ASSERT_INT_EQ(utf8_char_cells("\xE4\xB8\xAD", &used), 2);
    TEST_ASSERT_INT_EQ(used, 3);
    TEST_ASSERT_INT_EQ(utf8_char_cells("a", &used), 1);
    TEST_ASSERT_INT_EQ(used, 1);
    TEST_ASSERT_INT_EQ(utf8_char_cells("", &used), 0);
    TEST_ASSERT_INT_EQ(used, 0);
  }

  {
    char partial[4];
    char full[4];
    partial[0] = (char)0xE4;
    partial[1] = (char)0xB8;
    partial[2] = '\0';
    TEST_ASSERT_INT_EQ((long long)utf8_trim_partial(partial, 2), 0);
    full[0] = (char)0xE4;
    full[1] = (char)0xB8;
    full[2] = (char)0xAD;
    full[3] = '\0';
    TEST_ASSERT_INT_EQ((long long)utf8_trim_partial(full, 3), 3);
    full[0] = 'a';
    full[1] = 'b';
    full[2] = '\0';
    TEST_ASSERT_INT_EQ((long long)utf8_trim_partial(full, 2), 2);
  }
}

static void test_format(void) {
  char out[64];
  format_duration(500, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "500ms");
  format_duration(1500, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "1.5s");
  format_duration(65000, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "1m 5s");

  format_relative_time(now_epoch_ms(), out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "Just now");
  format_relative_time(now_epoch_ms() - 120000, out, sizeof(out));
  TEST_ASSERT_STR_EQ(out, "2 min ago");
}

void test_util(void) {
  test_sb();
  test_strings();
  test_paths();
  test_encoding();
  test_format();
}
