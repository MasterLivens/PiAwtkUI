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
#include "util.h"

typedef struct _pi_t pi_t;
typedef struct _pi_install_t pi_install_t;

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

/** 检测本机是否已安装 Node.js + npm。 */
bool_t pi_has_node(void);

/** 检测本机是否已安装 pi（或已配置 PIGUI_PI_CMD）。 */
bool_t pi_is_installed(void);

/**
 * 查询本次 Node.js 安装目标路径（Windows 下检查 C 盘是否 < 4 GB）。
 * @param out_dir   输出目标路径（如 "D:\\nodejs" 或 "C:\\Program Files\\nodejs"）
 * @param cap       out_dir 缓冲区大小
 * @param out_c_low 可选：TRUE 表示 C 盘剩余不足 4 GB 而自动改盘
 * @param out_c_gb  可选：C 盘当前剩余空间（GB）
 * @return TRUE 表示获取到有效路径信息（Windows），FALSE 表示非 Windows 或自定义命令
 */
bool_t pi_node_install_plan(char* out_dir, size_t cap, bool_t* out_c_low, double* out_c_gb);

/**
 * 异步启动 Node.js LTS 安装（Windows 优先 winget，无 winget 时自动打开 nodejs.org）。
 * 可用环境变量 `PIGUI_NODE_INSTALL_CMD` 覆盖命令。
 */
pi_install_t* pi_install_node_start(char** err_msg);

/**
 * 异步启动 pi 安装进程（默认执行 `npm install -g @earendil-works/pi-coding-agent`，
 * 可用环境变量 `PIGUI_PI_INSTALL_CMD` 覆盖）。
 * 失败（例如找不到 npm/node）时返回 NULL 并写入 err_msg（调用方 TKMEM_FREE）。
 */
pi_install_t* pi_install_start(char** err_msg);

/**
 * 异步启动 pi 官方安装脚本兜底：
 * Windows: `powershell -NoProfile -ExecutionPolicy Bypass -Command "irm https://pi.dev/install.ps1 | iex"`
 * POSIX:   `curl -fsSL https://pi.dev/install.sh | sh`
 */
pi_install_t* pi_install_script_start(char** err_msg);

/**
 * 打开独立交互式控制台运行 pi，供用户配置模型 / API key（例如执行 /login）。
 */
bool_t pi_open_config_console(const char* cwd, char** err_msg);

/**
 * 非阻塞拉取安装进程的新增输出并检查是否结束。
 * @return 有新增输出或进程刚结束返回 TRUE
 */
bool_t pi_install_poll(pi_install_t* inst, sb_t* out_text, bool_t* out_done, int32_t* out_code);

/** 停止（若仍在跑）并释放安装任务资源。 */
void pi_install_close(pi_install_t* inst);

#endif /*PIGUI_PI_H*/
