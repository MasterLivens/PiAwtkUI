#!/usr/bin/env bash
# 开发用回归测试（只给开发跑，不进正式包）
#
# 验证「右键删会话 / 多选批量删」：
#   用例 1：右键会话行 → 菜单「Delete (move to trash)」→ 直接进回收（单条可撤销，不弹确认）
#           → 会话文件挪进 %LOCALAPPDATA%\piGui\trash\，侧栏少一行
#   用例 2：右键另一行 → 「Select sessions to delete…」进多选 → 再点一行勾选
#           → 顶上那条「Delete」→ 确认框「确定」→ 两个都进回收
#   用例 3：确认框按「取消」→ 文件还在
#   用例 4：右键项目行 → 菜单里有「Delete all sessions in this project (…)」，按 Cancel 不删
#
# 跑法：tools/test_del_session.sh
# 前提：build_ft/pigui.exe 已编好。
#
# 用的是真鼠标（右键那一发靠 tools/typeit.exe --rclickwin）：AWTK 里右键 = 鼠标抬起时
# 发 EVT_CONTEXT_MENU，所以这条测的是用户实际走的那条路，不是绕过去的钩子。
# 坐标从日志「位置 … 中心=X,Y 尺=… text=…」抓（PIGUI_POS=1），并且 PIGUI_POSLOOP=1
# 让界面变了以后还能拿到新坐标（进多选模式时会话列表整体往下挪了一段）。
#
# 没覆盖：正在跑的会话被删时先停进程那条路（要真 pi，断言不好写）。

