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
project_t* catalog_add_project(catalog_t* c, const char* dir);
const char* sessions_root_dir(void);

/** 读取单个会话文件的头部信息（用于直接打开某个 .jsonl）。 */
session_info_t* session_info_load(const char* path);
void session_info_destroy(session_info_t* s);

#endif /*PIGUI_SESSIONS_H*/
