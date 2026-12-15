/**
 * \file socket_compat.h
 * \brief 给 awtk-restful-httpd / awtk-ui-automation 用的对照表（只在 PIGUI_UIAUTOMATION=ON 时 -include）。
 *
 * 1) 改名：那两个库用的是老名字的 AWTK socket 接口（socket_init / socket_close /
 *    tcp_listen / tcp_accept），本仓这份 AWTK 已经统一加了 tk_ 前缀。为了不去动人家的
 *    仓库，编译它们那几个 .c 时用 -include 把头文件塞进去（见 CMakeLists.txt 的
 *    PIGUI_UIAUTOMATION 那段）。
 * 2) 端口：automation_agent_start(port) 里其实写死了 httpd_create(8000, 1)，它自己的
 *    port 参数没用。httpd_create 是个宏，这里把它接过来，用 PIGUI_UIAUTO_PORT 的值。
 */
#ifndef PIGUI_UIAUTO_SOCKET_COMPAT_H
#define PIGUI_UIAUTO_SOCKET_COMPAT_H

#include "base/main_loop.h"
#include "httpd/httpd.h"
#include "tkc/socket_helper.h"

/* 想用的端口（0 = 用它们自己的默认 8000）；定义在 src/main.c。 */
extern int pigui_uiauto_port;

#define socket_init tk_socket_init
#define socket_deinit tk_socket_deinit
#define socket_close tk_socket_close
#define tcp_listen tk_tcp_listen
#define tcp_accept tk_tcp_accept

static inline httpd_t* pigui_httpd_create(int port, int max_client) {
  return httpd_create_ex(main_loop_get_event_source_manager(main_loop()),
                         pigui_uiauto_port > 0 ? pigui_uiauto_port : port, max_client);
}

#undef httpd_create
#define httpd_create pigui_httpd_create

#endif /*PIGUI_UIAUTO_SOCKET_COMPAT_H*/
