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
  char* host_id; /* NULL/空 = 本机；否则为 remote_host_t.name */
  int64_t mtime_ms;
  bool_t damaged; /* TRUE = 缺失 {"type":"session"} 头，损坏不可打开（但可删除） */
  char* agent_kind; /* 后端 Agent 类型（NULL/空 或 "pi" 表示 Pi，默认保持简洁） */
} session_info_t;

typedef struct _project {
  char* dir;
  char* name;
  char* host_id; /* NULL/空 = 本机 */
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
project_t* catalog_find_project_host(catalog_t* c, const char* dir, const char* host_id);
project_t* catalog_add_project_host(catalog_t* c, const char* dir, const char* host_id);
/** 把远程扫描到的一条会话加进项目（host_id 取自 project->host_id）。 */
void catalog_add_remote_session(project_t* p, const char* path, const char* id, const char* cwd,
                                const char* title, int64_t mtime_ms);
void catalog_add_remote_session_ex(project_t* p, const char* path, const char* id, const char* cwd,
                                   const char* title, int64_t mtime_ms, bool_t damaged);
void catalog_add_remote_session_ex2(project_t* p, const char* path, const char* id, const char* cwd,
                                    const char* title, int64_t mtime_ms, bool_t damaged,
                                    const char* agent_kind);
/** 后端 Agent 微章（非 Pi 返回如 "[Codex]"，Pi 返回 ""）。 */
const char* agent_kind_badge(const char* agent_kind);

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
/** path 是否严格位于会话根目录内部（归一化后校验，拒绝 .. 段）。 */
bool_t sessions_path_is_inside_root(const char* path);
project_t* catalog_add_project(catalog_t* c, const char* dir);
const char* sessions_root_dir(void);

/** 读取单个会话文件的头部信息（用于直接打开某个 .jsonl）。 */
session_info_t* session_info_load(const char* path);
void session_info_destroy(session_info_t* s);

/**
 * @method sessions_trash_dir
 * 删会话时放东西的回收目录（%LOCALAPPDATA%/piGui/trash）。
 * @return 新分配的字符串（调用方 TKMEM_FREE）
 */
char* sessions_trash_dir(void);

/**
 * @method sessions_delete_file
 * 删一个会话文件。默认不真删：挪到 trash/<时间戳>/<项目名>/ 里，
 * 后悔了能从那儿拷回去（只有 PIGUI_PURGE=1 才真删，给开发/测试用）。
 * @param path 会话文件路径（catalog 里那种）
 * @param dst 带出挪到哪了（可空；真删时为空）
 * @param dst_size dst 的容量
 * @return 是否成功
 */
bool_t sessions_delete_file(const char* path, char* dst, size_t dst_size);

/**
 * @method sessions_undelete
 * 撤销删除：把回收目录里那份挪回 orig_path（原来的位置）。
 * @param trash_path 回收目录里那份的路径
 * @param orig_path 原来在会话目录里的路径
 * @param dst 可选：挪好之后的实际路径（名字撞了会另起）
 * 返回 TRUE 表示放回去了。
 */
bool_t sessions_undelete(const char* trash_path, const char* orig_path, char* dst,
                         size_t dst_size);

/**
 * @method sessions_rename_file
 * 给会话改名：往会话 .jsonl 文件末尾追加一条标准 pi `session_info` 记录
 * (`{"type":"session_info","name":"..."}`)，piGui 和 pi CLI 都能识别。
 * @param path 会话文件路径
 * @param new_title 新名字（UTF-8，非空）
 * @return 成功返回 TRUE
 */
bool_t sessions_rename_file(const char* path, const char* new_title);

#endif /*PIGUI_SESSIONS_H*/
