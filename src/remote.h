/**
 * \file remote.h
 * \brief 跨机器与本机 Hub 会话：基于 WebSocket（RFC6455）+ PIGUI2 加密的客户端与主机配置。
 *
 * 协议见 res/assets/default/raw/agent/pigui-agent.js：
 * HTTP Upgrade 升级到 WebSocket 后，通过 WS text 帧完成 token HMAC 双向握手，
 * 随后所有 JSONL 经 WS binary 帧承载 AES-256-GCM 加密帧；
 * subscribe 后连接进入 Session Hub 事件流（上层 pi.c 仍按 pi RPC JSONL 读写）。
 */
#ifndef PIGUI_REMOTE_H
#define PIGUI_REMOTE_H

#include "awtk.h"
#include "sessions.h"
#include <cJSON.h>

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
/** 向本机回环地址上运行中的 agent 发送加密 shutdown 请求（用于关闭跨重启保留的本机服务）。 */
bool_t remote_shutdown_local(int32_t port, const char* token, char** err_msg);
/** 向本机/指定地址 Hub 发送任意短连接 __agent action（extra 为附加字段对象，可为 NULL）。 */
bool_t remote_local_action(int32_t port, const char* token, const char* action, cJSON* extra,
                           char** out_line, char** err_msg);
/** 向本机/远端 Hub 发送 approval_respond（allow/deny），用于工作区外访问授权。 */
bool_t remote_approval_respond(const char* host, int32_t port, const char* token,
                               const char* approval_id, bool_t allow, char** err_msg);
bool_t remote_approval_respond_ex(const char* host, int32_t port, const char* token,
                                  const char* approval_id, bool_t allow, const char* ui_nonce,
                                  char** err_msg);
/** 拉取本机 Hub 待审批列表（loopback + uiNonce）；out_json 返回原始响应 JSON（调用方 TKMEM_FREE）。 */
bool_t remote_list_approvals(int32_t port, const char* token, const char* ui_nonce,
                             char** out_json, char** err_msg);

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

/** 停止指定会话在 Hub 上运行的共享 pi 进程并等待其退出（不删文件；out_stopped 可空，带出 Hub 上是否确实停掉了活跃进程）。 */
bool_t remote_stop_session(const remote_host_t* h, const char* path, bool_t* out_stopped,
                           char** err_msg);
/** 删除远程会话文件：远端 agent 把它挪到远端回收目录，输出回收路径（可空）。 */
bool_t remote_delete_session(const remote_host_t* h, const char* path, char** out_trash,
                             char** err_msg);
/** 撤销删除：把远端回收目录里的会话挪回原路径，输出实际路径（重名会另起名）。 */
bool_t remote_undelete_session(const remote_host_t* h, const char* trash_path,
                               const char* orig_path, char** out_path, char** err_msg);

/** 通过加密连接读取远端主机上的一张图片文件（仅允许图片扩展名，最大 12MB），
 *  输出原始字节（TKMEM_FREE 释放）与 MIME 类型。 */
bool_t remote_read_image(const remote_host_t* h, const char* cwd, const char* remote_path,
                         uint8_t** out_bytes, int32_t* out_len, char** out_mime, char** err_msg);

/** 远端项目文件项（供 @ 文件补全使用）。 */
typedef struct _remote_file_item_t {
  char* path;
  bool_t is_dir;
} remote_file_item_t;
void remote_files_free(remote_file_item_t* items, int32_t n);
/** 扫描远端主机 cwd 下的项目文件（排除 .git / node_modules / build* 等）。 */
bool_t remote_list_files(const remote_host_t* h, const char* cwd, int32_t max_items,
                         remote_file_item_t** out_items, int32_t* out_n, bool_t* out_truncated,
                         char** err_msg);

/** 将本机附件二进制通过加密 WS 上传到远端会话的 attachments/ 目录，返回远端真实路径。 */
bool_t remote_upload_attachment(const remote_host_t* h, const char* cwd, const char* session_path,
                                const char* local_path, char** out_remote_path, char** err_msg);

