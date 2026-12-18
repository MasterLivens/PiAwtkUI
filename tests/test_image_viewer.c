/**
 * \file test_image_viewer.c
 * \brief image_viewer.c：宿主注入、空参数安全、加载失败错误回调。
 */
#include "test.h"
#include "image_viewer.h"

static int s_error_count = 0;
static char s_error_path[512] = "";

static widget_t* mock_open_dialog(const char* name) {
  (void)name;
  return NULL;
}

static void mock_pin(widget_t* w, int32_t x, int32_t y, int32_t cw, int32_t ch) {
  (void)w;
  (void)x;
  (void)y;
  (void)cw;
  (void)ch;
}

static void mock_set_text_safe(widget_t* w, const char* text) {
  (void)w;
  (void)text;
}

static void mock_report_error(const char* path) {
  s_error_count++;
  tk_snprintf(s_error_path, sizeof(s_error_path), "%s", path == NULL ? "" : path);
}

static float mock_scale(void) {
  return 1.0f;
}

void test_image_viewer(void) {
  image_viewer_host_t host = {mock_open_dialog, mock_pin, mock_set_text_safe, mock_report_error,
                              mock_scale};

  /* 无宿主/空参数：不崩 */
  image_viewer_init(NULL);
  image_viewer_close();
  image_viewer_open(NULL);
  image_viewer_open("");

  /* 注入宿主：加载不存在的图片应走 report_error */
  s_error_count = 0;
  s_error_path[0] = '\0';
  image_viewer_init(&host);
  image_viewer_open("/definitely/not/exist/pigui_test_missing.png");
  TEST_ASSERT_INT_EQ(s_error_count, 1);
  TEST_ASSERT_STR_EQ(s_error_path, "/definitely/not/exist/pigui_test_missing.png");
  image_viewer_close();
}
