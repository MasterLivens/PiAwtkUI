/**
 * \file session_route.h
 * \brief 会话状态与切换路径的纯决策逻辑（无界面/无进程依赖，便于单元测试）。
 */
#ifndef PIGUI_SESSION_ROUTE_H
#define PIGUI_SESSION_ROUTE_H

#include "awtk.h"

/** 会话三态：没进程 / 进程在但闲着 / 这一轮真在跑。 */
typedef enum _session_state {
  SS_IDLE = 0,
  SS_OPEN,
  SS_BUSY
} session_state_t;

/** 点会话时应该走哪条路径。 */
typedef enum _session_route_t {
  SESSION_ROUTE_IGNORE = 0,   /* 目标会话无效 */
  SESSION_ROUTE_NOOP,         /* 目标就是当前前台会话 */
  SESSION_ROUTE_PROMOTE,      /* 目标已有存活的后台进程，接回它 */
  SESSION_ROUTE_REUSE_SWITCH, /* 前台空闲且同项目：复用前台进程发 switch_session */
  SESSION_ROUTE_SPAWN_BOUND,  /* 前台正在跑或跨项目：前台转后台，另起进程绑目标会话 */
  SESSION_ROUTE_START_SWITCH, /* 没有存活前台进程：先起进程再发 switch_session */
} session_route_t;

typedef struct _session_route_input_t {
  bool_t has_target;
  bool_t target_is_fg;
  bool_t target_has_bg_alive;
  bool_t fg_exists;
  bool_t fg_alive;
  bool_t fg_busy;         /* 前台这一轮真在跑（含刚发出、还没收到 agent_start 的等待期） */
  bool_t fg_same_project; /* 目标会话和前台当前项目目录相同 */
} session_route_input_t;

/** 这一轮是否还在进行中（streaming / 等首字 / 已发出未收到 agent_start）。 */
bool_t session_turn_active(bool_t streaming, bool_t waiting, bool_t has_run_started);

/** 由“进程是否存活 + 这一轮是否在跑”算会话三态。 */
session_state_t session_state_classify(bool_t alive, bool_t busy);

/** 点会话时的路径选择决策。 */
session_route_t session_route_decide(const session_route_input_t* in);

/** 多选模式下：一个都没选中时自动退出多选。 */
bool_t session_sel_mode_keep(bool_t sel_mode, int32_t sel_count);

#endif /*PIGUI_SESSION_ROUTE_H*/
