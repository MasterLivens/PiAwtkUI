/**
 * \file session_route.c
 * \brief 会话状态与切换路径的纯决策逻辑。
 */
#include "session_route.h"

bool_t session_turn_active(bool_t streaming, bool_t waiting, bool_t has_run_started) {
  return (streaming || waiting || has_run_started) ? TRUE : FALSE;
}

session_state_t session_state_classify(bool_t alive, bool_t busy) {
  if (!alive) return SS_IDLE;
  return busy ? SS_BUSY : SS_OPEN;
}

session_route_t session_route_decide(const session_route_input_t* in) {
  if (in == NULL || !in->has_target) return SESSION_ROUTE_IGNORE;
  if (in->target_is_fg) return SESSION_ROUTE_NOOP;
  if (in->target_has_bg_alive) return SESSION_ROUTE_PROMOTE;
  if (!in->fg_exists || !in->fg_alive) return SESSION_ROUTE_START_SWITCH;
  if (!in->fg_busy && in->fg_same_project) return SESSION_ROUTE_REUSE_SWITCH;
  return SESSION_ROUTE_SPAWN_BOUND;
}

bool_t session_sel_mode_keep(bool_t sel_mode, int32_t sel_count) {
  return (sel_mode && sel_count > 0) ? TRUE : FALSE;
}
