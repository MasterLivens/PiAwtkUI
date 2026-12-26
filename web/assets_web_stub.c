/**
 * \file assets_web_stub.c
 * \brief WASM 客户端资源初始化：加载内嵌的 piGui default.xml 主题样式，字体全部走浏览器原生 font_web（零 .ttf 体积）。
 */
#include "awtk.h"
#include "base/theme.h"
#include "default_style_xml.inc"

ret_t assets_init(void) {
  assets_manager_t* am = assets_manager();
  theme_t* th;
  assets_manager_set_res_root(am, "res");
  th = theme_load_from_data("default.xml", g_pigui_default_style_xml,
                            (uint32_t)(sizeof(g_pigui_default_style_xml) - 1));
  if (th != NULL) {
    theme_set(th);
  }
  return RET_OK;
}
