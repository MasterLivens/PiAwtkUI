/**
 * \file pi.h
 * \brief 启动 `pi --mode rpc` 子进程并按 JSONL 收发命令与事件。
 *
 * 平台相关部分（进程/管道/线程）集中在本文件，便于后续移植 macOS/Linux。
 */
#ifndef PIGUI_PI_H
#define PIGUI_PI_H

#include <cJSON.h>
#include "awtk.h"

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
 * @param session_path 要绑定的会话文件（可为 NULL = 新会话）；由本模块按
 *        Windows 命令行规则转义后拼成 --session 参数，调用方不要自己加引号。
 */
bool_t pi_start(pi_t* pi, const char* cwd, const char* session_path, pi_record_cb_t cb,
                void* cb_ctx, char** err_msg);

bool_t pi_is_alive(pi_t* pi);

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
