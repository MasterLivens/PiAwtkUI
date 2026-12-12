#!/usr/bin/env bash
# 开发用回归测试（只给开发跑，不进正式包）
#
# 验证「右键菜单不该弄掉行上的悬停高亮」：
#   AWTK 开窗那段（window_manager_default.c）发现指针不在新窗口里，会给原来悬停的控件
#   补发 EVT_POINTER_LEAVE。菜单弹在光标右下角，光标本身不算在菜单里 → 右键一按，
#   侧栏那行立刻变回 normal，光标不动就再也不会有 POINTER_ENTER（看着像「选中效果消失了」）。
#   修法：菜单开、关各按当前光标补发一次 EVT_POINTER_ENTER（src/app.c hover_reapply）。
#
# 断言用的是悬停的另一个可见效果：悬停那一行的时间列会换成状态词（not open / opened / running）。
# 高亮的底色和时间列换词是同一个 POINTER_ENTER 驱动的，所以这个断言能代表高亮。
#
# 跑法：tools/test_hover.sh    前提：build_ft/pigui.exe、tools/typeit.exe 已编好。

set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD" 2>/dev/null || echo "$PWD")
ROOTF=${ROOTW//\\//}
EXE="$PWD/build_ft/pigui.exe"
TYPEIT="$PWD/tools/typeit.exe"
TMP="$PWD/.tmptest/hover"
SESS="$TMP/sess/pH"
PROJ="$TMP/projH"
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

rm -rf "$TMP"; mkdir -p "$SESS" "$PROJ"
for n in hovA hovB; do
  printf '{"type":"session","id":"%s","cwd":"%s/.tmptest/hover/projH"}\n{"type":"message","message":{"role":"user","content":"%s"}}\n' "$n" "$ROOTF" "$n" > "$SESS/$n.jsonl"
done

start_app() {
  rm -f "$LOG"
  kill_app
  ( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_LOG="$ROOTW/.tmptest/hover/test.log" \
      PI_CODING_AGENT_SESSION_DIR="$ROOTW\\.tmptest\\hover\\sess" \
      PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js notify" \
      PIGUI_POS=1 PIGUI_POSLOOP=1 PIGUI_ROWS=1 PIGUI_LANG=en PIGUI_SCALE=1.0 ./pigui.exe "$PROJW" >/dev/null 2>&1 & )
  sleep 3
  "$TYPEIT" --raise >>"$TMP/typeit.log" 2>&1
  for _ in $(seq 1 25); do
    grep -qa "位置 btn_send " "$LOG" && return 0
    sleep 0.4
  done
  return 1
}

# 每行「会话标题 <TAB> 时间列文案」：位量日志里行内子控件按 cbx/dot/标题/time 的顾序打，
# 所以“上一个带 text 的行”就是标题，“位置 time 那行”就是时间列。
hover_pairs() {
  awk '
    index($0, "位置 ") && index($0, "text=") {
      t = $0; sub(/.*text=/, "", t)
      if (index($0, "位置 time type=") > 0) { if (cur != "") print cur "\t" t; cur = "" }
      else cur = t
    }
  ' "$LOG" | tr -d '\r'
}

# 某个会话行的中心（限定在侧栏，x <= $2）——和 test_del_v2.sh 同一个取坐标法
row_xy() {
  local x y i best mx=${2:-320}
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

# 断言：$1 那一行的时间列是 $2（悬停状态词）
want_time() {
  local name="$1" want="$2" what="$3"
  local got
  got=$(hover_pairs | awk -F'\t' -v w="$name" 'index($1, w) { v = $2 } END { print v }')
  if [ "$got" = "$want" ]; then ok "$what：「$name」的时间列=$got"; else bad "$what：「$name」的时间列=「$got」（要 $want）"; fi
}

echo "== 悬停高亮（右键菜单不该弄掉它）=="
start_app || { echo "应用没起来"; tail -40 "$LOG"; exit 1; }
read -r RX RY < <(row_xy "text=hovA")
if [ -z "${RX:-}" ]; then
  echo "!! 没拿到会话行坐标"; grep -a "位置 lb type=" "$LOG" | tail -10; kill_app; exit 1
fi
echo "  行 hovA 中心=$RX,$RY"

echo "-- 1) 只是把鼠标移到行上（不按键）"
"$TYPEIT" --movewin "$RX" "$RY" >>"$TMP/typeit.log" 2>&1
sleep 2.6
want_time hovA "not open" "悬停"

echo "-- 2) 右键按下（菜单开着，光标不动）"
"$TYPEIT" --rclickwin "$RX" "$RY" >>"$TMP/typeit.log" 2>&1
sleep 2.6
grep -qa "piGui: 右键会话行" "$LOG" || bad "右键没触发会话菜单"
want_time hovA "not open" "菜单开着"

echo "-- 3) Esc 关掉菜单，鼠标还停在原位"
"$TYPEIT" --key esc >>"$TMP/typeit.log" 2>&1
sleep 2.6
want_time hovA "not open" "菜单关掉后"

echo "-- 4) 移到另一行，高亮跟着走"
read -r BX BY < <(row_xy "text=hovB")
if [ -n "${BX:-}" ]; then
  "$TYPEIT" --movewin "$BX" "$BY" >>"$TMP/typeit.log" 2>&1
  sleep 2.6
  want_time hovB "not open" "移到另一行"
  if hover_pairs | awk -F'\t' 'index($1, "hovA") { v = $2 } END { exit (v == "not open") ? 0 : 1 }'; then
    bad "原来那行还挂着悬停态（没跟着光标走）"
  else
    ok "原来那行已回到时间显示"
  fi
else
  bad "没拿到第二行坐标"
fi

kill_app
if [ "$fail" = 0 ]; then
  echo "全过（日志：$LOG）"
else
  echo "有失败（日志：$LOG）"
fi
exit "$fail"
