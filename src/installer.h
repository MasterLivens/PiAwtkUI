/**
 * \file installer.h
 * \brief Node.js / pi 的检测、安装计划与安装进程管理。
 */
#ifndef PIGUI_INSTALLER_H
#define PIGUI_INSTALLER_H

#include "awtk.h"
#include "util.h"

typedef struct _installer_task_t installer_task_t;

/** Node.js 安装计划（安装目录、系统盘剩余空间和界面展示用的命令摘要）。 */
typedef struct _installer_plan_t {
  char dir[256];
  bool_t drive_low;
  double drive_free_gb;
  char* tool;
  char* meta;
} installer_plan_t;

void installer_plan_init(installer_plan_t* plan);
void installer_plan_clear(installer_plan_t* plan);

/** 检测本机是否已安装 Node.js + npm。 */
bool_t installer_has_node(void);

/** 检测本机是否已安装 pi（或已配置 PIGUI_PI_CMD）。 */
bool_t installer_pi_installed(void);

/**
 * 异步启动 Node.js LTS 安装。
 * 平台相关命令/目录由 awtk platform_* 提供；可用 PIGUI_NODE_INSTALL_CMD 覆盖命令。
 * plan 可为 NULL；非 NULL 时成功或失败都会填入平台返回的安装计划（用完 installer_plan_clear）。
 */
installer_task_t* installer_node_start(installer_plan_t* plan, char** err_msg);

/**
 * 异步启动 pi 安装进程（默认 npm install -g @earendil-works/pi-coding-agent，
 * 可用 PIGUI_PI_INSTALL_CMD 覆盖）。
 */
installer_task_t* installer_pi_start(char** err_msg);

/** 异步启动 pi 官方安装脚本兜底（平台命令由 awtk platform_build_pi_install_command 提供）。 */
installer_task_t* installer_pi_script_start(char** err_msg);

/** 打开独立交互式控制台运行 pi（配置模型 / API key）。 */
bool_t installer_open_config_console(const char* cwd, char** err_msg);

/** 非阻塞拉取安装进程的新增输出并检查是否结束。 */
bool_t installer_poll(installer_task_t* inst, sb_t* out_text, bool_t* out_done, int32_t* out_code);

/** 停止（若仍在跑）并释放安装任务资源。 */
void installer_close(installer_task_t* inst);

#endif /*PIGUI_INSTALLER_H*/
