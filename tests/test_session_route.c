/**
 * \file test_session_route.c
 * \brief 会话状态/切换路径决策的纯逻辑单元测试。
 *
 * 覆盖：
 *  - session_turn_active：streaming / waiting / 已发出未收到 agent_start 的组合；
 *  - session_state_classify：进程存活 × 本轮是否在跑 → 空闲/已打开/运行中；
 *  - session_route_decide：点会话时的全部分支（忽略、当前会话、接回后台、复用前台切换、
 *    另起进程绑定、起进程再切换），以及死进程不算已有进程等边界；
 *  - session_sel_mode_keep：多选取消到 0 个时自动退出多选。
 */
#include "test.h"
#include "session_route.h"

static session_route_t decide(bool_t has_target, bool_t target_is_fg, bool_t target_bg,
                              bool_t fg_exists, bool_t fg_alive, bool_t fg_busy,
                              bool_t same_project) {
  session_route_input_t in;
  memset(&in, 0, sizeof(in));
  in.has_target = has_target;
  in.target_is_fg = target_is_fg;
  in.target_has_bg_alive = target_bg;
  in.fg_exists = fg_exists;
  in.fg_alive = fg_alive;
  in.fg_busy = fg_busy;
  in.fg_same_project = same_project;
  return session_route_decide(&in);
}

void test_session_route(void) {
  /* 这一轮是否还在进行：三个信号任意一个为真都算忙 */
  TEST_ASSERT_FALSE(session_turn_active(FALSE, FALSE, FALSE));
  TEST_ASSERT_TRUE(session_turn_active(TRUE, FALSE, FALSE));
  TEST_ASSERT_TRUE(session_turn_active(FALSE, TRUE, FALSE));
  TEST_ASSERT_TRUE(session_turn_active(FALSE, FALSE, TRUE));
  TEST_ASSERT_TRUE(session_turn_active(TRUE, TRUE, TRUE));

  /* 会话三态：死进程无论 busy 都是空闲；活着看 busy */
  TEST_ASSERT_INT_EQ((int)session_state_classify(FALSE, FALSE), (int)SS_IDLE);
  TEST_ASSERT_INT_EQ((int)session_state_classify(FALSE, TRUE), (int)SS_IDLE);
  TEST_ASSERT_INT_EQ((int)session_state_classify(TRUE, FALSE), (int)SS_OPEN);
  TEST_ASSERT_INT_EQ((int)session_state_classify(TRUE, TRUE), (int)SS_BUSY);

  /* 目标无效 / 目标就是当前前台会话 */
  TEST_ASSERT_INT_EQ((int)session_route_decide(NULL), (int)SESSION_ROUTE_IGNORE);
  TEST_ASSERT_INT_EQ((int)decide(FALSE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE),
                     (int)SESSION_ROUTE_IGNORE);
  TEST_ASSERT_INT_EQ((int)decide(TRUE, TRUE, FALSE, TRUE, TRUE, TRUE, TRUE),
                     (int)SESSION_ROUTE_NOOP);
  TEST_ASSERT_INT_EQ((int)decide(TRUE, TRUE, FALSE, FALSE, FALSE, FALSE, FALSE),
                     (int)SESSION_ROUTE_NOOP);

  /* 目标已有存活的后台进程：不管前台是否存在/忙不忙/同不同项目，都接回后台进程 */
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, TRUE, TRUE, TRUE, FALSE, TRUE),
                     (int)SESSION_ROUTE_PROMOTE);
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, TRUE, TRUE, TRUE, TRUE, TRUE),
                     (int)SESSION_ROUTE_PROMOTE);
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, TRUE, TRUE, TRUE, TRUE, FALSE),
                     (int)SESSION_ROUTE_PROMOTE);
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, TRUE, FALSE, FALSE, FALSE, FALSE),
                     (int)SESSION_ROUTE_PROMOTE);

  /* 没有前台进程（或前台已死）→ 先起进程再 switch_session */
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, FALSE, FALSE, FALSE, FALSE, FALSE),
                     (int)SESSION_ROUTE_START_SWITCH);
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, FALSE, TRUE, FALSE, FALSE, TRUE),
                     (int)SESSION_ROUTE_START_SWITCH);
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, FALSE, TRUE, FALSE, TRUE, TRUE),
                     (int)SESSION_ROUTE_START_SWITCH);

  /* 前台活着且空闲、同项目 → 复用前台进程发 switch_session */
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, FALSE, TRUE, TRUE, FALSE, TRUE),
                     (int)SESSION_ROUTE_REUSE_SWITCH);

  /* 前台活着但这轮在跑（streaming / 刚发出未收到 agent_start）→ 不能复用，
     前台转后台，另起绑定目标会话的进程 */
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, FALSE, TRUE, TRUE, TRUE, TRUE),
                     (int)SESSION_ROUTE_SPAWN_BOUND);

  /* 前台活着且空闲，但跨项目 → 同样另起进程，不能拿有 cwd 的进程乱切 */
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, FALSE, TRUE, TRUE, FALSE, FALSE),
                     (int)SESSION_ROUTE_SPAWN_BOUND);
  TEST_ASSERT_INT_EQ((int)decide(TRUE, FALSE, FALSE, TRUE, TRUE, TRUE, FALSE),
                     (int)SESSION_ROUTE_SPAWN_BOUND);

  /* 多选模式：取消最后一个勾选项后自动退出 */
  TEST_ASSERT_FALSE(session_sel_mode_keep(FALSE, 0));
  TEST_ASSERT_FALSE(session_sel_mode_keep(FALSE, 1));
  TEST_ASSERT_FALSE(session_sel_mode_keep(TRUE, 0));
  TEST_ASSERT_FALSE(session_sel_mode_keep(TRUE, -1));
  TEST_ASSERT_TRUE(session_sel_mode_keep(TRUE, 1));
  TEST_ASSERT_TRUE(session_sel_mode_keep(TRUE, 8));
}