/** mDNS（_pigui-agent._tcp.local）在局域网发现 agent；返回数量，列表由 *out_list 返回。 */
int32_t remote_discover_lan(int32_t timeout_ms, remote_disc_t** out_list);
void remote_disc_list_free(remote_disc_t* list, int32_t n);
/** 判断发现的服务是否就是本机（回环地址 / 本机主机名 / 本机网卡 IP）。 */
bool_t remote_disc_is_local(const remote_disc_t* d);
/** 获取本机优先的局域网 IPv4 地址（给二维码分享链接用；无可用局域网网卡时回退 127.0.0.1 并返回 FALSE）。 */
bool_t remote_local_lan_ip(char* out, size_t cap);
bool_t remote_merge_catalog(catalog_t* c);
/** 只拉取/合并一台主机的项目与会话（可在后台线程用主机配置副本调用）。 */
bool_t remote_merge_catalog_host(catalog_t* c, const remote_host_t* h);

/** 打开/订阅远程或本机 Hub 会话：握手与 subscribe 成功后返回连接（后续读写按 pi RPC JSONL 封装/解包）。 */
remote_conn_t* remote_connect_open(const remote_host_t* h, const char* cwd,
                                   const char* session_path, char** err_msg);
/** 带 fromSeq 与 clientId 的显式订阅接口（断线重连补发与测试用）。 */
remote_conn_t* remote_connect_subscribe(const remote_host_t* h, const char* cwd,
                                        const char* session_path, int64_t from_seq,
                                        const char* client_id, char** err_msg);
/** 当前 Hub 订阅连接已收到的最新事件序号。 */
int64_t remote_conn_hub_seq(const remote_conn_t* c);
/** 最近一次 hello 是否标记了 needResync。 */
bool_t remote_conn_need_resync(const remote_conn_t* c);

/** 读一块字节：>0 读到，0 EOF，<0 错误。阻塞直到有数据或断开。 */
int32_t remote_conn_read(remote_conn_t* c, char* buf, int32_t cap);
/** 写一行（自动补 \n；Hub 模式下自动封装为 __hub input）。 */
bool_t remote_conn_write_line(remote_conn_t* c, const char* line, int32_t len);
/** 中断连接等待（shutdown socket，但不释放内存；用于另一个线程阻塞读时先唤醒）。 */
void remote_conn_shutdown(remote_conn_t* c);
/** 关闭连接（仅断开订阅，不杀 Hub 上的 pi 子进程）。 */
void remote_conn_close(remote_conn_t* c);

/* -------------------- 异步加密连接（单线程 WASM / 事件驱动客户端共用） -------------------- */

typedef struct _remote_async_t remote_async_t;

typedef void (*remote_async_on_ready_t)(void* ctx, remote_async_t* c);
typedef void (*remote_async_on_json_t)(void* ctx, remote_async_t* c, const char* json_line);
typedef void (*remote_async_on_close_t)(void* ctx, remote_async_t* c, const char* err);

typedef struct _remote_async_cbs_t {
  remote_async_on_ready_t on_ready;
  remote_async_on_json_t on_json;
  remote_async_on_close_t on_close;
  void* ctx;
} remote_async_cbs_t;

/** 异步建立 WebSocket + PIGUI2 加密连接（url 如 ws://127.0.0.1:8765/ 或 wss://...）。 */
remote_async_t* remote_async_connect(const char* url, const char* token,
                                     const remote_async_cbs_t* cbs, char** err_msg);
/** 发送一行加密 JSON（不含尾换行，内部自动补 \n 并用 AES-256-GCM 封装进 WS binary 帧）。 */
bool_t remote_async_send_json(remote_async_t* c, const char* json_line);
/** 驱动非阻塞接收（WASM 下为空操作，桌面测试时可调用）。 */
void remote_async_poll(remote_async_t* c, int32_t timeout_ms);
bool_t remote_async_is_ready(const remote_async_t* c);
void remote_async_close(remote_async_t* c);

/* -------------------- Hub 纯协议辅助（WS 帧编解码已下沉至 AWTK tkc/websocket.h） -------------------- */

/** 把一行 pi RPC JSON 包装为 __hub input JSON（不含尾换行，返回 TKMEM 字符串）。 */
char* remote_hub_wrap_input(const char* client_id, const char* pi_json_line);
/** 解包一行 __hub JSON 为原始 pi RPC JSON（不含尾换行，返回 TKMEM 字符串，可为 NULL）。 */
bool_t remote_hub_unwrap_line(const char* hub_json_line, int64_t* io_seq, bool_t* out_need_resync,
                              char** out_pi_json);

#endif /*PIGUI_REMOTE_H*/
