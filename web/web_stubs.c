/**
 * \file web_stubs.c
 * \brief WASM 端轻量平台适配桩：
 *   - fonts.h：对接浏览器原生 font_web（sans / mono / bold / bold_mono），全覆盖 CJK 与彩色 Emoji；
 *   - clip.h：对接浏览器 navigator.clipboard.writeText；
 *   - platform_get_env / platform_env_exist：纯 Web 端返回空/FALSE。
 */
#include "fonts.h"
#include "clip.h"
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

static fonts_info_t s_web_fonts = {
    "sans",       /* ui_name */
    "",           /* sym_name */
    "mono",       /* mono_name */
    "mono",       /* mono_cjk_name */
    "",           /* emoji_name */
    "",           /* color_name */
    "browser",    /* ui_file */
    "browser",    /* mono_file */
    "browser",    /* mono_cjk_file */
    "",           /* sym_file */
    "",           /* emoji_file */
    "bold",       /* bold_name */
    "bold_mono",  /* bold_mono_name */
    "browser",    /* bold_file */
    "browser",    /* bold_mono_file */
    TRUE,         /* has_bold */
    TRUE,         /* ui_installed */
    100, 100, 100
};

font_cov_t* font_cov_open(const char* path) {
  (void)path;
  return NULL;
}
void font_cov_close(font_cov_t* fc) { (void)fc; }
void font_cov_shrink(font_cov_t* fc) { (void)fc; }
bool_t font_cov_has(font_cov_t* fc, uint32_t cp) {
  (void)fc;
  (void)cp;
  return TRUE;
}
int32_t font_cov_covered(font_cov_t* fc, const char* utf8) {
  (void)fc;
  return utf8 != NULL ? (int32_t)strlen(utf8) : 0;
}
int32_t font_cov_missing(font_cov_t* fc, const char* utf8) {
  (void)fc;
  (void)utf8;
  return 0;
}
const char* font_cov_path(font_cov_t* fc) {
  (void)fc;
  return "browser";
}

const fonts_info_t* fonts_install(const char* res_root) {
  (void)res_root;
  return &s_web_fonts;
}
const fonts_info_t* fonts_info(void) { return &s_web_fonts; }
const char* fonts_ui_font(void) { return "sans"; }
const char* fonts_sym_font(void) { return NULL; }
const char* fonts_mono_cjk_font(void) { return "mono"; }
bool_t fonts_mono_covers(const char* utf8) {
  (void)utf8;
  return TRUE;
}
bool_t fonts_ui_covers(const char* utf8) {
  (void)utf8;
  return TRUE;
}
bool_t fonts_sym_covers(const char* utf8) {
  (void)utf8;
  return TRUE;
}
bool_t fonts_text_covers(const char* utf8) {
  (void)utf8;
  return TRUE;
}
void fonts_sanitize(const char* in, sb_t* out) {
  if (out == NULL) return;
  sb_set(out, in == NULL ? "" : in);
}
void fonts_probe(const char* text) { (void)text; }

/* ==================== 浏览器剪贴板适配 ==================== */

const char* clip_temp_dir(void) { return "/tmp"; }
void clip_clean_temp(int32_t n) { (void)n; }
bool_t clip_has_attachment(void) { return FALSE; }
int32_t clip_paste(char*** out) {
  if (out != NULL) *out = NULL;
  return 0;
}
int32_t clip_paste_to(const char* dst_dir, char*** out) {
  (void)dst_dir;
  if (out != NULL) *out = NULL;
  return 0;
}
int32_t clip_pick(const char* init_dir, char*** out) {
  (void)init_dir;
  if (out != NULL) *out = NULL;
  return 0;
}

bool_t clip_set_text_utf8(const char* utf8) {
  if (utf8 == NULL) return FALSE;
#ifdef __EMSCRIPTEN__
  EM_ASM(
      {
        try {
          var s = UTF8ToString($0);
          if (navigator.clipboard && navigator.clipboard.writeText) {
            navigator.clipboard.writeText(s).catch(function() {});
          }
        } catch (e) {}
      },
      utf8);
#endif
  return TRUE;
}

/* ==================== chat.c 所需的调试环境变量桩 ==================== */

char* platform_get_env(const char* name) {
  (void)name;
  return NULL;
}

bool_t platform_env_exist(const char* name) {
  (void)name;
  return FALSE;
}

asset_info_t* assets_manager_load_file(assets_manager_t* am, asset_type_t type, const char* name) {
  (void)am;
  (void)type;
  (void)name;
  return NULL;
}
