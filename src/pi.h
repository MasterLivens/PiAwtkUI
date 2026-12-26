/**
 * \file pi.h
 * \brief 启动 `pi --mode rpc` 子进程并按 JSONL 收发命令与事件。
 *
 * 平台相关实现（进程/管道/线程）在 awtk；可执行文件查找与安装逻辑分别在
 * pi_launch.* 和 installer.*。
 */
#ifndef PIGUI_PI_H
#define PIGUI_PI_H

#include <cJSON.h>
#include "awtk.h"
#include "remote.h"
#include "util.h"

typedef struct _pi_t pi_t;

/**
 * 记录回调。在主线程由 pi_pump 调用，rec 为借用指针（回调返回后释放）。
 * 进程退出时 rec 为合成记录 {"type":"__process_exit","exitCode":n}。
 */
typedef void (*pi_record_cb_t)(void* ctx, cJSON* rec);

pi_t* pi_create(void);
void pi_destroy(pi_t* pi);

/**
 * 在 cwd 下启动 pi --mode rpc。
 * @param extra_args 追加到命令行的参数（可为 NULL），如 "--no-session"。
 */
bool_t pi_start(pi_t* pi, const char* cwd, const char* extra_args, pi_record_cb_t cb, void* cb_ctx,
                char** err_msg);

/** 通过显式 remote_host_t 连接本机或远端 Session Hub（不依赖 hosts.json）。 */
bool_t pi_start_hub(pi_t* pi, const remote_host_t* host, const char* cwd, const char* session_path,
                    pi_record_cb_t cb, void* cb_ctx, char** err_msg);

/** 连接远程 pigui-agent 并在远端启动 pi --mode rpc（可选绑定 session_path）。 */
bool_t pi_start_remote(pi_t* pi, const char* host_id, const char* cwd, const char* session_path,
                       pi_record_cb_t cb, void* cb_ctx, char** err_msg);

bool_t pi_is_alive(pi_t* pi);
/** 当前 pi 会话是否正通过本机/远端 Session Hub 运行（而非直接本地子进程）。 */
bool_t pi_is_hub(pi_t* pi);

/**
 * 发送一条命令，command 会被接管（所有权转移）。
 * 若 id_prefix 非 NULL，自动补充 "id"，并把分配的 id 返回（调用者释放）。
 */
char* pi_send(pi_t* pi, cJSON* command, const char* id_prefix);

/** 发送没有参数的命令，例如 {"type":"get_state"}。 */
bool_t pi_send_simple(pi_t* pi, const char* type);

/**
 * 从子进程 stdout 读取并分发记录，最多 max 条。
 * @return 实际分发的条数。
 */
int32_t pi_pump(pi_t* pi, int32_t max);

/** 关闭 stdin 请求有序退出，随后回收进程。 */
void pi_stop(pi_t* pi);

const char* pi_cwd(pi_t* pi);
const char* pi_last_error(pi_t* pi);
/** 已分发记录条数（诊断用）。 */
int32_t pi_record_count(pi_t* pi);

#endif /*PIGUI_PI_H*/
