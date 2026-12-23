/**
 * \file remote.h
 * \brief 跨机器会话：远程 pigui-agent 的 TCP 客户端（JSONL）与主机配置。
 *
 * 协议见 tools/pigui-agent.js：先做基于 token 的 HMAC 握手，之后全部 JSONL 数据
 * 使用 AES-256-GCM 加密帧；open 之后连接继续作为 pi RPC 双向流（pi.c 用它当远程 pi_t）。
 */
#ifndef PIGUI_REMOTE_H
#define PIGUI_REMOTE_H

#include "awtk.h"
#include "sessions.h"

#define REMOTE_DEFAULT_PORT 8765

typedef struct _remote_host_t {
  char* name;  /* 主机标识（host_id），侧栏/session 用它区分 */
  char* host;  /* IP 或域名 */
  int32_t port;
  char* token;
} remote_host_t;

typedef struct _remote_conn_t remote_conn_t;

typedef struct _remote_disc_t {
  char* name;
  char* host;
  int32_t port;
} remote_disc_t;

void remote_global_init(void);
void remote_global_shutdown(void);
void remote_hosts_reload(void);
int32_t remote_hosts_count(void);
const remote_host_t* remote_host_at(int32_t i);
const remote_host_t* remote_host_find(const char* name);
/** 保存 hosts 配置到磁盘。 */
bool_t remote_hosts_save(char** err_msg);
/** 新增或修改一台主机（old_name 为 NULL/空表示新增）。 */
bool_t remote_host_upsert(const char* old_name, const char* name, const char* host, int32_t port,
                          const char* token, char** err_msg);
/** 删除一台主机配置。 */
bool_t remote_host_remove(const char* name, char** err_msg);

/** 测试连通性 / 拉取远程会话列表合并进 catalog。 */
bool_t remote_ping(const remote_host_t* h, char** err_msg);
/** 测试连通性，并填一段可读信息（agent 版本 / OS / 主机名等）。 */
bool_t remote_ping_info(const remote_host_t* h, char** out_info, char** err_msg);

/** 远程目录项（list_dirs 返回）。 */
typedef struct _remote_dir_t {
  char* name;
  char* path;
} remote_dir_t;
void remote_dirs_free(remote_dir_t* dirs, int32_t n);
/** 列远程主机某个目录（path 为空表示 home）。输出均为新分配字符串/数组，用完释放。 */
bool_t remote_list_dirs(const remote_host_t* h, const char* path, char** out_path,
                        char** out_parent, char** out_home, remote_dir_t** out_dirs,
                        int32_t* out_n, char** err_msg);
/** 在远程主机 parent 下新建 name 文件夹，输出新目录完整路径。 */
bool_t remote_mkdir(const remote_host_t* h, const char* parent, const char* name,
                    char** out_path, char** err_msg);

/** 删除远程会话文件：远端 agent 把它挪到远端回收目录，输出回收路径（可空）。 */
bool_t remote_delete_session(const remote_host_t* h, const char* path, char** out_trash,
                             char** err_msg);
/** 撤销删除：把远端回收目录里的会话挪回原路径，输出实际路径（重名会另起名）。 */
bool_t remote_undelete_session(const remote_host_t* h, const char* trash_path,
                               const char* orig_path, char** out_path, char** err_msg);

/** mDNS（_pigui-agent._tcp.local）在局域网发现 agent；返回数量，列表由 *out_list 返回。 */
int32_t remote_discover_lan(int32_t timeout_ms, remote_disc_t** out_list);
void remote_disc_list_free(remote_disc_t* list, int32_t n);
/** 判断发现的服务是否就是本机（回环地址 / 本机主机名 / 本机网卡 IP）。 */
bool_t remote_disc_is_local(const remote_disc_t* d);
bool_t remote_merge_catalog(catalog_t* c);
/** 只拉取/合并一台主机的项目与会话（可在后台线程用主机配置副本调用）。 */
bool_t remote_merge_catalog_host(catalog_t* c, const remote_host_t* h);

/** 打开远程 pi 会话：握手成功后返回连接（后续读写就是 pi RPC JSONL）。 */
remote_conn_t* remote_connect_open(const remote_host_t* h, const char* cwd,
                                   const char* session_path, char** err_msg);

/** 读一块字节：>0 读到，0 EOF，<0 错误。阻塞直到有数据或断开。 */
int32_t remote_conn_read(remote_conn_t* c, char* buf, int32_t cap);
/** 写一行（自动补 \n）。 */
bool_t remote_conn_write_line(remote_conn_t* c, const char* line, int32_t len);
/** 中断连接等待（shutdown socket，但不释放内存；用于另一个线程阻塞读时先唤醒）。 */
void remote_conn_shutdown(remote_conn_t* c);
/** 关闭连接（会让远端 agent 收掉对应 pi 子进程）。 */
void remote_conn_close(remote_conn_t* c);

#endif /*PIGUI_REMOTE_H*/