set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD" 2>/dev/null || echo "$PWD")
ROOTF=${ROOTW//\\//}
EXE="$PWD/build_ft/pigui.exe"
TYPEIT="$PWD/tools/typeit.exe"
TMP="$PWD/.tmptest/del"
SESS="$TMP/sess/pD"
PROJ="$TMP/projD"
LOG="$TMP/test.log"

fail=0
ok()   { echo "  通过：$1"; }
bad()  { echo "  失败：$1"; fail=1; }
kill_app() { taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 1; }

if [ ! -x "$EXE" ] || [ ! -x "$TYPEIT" ]; then
  echo "先编 build_ft/pigui.exe 和 tools/typeit.exe"
  exit 1
fi

# 回收目录（%LOCALAPPDATA%\piGui\trash）
LOCAL=$(powershell -NoProfile -Command 'Write-Output $env:LOCALAPPDATA' 2>/dev/null | tr -d '\r\n')
TRASH=$(cygpath -u "$LOCAL" 2>/dev/null)/piGui/trash

rm -rf "$TMP"; mkdir -p "$SESS" "$PROJ"
# json 里的 cwd 用正斜杠（反斜杠在 json 里是非法转义，cwd 会丢，项目分组就错了）
for n in keepK delB delC delD; do
  printf '{"type":"session","id":"%s","cwd":"%s/.tmptest/del/projD"}\n{"type":"message","message":{"role":"user","content":"%s"}}\n' "$n" "$ROOTF" "$n" > "$SESS/$n.jsonl"
done

start_app() {
  rm -f "$LOG"
  kill_app   # 上一个实例的窗口还在的话，真鼠标会点到它身上（同一个标题，看不出来）
  ( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_LOG="$ROOTW/.tmptest/del/test.log" \
      PI_CODING_AGENT_SESSION_DIR="$ROOTW\\.tmptest\\del\\sess" \
      PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js notify" \
      PIGUI_POS=1 PIGUI_POSLOOP=1 PIGUI_ROWS=1 PIGUI_LANG=en PIGUI_SCALE=1.0 ./pigui.exe >/dev/null 2>&1 & )
  sleep 3
  "$TYPEIT" --raise >>"$TMP/typeit.log" 2>&1
  # 日志是分块刷盘的：等「位置」那批行真到磁盘上再抓坐标
  for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16; do
    grep -qa "位置 btn_send " "$LOG" && return 0
    sleep 0.5
  done
  echo "  日志里迟迟没有「位置」行（PIGUI_POS=1 没生效？窗口没建起来？）"
}

# 从日志里按「控件名」抓中心坐标（PIGUI_POSLOOP 会一遍遍打，所以取最后一遍的）
pos_of() {
  local line x y i
  line=""
  for i in 1 2 3 4 5 6 7 8 9 10; do
    line=$(grep "位置 $1 " "$LOG" | tail -1 || true)
    [ -n "$line" ] && break
    sleep 0.4
  done
  [ -z "$line" ] && return 1
  x=$(printf '%s' "$line" | sed -n 's/.*中心=\([0-9-]*\),.*/\1/p')
  y=$(printf '%s' "$line" | sed -n 's/.*,\([0-9-]*\) 尺=.*/\1/p')
  if [ -z "$x" ] || [ -z "$y" ]; then return 1; fi
  echo "$x $y"
}

# 按文案抓坐标（侧栏行、菜单项没名字，只能靠 text= 认）。
# 注意：多选模式里会话行的文案前面多了勾/框（“☐ delD”），所以这里只按子串找，
# 不要写成 text=delD。
txy() {
  local line x y i
  line=""
  for i in 1 2 3 4 5 6 7 8 9 10 11 12; do
    line=$(grep "中心=" "$LOG" | grep -F "$1" | tail -1 || true)
    [ -n "$line" ] && break
    sleep 0.4
  done
  [ -z "$line" ] && return 1
  x=$(printf '%s' "$line" | sed -n 's/.*中心=\([0-9-]*\),.*/\1/p')
  y=$(printf '%s' "$line" | sed -n 's/.*,\([0-9-]*\) 尺=.*/\1/p')
  if [ -z "$x" ] || [ -z "$y" ]; then return 1; fi
  echo "$x $y"
}

lclick_until() {
  local x=$1 y=$2 pat=$3 n
  for n in 1 2 3; do
    "$TYPEIT" --clickwin "$x" "$y" >>"$TMP/typeit.log" 2>&1
    for k in 1 2 3 4 5 6 7 8; do
      grep -qa "$pat" "$LOG" && return 0
      sleep 0.4
    done
  done
  return 1
}

rclick_until() {
  local x=$1 y=$2 pat=$3 n
  for n in 1 2 3; do
    "$TYPEIT" --rclickwin "$x" "$y" >>"$TMP/typeit.log" 2>&1
    for k in 1 2 3 4 5 6 7 8; do
      grep -qa "$pat" "$LOG" && return 0
      sleep 0.4
    done
  done
  return 1
}

wait_log() {  # 等日志里出现某句话
  local pat=$1 k
  for k in 1 2 3 4 5 6 7 8 9 10; do
    grep -qa "$pat" "$LOG" && return 0
    sleep 0.4
  done
  return 1
}

wait_log2() {  # 等日志里出现两句中的任意一句（计数写在条里还是顶部标题里都算）
  local k
  for k in 1 2 3 4 5 6 7 8 9 10; do
    if grep -qa "$1" "$LOG" || grep -qa "$2" "$LOG"; then return 0; fi
    sleep 0.4
  done
  return 1
}

kill_app

echo "== 用例 1：右键会话行 → 删一个（不弹确认）→ 菜单里撤销 =="
start_app
if ! p=$(txy delB); then echo "  日志里找不到「delB」那行的坐标"; kill_app; exit 1; fi
set -- $p; RX=$1; RY=$2
echo "  delB 那行中心 = $RX,$RY"
if ! rclick_until "$RX" "$RY" "右键会话行"; then
  bad "右键没触发菜单（AWTK 没把右键发成 EVT_CONTEXT_MENU？或这点没落在那行上）"
  kill_app
else
  ok "右键会话行认出来了"
  if ! p=$(txy "Delete (move to trash)"); then
    bad "菜单里没看到「Delete (move to trash)」这一项"
  else
    set -- $p
    if ! lclick_until "$1" "$2" "右键菜单选了"; then bad "点菜单项没反应"; else ok "点中了「Delete (move to trash)」"; fi
    # 单条、没在跑的会话：删它是可反悔的 → 不该有确认框挡路（要确认的是批量和在跑的那两种）
    if wait_log "步骤：删会话 成=1"; then ok "直接删掉了 1 个（日志：$(grep -a '步骤：删会话' "$LOG" | tail -1 | sed 's/.*piGui: //')）"; else bad "没有「删会话 成=1」这行"; fi
    if grep -qa "打弹窗控件树位置 dlg_confirm" "$LOG"; then bad "可撤销的单次删除还弹了确认框"; else ok "没弹确认框"; fi
    if [ -f "$SESS/delB.jsonl" ]; then bad "会话文件还在原处（应该挪走了）"; else ok "原处已经没有 delB.jsonl"; fi
    if [ -n "$(find "$TRASH" -name 'delB.jsonl' 2>/dev/null)" ]; then
      ok "回收目录里找到了：$(find "$TRASH" -name 'delB.jsonl' 2>/dev/null | head -1)"
    else
      bad "回收目录里没有 delB.jsonl（$TRASH）"
    fi
    # 反悔走菜单那条路（撤销条、Ctrl+Z 在 test_del_v2.sh 里覆盖）
    if ! p=$(txy delC); then bad "侧栏里找不到 delC 那行"
    else
      set -- $p
      if ! rclick_until "$1" "$2" "右键会话行"; then bad "右键另一行没触发菜单"
      else
        if ! p=$(txy "Undo last delete"); then bad "菜单里没有「Undo last delete (1)」"
        else
          set -- $p
          if ! lclick_until "$1" "$2" "撤销删除"; then bad "点了撤销没反应"
          else
            if [ -f "$SESS/delB.jsonl" ]; then ok "撤销把 delB.jsonl 放回原位"; else bad "撤销没把文件放回来"; fi
          fi
        fi
      fi
    fi
  fi
fi
cp "$LOG" "$TMP/log_case1.txt" 2>/dev/null
kill_app

echo "== 用例 2：多选 → 一次删两个 =="
start_app
if ! p=$(txy delC); then echo "  找不到 delC 那行"; kill_app; exit 1; fi
set -- $p
if ! rclick_until "$1" "$2" "右键会话行"; then bad "右键没触发菜单"; kill_app
else
  if ! p=$(txy "Select sessions to delete"); then
    bad "菜单里没有「Select sessions to delete…」"
  else
    set -- $p
    if ! lclick_until "$1" "$2" "多选模式=1 已选=1"; then bad "进多选模式没生效"; else ok "进多选，右键那行已勾上"; fi
    # 顶上那条要等到「下一遍打位」才出现在日志里；这条也当“新的一遍坐标已经打出来了”的信号
    # （进多选后会话列表整体往下挪 34 像素，旧坐标会点到别的行上）
    # 计数优先写在多选那条里；200% 那种缩放下三颟按钮占满一行，计数就搬到顶部「Sessions」标题上
    if wait_log2 "text=1 selected" "text=Sessions (1 selected)"; then
      ok "已选个数看得到（条里或顶部标题里）"
    else
      bad "顶上那条和顶部标题都没写已选几个"
    fi
    if ! p=$(pos_of btn_sel_del); then bad "多选那条里没有「删除」按钮"; else
      # 进多选后会话列表整体往下挪了，坐标要重新抓
      if ! p2=$(txy delD); then bad "抓不到 delD 那行的新坐标（列表挪了？循环打位没开？）"; else
        set -- $p2
        if ! lclick_until "$1" "$2" "多选模式=1 已选=2"; then bad "点 delD 那行没勾上"; else ok "点一行就勾一个"; fi
        set -- $p
        if ! lclick_until "$1" "$2" "按了多选的「删除」"; then bad "那条里的「删除」没响应"; else ok "按了「删除」（两个一起）"; fi
        if ! p=$(pos_of btn_ok); then bad "批量确认框没弹出来"; else
          set -- $p
          if ! lclick_until "$1" "$2" "按了「确定」"; then bad "批量确认框的确定没响应"; fi
          if grep -qa "text=Delete 2 sessions?" "$LOG"; then ok "确认框标题是「Delete 2 sessions?」"; else bad "确认框标题不对"; fi
          if wait_log "步骤：删会话 成=2"; then ok "一次删掉 2 个"; else bad "没有「删会话 成=2」"; fi
          for f in delC delD; do
            if [ -f "$SESS/$f.jsonl" ]; then bad "$f.jsonl 还在原处"; else ok "$f.jsonl 挪走了"; fi
            if [ -z "$(find "$TRASH" -name "$f.jsonl" 2>/dev/null)" ]; then bad "回收里没有 $f.jsonl"; fi
          done
          if [ -f "$SESS/keepK.jsonl" ]; then ok "没被选中的 keepK 还在"; else bad "keepK 也被删了（多选删多了）"; fi
        fi
      fi
    fi
  fi
fi
cp "$LOG" "$TMP/log_case2.txt" 2>/dev/null
kill_app

echo "== 用例 3：右键项目行 → 菜单里有「整个项目的会话都删」 =="
start_app
if ! p=$(pos_of prow); then echo "  找不到项目行的坐标"; kill_app; exit 1; fi
set -- $p
echo "  项目行中心 = $1,$2"
if ! rclick_until "$1" "$2" "右键项目行"; then bad "右键项目行没触发菜单"; kill_app
else
  if grep -qa "text=Delete all sessions in this project (" "$LOG"; then
    ok "菜单里有「Delete all sessions in this project (…)」：$(grep -a 'text=Delete all sessions in this project (' "$LOG" | tail -1 | sed 's/.*text=//')"
  else
    bad "菜单里没有那一项"
  fi
  # 关掉菜单：现在这是真菜单（没有「取消」那颗钮了），Esc 关
  "$TYPEIT" --key esc >>"$TMP/typeit.log" 2>&1
  sleep 1
  if grep -qa "步骤：删会话" "$LOG"; then bad "只是打开菜单就删了东西"; else ok "没动文件"; fi
  if [ -f "$SESS/keepK.jsonl" ]; then ok "keepK 还在"; else bad "keepK 被删了"; fi
fi
cp "$LOG" "$TMP/log_case3.txt" 2>/dev/null
kill_app

echo "== 用例 4：只删一条（没在跑）→ 不弹确认、直接进回收、撤销条出来 =="
start_app
if ! p=$(txy keepK); then echo "  找不到 keepK 那行"; kill_app; exit 1; fi
set -- $p
if ! rclick_until "$1" "$2" "右键会话行"; then bad "右键没触发菜单"; kill_app
else
  if ! p=$(txy "Delete (move to trash)"); then bad "菜单里没有「Delete (move to trash)」"
  else
    set -- $p
    lclick_until "$1" "$2" "步骤：删会话 成=1" >/dev/null
    if grep -qa "步骤：删会话 成=1" "$LOG"; then ok "直接删掉了（没确认框挡路）"; else bad "没删掉：$(grep -a '删会话' "$LOG" | tail -1)"; fi
    if grep -qa "打弹窗控件树位置 dlg_confirm" "$LOG"; then bad "可撤销的单条删除不该弹确认框"; else ok "确实没弹确认框"; fi
    if [ -f "$SESS/keepK.jsonl" ]; then bad "原处文件还在"; else ok "原处没有 keepK.jsonl"; fi
    if [ -n "$(find "$TRASH" -name 'keepK.jsonl' 2>/dev/null)" ]; then ok "回收里找到了"; else bad "回收里没有 keepK.jsonl"; fi
    # 控件树两秒才描摹一遍，先等到它出现再判断显不显示
    if ! wait_log "位置 undo_bar"; then bad "控件树里没等到撤销条"
    elif grep -a "位置 undo_bar" "$LOG" | grep -qa "可见=1"; then ok "撤销条出来了（十秒里能反悔）"
    else bad "撤销条在树里但没显示"; fi
  fi
fi
cp "$LOG" "$TMP/log_case4.txt" 2>/dev/null
kill_app

echo
if [ "$fail" = "0" ]; then echo "全过（日志：$LOG）"; else echo "有失败项，日志：$LOG"; fi
exit $fail
