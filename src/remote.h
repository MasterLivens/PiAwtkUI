/**
 * \file remote.h
 * \brief 跨机器会话：远程 pigui-agent 的 TCP 客户端（JSONL）与主机配置。
 *
 * 协议见 tools/pigui-agent.js：首行 __agent 请求，open 之后连接变成
 * 纯 pi RPC JSONL 双向流（pi.c 用它当远程 pi_t 的底层传输）。
 */
#ifndef PIGUI_REMOTE_H
#define PIGUI_REMOTE_H

#include "awtk.h"
#include "sessions.h"

typedef struct _remote_host_t {
  char* name;  /* 主机标识（host_id），侧栏/session 用它区分 */
  char* host;  /* IP 或域名 */
  int32_t port;
  char* token;
} remote_host_t;

typedef struct _remote_conn_t remote_conn_t;

void remote_global_init(void);
void remote_global_shutdown(void);
void remote_hosts_reload(void);
int32_t remote_hosts_count(void);
const remote_host_t* remote_host_at(int32_t i);
const remote_host_t* remote_host_find(const char* name);

/** 测试连通性 / 拉取远程会话列表合并进 catalog。 */
bool_t remote_ping(const remote_host_t* h, char** err_msg);
bool_t remote_merge_catalog(catalog_t* c);

/** 打开远程 pi 会话：握手成功后返回连接（后续读写就是 pi RPC JSONL）。 */
remote_conn_t* remote_connect_open(const remote_host_t* h, const char* cwd,
                                   const char* session_path, char** err_msg);

/** 读一块字节：>0 读到，0 EOF，<0 错误。阻塞直到有数据或断开。 */
int32_t remote_conn_read(remote_conn_t* c, char* buf, int32_t cap);
/** 写一行（自动补 \n）。 */
bool_t remote_conn_write_line(remote_conn_t* c, const char* line, int32_t len);
/** 关闭连接（会让远端 agent 收掉对应 pi 子进程）。 */
void remote_conn_close(remote_conn_t* c);

#endif /*PIGUI_REMOTE_H*/
