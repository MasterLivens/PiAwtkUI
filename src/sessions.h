/**
 * \file sessions.h
 * \brief 读取 Pi 原生会话目录（~/.pi/agent/sessions），按项目分组。
 */
#ifndef PIGUI_SESSIONS_H
#define PIGUI_SESSIONS_H

#include "awtk.h"
#include "util.h"

typedef struct _session_info {
  char* path;
  char* id;
  char* cwd;
  char* title;
  int64_t mtime_ms;
} session_info_t;

typedef struct _project {
  char* dir;
  char* name;
  session_info_t** items;
  int32_t n;
  int32_t cap;
  bool_t collapsed;
  bool_t added;   /* 用户手动添加的项目（尚无会话） */
  int64_t mtime_ms;
} project_t;

typedef struct _catalog {
  project_t** v;
  int32_t n;
  int32_t cap;
  char* root;   /* 会话目录 */
  int32_t total;
} catalog_t;

void catalog_init(catalog_t* c);
void catalog_free(catalog_t* c);
/** 扫描会话目录（快速：只读每个会话文件开头）。 */
void catalog_scan(catalog_t* c);
project_t* catalog_find_project(catalog_t* c, const char* dir);

/**
 * @method sessions_path_same
 * 比较两个文件/目录路径是否是同一个（忽略 '\' 与 '/'、忽略大小写）。
 * pi 报出来的路径是正斜杠，磁盘扫描出来的带反斜杠，命令行传进来的又是一种，
 * 直接 tk_str_eq 会把同一个项目拆成两组（侧栏里出现两个同名项目，一组是空的）。
 * @param a 路径
 * @param b 路径
 * @return 是否相同
 */
bool_t sessions_path_same(const char* a, const char* b);
project_t* catalog_add_project(catalog_t* c, const char* dir);
const char* sessions_root_dir(void);

/** 读取单个会话文件的头部信息（用于直接打开某个 .jsonl）。 */
session_info_t* session_info_load(const char* path);
void session_info_destroy(session_info_t* s);

#endif /*PIGUI_SESSIONS_H*/
