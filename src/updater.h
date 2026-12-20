/**
 * \file updater.h
 * \brief 从 GitHub Releases 检查并下载新版本，准备升级包，退出时由独立脚本替换并重启。
 */
#ifndef PIGUI_UPDATER_H
#define PIGUI_UPDATER_H

#include "awtk.h"

typedef enum _updater_state_t {
  UPDATER_IDLE = 0,
  UPDATER_CHECKING,
  UPDATER_UP_TO_DATE,
  UPDATER_DOWNLOADING,
  UPDATER_PREPARING,
  UPDATER_READY,
  UPDATER_APPLYING,
  UPDATER_ERROR
} updater_state_t;

typedef struct _updater_status_t {
  updater_state_t state;
  bool_t has_update;
  char current_version[32];
  char latest_version[32];
  char asset_name[256];
  char message[512];
  int32_t progress; /* 0..100；-1 表示总大小未知 */
  int64_t downloaded;
  int64_t total_size;
  char download_path[1024];
} updater_status_t;

void updater_init(void);
void updater_shutdown(void);
void updater_get_status(updater_status_t* out);
/** 开始检查 GitHub 最新版本；发现新版本时后台下载并解压准备，不阻塞界面。 */
bool_t updater_start_check(void);
/** 启动独立升级脚本替换安装目录并重启新版本；成功后调用方应退出主循环。 */
bool_t updater_start_apply(void);
bool_t updater_is_busy(void);
/** 统计同一安装目录下除了当前进程以外还在运行的 piGui 实例数量。 */
int32_t updater_count_other_instances(void);

/* 纯函数，供单元测试直接覆盖 */
int32_t updater_compare_versions(const char* a, const char* b);
/** platform: 0=Windows, 1=Linux, 2=macOS */
bool_t updater_asset_matches(const char* asset_name, const char* version, int32_t platform);
/** 升级包里拿标准 exe（pigui.exe / pigui）；如果当前 exe 被用户改名，则再复制成当前名字。 */
bool_t updater_prepare_payload_exe(const char* payload, const char* cur_exe, char** err_msg);

#endif /*PIGUI_UPDATER_H*/
