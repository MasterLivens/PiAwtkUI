#!/usr/bin/env bash
# 开发用回归测试（只给开发跑，不进正式包）
#
# 验证「删会话 / 停会话」重做版（设计包 docs/ixd/，状态点配色 B）：
#   1. 未打开的会话：右键 → 「Delete (move to trash)」→ 不弹确认框，直接进回收，
#      顶上不出现确认框，聊天区出现撤销条 F02（text=Undo）。
#   2. 撤销条里的「Undo」把文件挪回原位、行回来。
#   3. Ctrl+Z 也能撤销最近那一批删除。
#   4. 运行中的会话（FAKEPI_STREAM=1）：行上写 running；右键菜单里有「Stop pi」，
#      按它弹 M03 确认（btn_ok 文案是「Stop this run」，「只停止」那颗看不见）；
#      按下去只关进程：会话文件还在、不出现撤销条。
#   5. 只是开着（没在跑）的会话：右键「Stop pi」不弹确认，直接停。
#
# 跑法：tools/test_del_v2.sh
# 前提：build_ft/pigui.exe 已编好。PIGUI_LANG=en → 界面文案就是代码里的英文 key，
# 断言不跟着语言跑。真鼠标（tools/typeit.exe --clickwin/--rclickwin）。

set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD" 2>/dev/null || echo "$PWD")
ROOTF=${ROOTW//\\//}
EXE="$PWD/build_ft/pigui.exe"
TYPEIT="$PWD/tools/typeit.exe"
TMP="$PWD/.tmptest/delv2"
SESS="$TMP/sess/pV"
PROJ="$TMP/projV"
LOG="$TMP/test.log"
PROJW=$(cygpath -w "$PROJ" 2>/dev/null || echo "$PROJ")

fail=0
ok()   { echo "  通过：$1"; }
bad()  { echo "  失败：$1"; fail=1; }
kill_app() { taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 1; }

if [ ! -x "$EXE" ] || [ ! -x "$TYPEIT" ]; then
  echo "先编 build_ft/pigui.exe 和 tools/typeit.exe"
  exit 1
fi

LOCAL=$(powershell -NoProfile -Command 'Write-Output $env:LOCALAPPDATA' 2>/dev/null | tr -d '\r\n')
TRASH=$(cygpath -u "$LOCAL" 2>/dev/null)/piGui/trash

rm -rf "$TMP"; mkdir -p "$SESS" "$PROJ"
for n in keepK delB delC; do
  printf '{"type":"session","id":"%s","cwd":"%s/.tmptest/delv2/projV"}\n{"type":"message","message":{"role":"user","content":"%s"}}\n' "$n" "$ROOTF" "$n" > "$SESS/$n.jsonl"
done

# $1 = 1 时假 pi 报“这一轮在跑”
start_app() {
  local stream=${1:-0}
  rm -f "$LOG"
  kill_app
  ( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_LOG="$ROOTW/.tmptest/delv2/test.log" \
      PI_CODING_AGENT_SESSION_DIR="$ROOTW\\.tmptest\\delv2\\sess" \
      PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js notify" FAKEPI_STREAM="$stream" \
      PIGUI_POS=1 PIGUI_POSLOOP=1 PIGUI_ROWS=1 PIGUI_LANG=en PIGUI_SCALE=1.0 ./pigui.exe "$PROJW" >/dev/null 2>&1 & )
  sleep 3
  "$TYPEIT" --raise >>"$TMP/typeit.log" 2>&1
  for _ in $(seq 1 20); do
    grep -qa "位置 btn_send " "$LOG" && return 0
    sleep 0.5
  done
  echo "  日志里迟迟没有「位置」行"
  return 1
}

pos_of() {
  local line x y i
  line=""
  for i in $(seq 1 10); do
    line=$(grep "位置 $1 " "$LOG" | grep -v "可见=0" | tail -1 || true)
    [ -n "$line" ] && break
    sleep 0.4
  done
  [ -z "$line" ] && return 1
  x=$(printf '%s' "$line" | sed -n 's/.*中心=\([0-9-]*\),.*/\1/p')
  y=$(printf '%s' "$line" | sed -n 's/.*,\([0-9-]*\) 尺=.*/\1/p')
  { [ -z "$x" ] || [ -z "$y" ]; } && return 1
  echo "$x $y"
}

# 按文案找坐标。第二个参数限死 x（txy keepK 300 = 只认侧栏）：会话一打开标题会同时
# 出现在聊天区顶上那行，不限定的话 "keepK" 能匹配到两处，右键就点到聊天区去了。
txy() {
  local x y i best mx=${2:-999999}
  for i in $(seq 1 12); do
    best=""
    while read -r x y; do
      { [ -n "$x" ] && [ "$x" -le "$mx" ]; } 2>/dev/null && best="$x $y"
    done < <(grep "中心=" "$LOG" | grep -F "$1" | tail -12 |
             sed -n 's/.*中心=\([0-9-]*\),\([0-9-]*\) 尺=.*/\1 \2/p')
    [ -n "$best" ] && { echo "$best"; return 0; }
    sleep 0.4
  done
  return 1
}

lclick() { "$TYPEIT" --clickwin "$1" "$2" >>"$TMP/typeit.log" 2>&1; }
rclick() { "$TYPEIT" --rclickwin "$1" "$2" >>"$TMP/typeit.log" 2>&1; }
lclick_until() {
  local x=$1 y=$2 pat=$3 n
  for n in 1 2 3; do
    lclick "$x" "$y"
    for k in 1 2 3 4 5 6 7 8; do grep -qa "$pat" "$LOG" && return 0; sleep 0.4; done
  done
  return 1
}
rclick_until() {
  local x=$1 y=$2 pat=$3 n
  for n in 1 2 3; do
    rclick "$x" "$y"
    for k in 1 2 3 4 5 6 7 8; do grep -qa "$pat" "$LOG" && return 0; sleep 0.4; done
  done
  return 1
}
# 最近一次侧栏描摹里有没有重复的会话行（以前 catalog_scan 是往表里追加的，
# 删一条 / 停一个都会触发重扫，结果侧栏反而多出重复行）
dup_rows() {
  local last
  last=$(grep -an "侧栏行 0 = " "$LOG" | tail -1 | cut -d: -f1)
  [ -z "$last" ] && return 0
  tail -n +"$last" "$LOG" | grep -a "侧栏行" | grep -a " = 会话 " |
    sed 's/.*侧栏行 [0-9]* = 会话 //; s/ 状态=.*//' | sort | uniq -d
}
wait_log() {
  local pat=$1 k
  for k in $(seq 1 15); do grep -qa "$pat" "$LOG" && return 0; sleep 0.4; done
  return 1
}
# 按文案点一下：每次都重新抓坐标（启动后目录里会多出一条新会话，整个列表往下挪，
# 拿旧坐标点就会点到上一行去）
click_text() {
  local text=$1 pat=$2 n x y
  for n in 1 2 3; do
    if ! p=$(txy "$text" "${3:-}"); then sleep 0.5; continue; fi
    set -- $p
    lclick "$1" "$2"
    for k in 1 2 3 4 5 6 7 8; do grep -qa "$pat" "$LOG" && return 0; sleep 0.4; done
  done
  return 1
}

echo "== 用例 1：未打开的会话，删它不弹确认，直接进回收 + 撤销条 =="
start_app || { kill_app; exit 1; }
p=$(txy delB 300) || { echo "  找不到 delB 那行"; kill_app; exit 1; }
set -- $p
echo "  delB 行中心 = $1,$2"
if ! rclick_until "$1" "$2" "右键会话行"; then
  bad "右键没触发菜单"; kill_app; exit 1
fi
if ! p=$(txy "Delete (move to trash)"); then
  bad "菜单里没有「Delete (move to trash)」"
else
  set -- $p
  if ! lclick_until "$1" "$2" "右键菜单选了"; then bad "点菜单项没反应"
  else
    if wait_log "步骤：删会话 成=1"; then ok "直接删掉了（没有确认框挡路）"
    else bad "没删掉：$(grep -a '删会话' "$LOG" | tail -1)"
    fi
    if grep -qa "打弹窗控件树位置 dlg_confirm" "$LOG"; then
      bad "可撤销的单次删除还弹了确认框（设计上不该弹）"
    else ok "确实没弹确认框"; fi
    if [ -f "$SESS/delB.jsonl" ]; then bad "原处文件还在"; else ok "原处没有 delB.jsonl"; fi
    if [ -n "$(find "$TRASH" -name 'delB.jsonl' 2>/dev/null)" ]; then ok "回收里找到了"; else bad "回收里没有 delB.jsonl"; fi
    d="$(dup_rows)"
    if [ -z "$d" ]; then ok "重扫之后没有重复行（会话数没虚涨）"; else bad "删完之后侧栏出现重复行：$d"; fi
    if wait_log "text=Undo"; then ok "撤销条出来了（text=Undo）"; else bad "没有撤销条"; fi
    if grep -qa 'text=Deleted "delB' "$LOG"; then ok "聊天里写了删掉的是谁"; else bad "聊天里没写删了谁"; fi
  fi
fi
cp "$LOG" "$TMP/log_case1.txt" 2>/dev/null

echo "== 用例 2：撤销条一键恢复 =="
if ! p=$(pos_of btn_undo); then bad "找不到撤销条里的 Undo 按钮"
else
  set -- $p
  if ! lclick_until "$1" "$2" "撤销删除"; then bad "按撤销没反应"
  else
    if [ -f "$SESS/delB.jsonl" ]; then ok "文件回到原位"; else bad "文件没回来"; fi
    if wait_log "text=delB"; then ok "行回来了"; else bad "行没回来"; fi
  fi
fi
cp "$LOG" "$TMP/log_case2.txt" 2>/dev/null
kill_app

echo "== 用例 3：Ctrl+Z 撤销刚才那一批 =="
start_app || { kill_app; exit 1; }
p=$(txy delC 300) || { echo "  找不到 delC 那行"; kill_app; exit 1; }
set -- $p
rclick_until "$1" "$2" "右键会话行" >/dev/null
if ! p=$(txy "Delete (move to trash)"); then bad "菜单里没有删除项"
else
  set -- $p
  lclick_until "$1" "$2" "步骤：删会话 成=1" >/dev/null
  if [ -f "$SESS/delC.jsonl" ]; then bad "没删掉"; else ok "删掉了 delC"; fi
  "$TYPEIT" --key ctrl+z >>"$TMP/typeit.log" 2>&1
  if wait_log "Ctrl+Z"; then ok "Ctrl+Z 被认出来了"; else bad "Ctrl+Z 没触发"; fi
  if wait_log "撤销删除 回=1"; then ok "撤销恢复了一个"; else bad "撤销没恢复"; fi
  if [ -f "$SESS/delC.jsonl" ]; then ok "delC.jsonl 回到原位"; else bad "文件没回来"; fi
fi
cp "$LOG" "$TMP/log_case3.txt" 2>/dev/null
kill_app

echo "== 用例 4：运行中的会话，停止要先确认（M03），且只停不删 =="
start_app 1 || { kill_app; exit 1; }
if ! click_text keepK "打开会话" 300; then bad "点行没打开会话"; kill_app; exit 1
else
  if ! wait_log "text=running"; then
    bad "运行中的行没写 running（状态三态没接上）"
    grep -a "位置 srow" "$LOG" | tail -3 | sed 's/.*piGui: /    /'
  else ok "行上写着 running（绿点那一态）"; fi
  p=$(txy "text=running" 300) || p=$(txy keepK 300)
  set -- $p
  rclick_until "$1" "$2" "右键会话行" >/dev/null
  if ! p=$(txy "Stop pi"); then
    bad "菜单里没有「Stop pi」"
    grep -a "位置 pitem" "$LOG" | tail -8 | sed 's/.*piGui: /    /'
  else
    set -- $p
    if ! lclick_until "$1" "$2" "打弹窗控件树位置 dlg_confirm"; then
      bad "停一个正在跑的会话没弹确认"
    else
      ok "停正在跑的会话 = 弹确认（M03）"
      if grep -a "位置 btn_ok" "$LOG" | grep -qa "可见=1.*text=Stop this run"; then
        ok "执行按钮写的是「Stop this run」"
      else
        bad "执行按钮文案不对：$(grep -a '位置 btn_ok' "$LOG" | tail -1 | sed 's/.*piGui: //')"
      fi
      # 只看这个弹窗里的控件：主窗口自己也有颗 btn_stop（底下的「停止」），整份日志比会误判
      # 只取弹窗那一段：从「打弹窗…dlg_confirm」起，到下一次主窗口描摹为止
      awk 'index($0,"打弹窗控件树位置 dlg_confirm"){p=1} index($0,"测试：打控件树位置"){p=0} p' "$LOG" > "$TMP/seg_m03.txt"
      if grep -a "位置 btn_stop" "$TMP/seg_m03.txt" | grep -qa "可见=1"; then
        bad "M03 里不该看得见「Stop only」（那是批量框 M02 的）"
      else ok "M03 没有「只停止」那颗"; fi
      if ! p=$(pos_of btn_ok); then bad "找不到执行按钮"
      else
        set -- $p
        if ! lclick_until "$1" "$2" "停会话进程 停=1"; then bad "按了执行也没停"; else ok "进程停了"; fi
      fi
    fi
  fi
  if [ -f "$SESS/keepK.jsonl" ]; then ok "会话文件还在（停止不删会话）"; else bad "会话文件被删了"; fi
  if grep -a "位置 undo_bar" "$LOG" | grep -qa "可见=1"; then bad "停止之后不该出现撤销条"; else ok "没有撤销条（什么都没删）"; fi
fi
cp "$LOG" "$TMP/log_case4.txt" 2>/dev/null
kill_app

echo "== 用例 5：只是开着（没在跑）的会话，停止不弹确认 =="
start_app 0 || { kill_app; exit 1; }
if ! click_text keepK "打开会话" 300; then bad "点行没打开会话（点会话标题就该打开）"; kill_app; exit 1; fi
if ! wait_log "状态=opened" 8; then
  bad "开着但没在跑的会话状态不该是没开：$(grep -a '侧栏行' "$LOG" | tail -3 | sed 's/.*piGui: //')"
else ok "已打开=黄点那态（状态=opened，实心点）"; fi
if ! p=$(txy keepK 300); then bad "侧栏里找不到 keepK 行"; kill_app; exit 1; fi
set -- $p
rclick_until "$1" "$2" "右键会话行" >/dev/null
if ! p=$(txy "Stop pi"); then bad "菜单里没有 Stop pi"
else
  set -- $p
  lclick "$1" "$2"
  if wait_log "停会话进程 停=1"; then ok "直接停了，没弹确认"
  else
    if grep -qa "打弹窗控件树位置 dlg_confirm" "$LOG"; then bad "没在跑的会话不该弹确认"; else bad "既没确认也没停：$(tail -5 "$LOG")"; fi
  fi
fi
if [ -f "$SESS/keepK.jsonl" ]; then ok "keepK 还在"; else bad "keepK 被删了"; fi
cp "$LOG" "$TMP/log_case5.txt" 2>/dev/null
kill_app

echo
if [ "$fail" = "0" ]; then echo "全过（日志：$LOG）"; else echo "有失败项，日志：$LOG"; fi
exit $fail
