/**
 * \file pi_launch.h
 * \brief 查找 pi / Node.js 可执行文件并拼装启动参数。
 */
#ifndef PIGUI_PI_LAUNCH_H
#define PIGUI_PI_LAUNCH_H

#include "awtk.h"

/** 记录自定义 Node.js 安装目录（Windows 自动换盘安装时写进状态目录 node_dir.txt）。 */
void pi_save_custom_node_dir(const char* dir);

/** 查找 Node.js（PATH、nvm/volta 等平台目录、自定义安装目录）。返回 TKMEM 字符串，需释放。 */
char* pi_find_node_bin(void);

/** 查找 npm（PATH、自定义 Node.js 安装目录、node 所在目录）。返回 TKMEM 字符串，需释放。 */
char* pi_find_npm_bin(void);

/**
 * 拼装启动 pi 的参数数组（PIGUI_PI_CMD > pi-launcher.js + node > PATH 里的 pi）。
 * @param extra_args 追加参数（可为 NULL）。
 * @param want_rpc 是否加 "--mode rpc"。
 * @param describe 输出可读命令行（调用方 TKMEM_FREE）。
 * @return NULL 结尾的 argv（pi_free_argv 释放），找不到 pi 返回 NULL。
 */
char** pi_build_argv(const char* extra_args, bool_t want_rpc, char** describe);

/** 释放 pi_build_argv 返回的 argv 数组。 */
void pi_free_argv(char** argv);

#endif /*PIGUI_PI_LAUNCH_H*/
