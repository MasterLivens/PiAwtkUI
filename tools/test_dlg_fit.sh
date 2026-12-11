#!/usr/bin/env bash
# 弹窗排得对不对：关于框的按钮、删会话的确认框、右键菜单，
# 是不是都还在窗口里（德语文案最长、字号又放大了 1.2 倍，最容易顶出去）。
set -u
cd "$(dirname "$0")/.."
ROOT="$(pwd)"
ROOTW=$(cygpath -w "$ROOT" 2>/dev/null || echo "$ROOT")
ROOTF=${ROOTW//\\//}
D="$ROOT/.tmptest/dlgfit"
DW=${D//\\//}
APP="$ROOT/build_ft/pigui.exe"
TI="$ROOT/tools/typeit.exe"
LOG="$D/test.log"
rm -rf "$D"; mkdir -p "$D/sess/pD"

kill_app() { taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 0.6; }
# $1 = 界面语言，$2 = 额外的环境变量（写成 KEY=值，用 env 传，别写在命令位上）
start_app() {
  kill_app
  : > "$LOG"
  local lang="$1"
  local extra="$2"
  ( cd "$ROOT/build_ft" && env PIGUI_DEBUG=1 PIGUI_POS=1 PIGUI_POSLOOP=1 PIGUI_ROWS=1 \
      PIGUI_LOG="$ROOTW\\.tmptest\\dlgfit\\test.log" \
      PI_CODING_AGENT_SESSION_DIR="$ROOTW\\.tmptest\\dlgfit\\sess" \
      PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js notify" \
      PIGUI_LANG="$lang" $extra \
      ./pigui.exe "$ROOTW\\.tmptest\\dlgfit\\pD" > /dev/null 2>&1 & )
  for i in $(seq 1 40); do grep -q "位置 btn_send" "$LOG" 2>/dev/null && break; sleep 0.5; done
  sleep 2
}
clickwin() { "$TI" --clickwin "$1" "$2" >/dev/null 2>&1; sleep 0.5; }
rclickwin() { "$TI" --rclickwin "$1" "$2" >/dev/null 2>&1; sleep 0.7; }
shot() { powershell -NoProfile -ExecutionPolicy Bypass -File tools/shot.ps1 -Out "$1" -NoRaise >/dev/null 2>&1; }
F=0
ok() { if [ "$1" = "0" ]; then echo "  通过：$2"; else echo "  失败：$2"; F=$((F+1)); fi; }

mk() {  # <文件名> <标题>
  local f="$1" title="$2"
  printf '{"type":"session_info","id":"%s","title":"%s","created_at":1765000000000,"updated_at":1765000000000,"message_count":1,"cwd":"%s/pD"}\n' "$f" "$title" "$ROOTF" > "$D/sess/pD/$f.jsonl"
  printf '{"type":"message","id":"m1","turn":1,"role":"user","content":"问题 %s","timestamp":1765000000000}\n' "$title" >> "$D/sess/pD/$f.jsonl"
}
mk fitA "会话 A"; mk fitB "会话 B"

# <窗口名> <控件名>：控件的中心在不在窗口矩形里
inside() {
  local box ln x y wx wy ww wh cx cy
  box=$(grep -F "位置 $1 " "$LOG" | grep " 尺=" | tail -1)
  ln=$(grep -F "位置 $2 " "$LOG" | grep " 尺=" | tail -1)
  [ -z "$box" ] && { echo "没有窗口 $1 的位置"; return 1; }
  [ -z "$ln" ] && { echo "没有控件 $2 的位置"; return 1; }
  wx=$(printf '%s' "$box" | sed -n 's/.*中心=\([0-9-]*\),.*/\1/p')
  wy=$(printf '%s' "$box" | sed -n 's/.*,\([0-9-]*\) 尺=.*/\1/p')
  ww=$(printf '%s' "$box" | sed -n 's/.* 尺=\([0-9]*\)x.*/\1/p')
  wh=$(printf '%s' "$box" | sed -n 's/.* 尺=[0-9]*x\([0-9]*\).*/\1/p')
  cx=$(printf '%s' "$ln" | sed -n 's/.*中心=\([0-9-]*\),.*/\1/p')
  cy=$(printf '%s' "$ln" | sed -n 's/.*,\([0-9-]*\) 尺=.*/\1/p')
  local l=$((wx - ww / 2)) r=$((wx + ww / 2)) t=$((wy - wh / 2)) b=$((wy + wh / 2))
  if [ "$cx" -ge "$l" ] && [ "$cx" -le "$r" ] && [ "$cy" -ge "$t" ] && [ "$cy" -le "$b" ]; then
    echo "0 "
  else
    echo "窗口=$l,$t~$r,$b 控件中心=$cx,$cy"
  fi
}
pos_of() {  # <name> [文字片段]
  local name="$1" want="${2:-}" line x y
  for i in $(seq 1 20); do
    line=$(grep "位置 $name " "$LOG" | grep "中心=" | tail -1)
    [ -n "$want" ] && line=$(grep "位置 $name " "$LOG" | grep -F "$want" | grep "中心=" | tail -1)
    [ -n "$line" ] && break
    sleep 0.4
  done
  [ -z "$line" ] && return 1
  x=$(printf '%s' "$line" | sed -n 's/.*中心=\([0-9-]*\),.*/\1/p')
  y=$(printf '%s' "$line" | sed -n 's/.*,\([0-9-]*\) 尺=.*/\1/p')
  echo "$x $y"
}

echo "== 用例 1：关于框（德语）的按钮在窗口里 =="
start_app de "PIGUI_ABOUT=1"
for i in $(seq 1 12); do grep -q "位置 btn_ok " "$LOG" && break; sleep 0.5; done
r=$(inside dlg_about btn_ok); [ "$r" = "0 " ]; ok $? "关于框的关闭按钮在窗口里（$r）"
r=$(inside dlg_about lb_info); [ "$r" = "0 " ]; ok $? "关于框的正文区在窗口里（$r）"
shot "$D/de_about.png"
cp "$LOG" "$D/de_about.log"
# 关于框关掉之后重新起一遍：省得「Esc 到底关没关」影响后面的用例
start_app de ""

echo "== 用例 2：右键菜单在窗口里、没有筛选框 =="
xy=$(pos_of srow); [ -n "$xy" ]; ok $? "找到会话行的位置（$xy）"
read -r rx ry <<< "$xy"
rclickwin "$rx" "$ry"
for i in $(seq 1 10); do grep -q "位置 pitem " "$LOG" && break; sleep 0.4; done
grep -q "位置 dlg_menu " "$LOG"; ok $? "菜单弹出来了"
r=$(inside dlg_menu pitem); [ "$r" = "0 " ]; ok $? "菜单项都在菜单框里（$r）"
# 只看这个弹窗自己的控件树（主界面本来就有个 filter，别把它算进来）
# 弹窗那一次控件树是同一毫秒里打完的：按时间戳取那几行，别把主界面的 filter 算进来
TS=$(grep "测试：打弹窗控件树位置 dlg_menu" "$LOG" | tail -1 | cut -c1-23)
[ -n "$TS" ] && grep -F "$TS" "$LOG" | grep -q "位置 filter "
[ $? != 0 ]; ok $? "右键菜单里没有筛选输入框"
shot "$D/de_menu.png"
cp "$LOG" "$D/de_menu.log"

echo "== 用例 3：批量删的确认框（M02），按钮都在窗口里 =="
xy=$(pos_of pitem "Sitzungen zum Löschen auswählen"); [ -n "$xy" ]; ok $? "菜单里有「多选…」的德语文案（$xy）"
read -r mx my <<< "$xy"
clickwin "$mx" "$my"
grep -q "多选模式=1" "$LOG"; ok $? "进多选模式（右键落在哪儿都进得去）"
"$TI" --key ctrl+a >/dev/null 2>&1; sleep 0.8
"$TI" --key del >/dev/null 2>&1
for i in $(seq 1 12); do grep -q "位置 btn_ok " "$LOG" && break; sleep 0.5; done
grep -q "打弹窗控件树位置 dlg_confirm" "$LOG"; ok $? "键盘 Del 弹出了批量确认框（M02）"
r=$(inside dlg_confirm btn_ok); [ "$r" = "0 " ]; ok $? "M02 主按钮在窗口里（$r）"
r=$(inside dlg_confirm btn_cancel); [ "$r" = "0 " ]; ok $? "M02 的取消在窗口里（$r）"
r=$(inside dlg_confirm lb_msg); [ "$r" = "0 " ]; ok $? "M02 正文在窗口里（$r）"
# 两个会话都没开进程 → 「只停止」不该看得见（M02 只在有进程可停时给那颗）
# 只看弹窗那一段（主窗口底下自己也有颗 btn_stop，整份日志比会误判）
( awk 'index($0,"打弹窗控件树位置 dlg_confirm"){p=1} index($0,"测试：打控件树位置"){p=0} p' "$LOG" \
    | grep -a "位置 btn_stop " | grep -q "可见=1" )
[ $? != 0 ]; ok $? "没进程可停时「只停止」是隐藏的"
shot "$D/de_m02.png"
cp "$LOG" "$D/de_m02.log"
grep -q "已选=2" "$LOG"; ok $? "Ctrl+A 把两个都勾上了"
grep -qa "按了「只停止」" "$LOG"
[ $? != 0 ]; ok $? "隐掉的「只停止」没有偷吃点击（AWTK 命中测试会算隐控件，得标不敏感）"
xy=$(pos_of btn_cancel); [ -n "$xy" ]; ok $? "找到取消按钮（$xy）"
read -r cx cy <<< "$xy"
clickwin "$cx" "$cy"
grep -q "删会话确认框：按了「取消」" "$LOG"; ok $? "按取消关掉了"
kill_app

echo
if [ "$F" = "0" ]; then echo "全过（截图在 $D）"; else echo "$F 项没过（日志/截图在 $D）"; fi
exit "$F"
