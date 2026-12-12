#!/usr/bin/env bash
# 开发用回归测试（只给开发跑，不进正式包）
#
# 验证聊天区文字拖选复制（docs/chat-text-selection-plan.md）：
#   1) 在正文 label 上拖一段 → Ctrl+C → 剪贴板里就是那段（是原文的一段、不是整行）
#   2) 双击选中一个词 → Ctrl+C → 剪贴板正好是那个词
#   3) 代码块右上角「Copy」按钮 → 剪贴板 = 整块代码原文
#   4) 右键「Copy selection」→ 和拖选复制同一段
#   5) 跨叶子（正文 → 代码块）拖选 → 两段之间补了一个换行
#   6) 点空白处 / Esc → 选区清掉，Ctrl+C 不再接管（剪贴板保持原样）
#
# 断言靠剪贴板（Get-Clipboard），坐标靠 PIGUI_POS=1 的控件树位置日志，
# 假 pi 用 tools/fakemd.js + PIGUI_FAKE_TEXT，内容完全确定。
#
# 跑法：tools/test_sel_copy.sh   前提：build_ft/pigui.exe、tools/typeit.exe 已编好。

set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD" 2>/dev/null || echo "$PWD")
ROOTF=${ROOTW//\\//}
EXE="$PWD/build_ft/pigui.exe"
TYPEIT="$PWD/tools/typeit.exe"
TMP="$PWD/.tmptest/sel"
PROJ="$TMP/proj"
LOG="$TMP/test.log"
PROJW=$(cygpath -w "$PROJ" 2>/dev/null || echo "$PROJ")

fail=0
ok()  { echo "  通过：$1"; }
bad() { echo "  失败：$1"; fail=1; }
kill_app() { taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 1; }
trap kill_app EXIT INT TERM

if [ ! -x "$EXE" ] || [ ! -x "$TYPEIT" ]; then
  echo "先编 build_ft/pigui.exe 和 tools/typeit.exe"
  exit 1
fi

# 一行正文 + 一个代码块：正文好拖，代码块好量按钮
export PIGUI_FAKE_TEXT='ABCDEFGHIJ 中文测试 12345678

```c
int main(void) { return 42; }
```
'

rm -rf "$TMP"; mkdir -p "$PROJ"

clip() {  # 读剪贴板（换成 | 显示换行，方便比较）
  powershell -NoProfile -Command "[Console]::OutputEncoding=[Text.Encoding]::UTF8; \$c=Get-Clipboard -Raw; if(\$null -eq \$c){\$c=''}; Write-Output (\$c -replace \"\`r?\`n\",'|')" 2>/dev/null | tr -d '\r'
}
setclip() {
  powershell -NoProfile -Command "Set-Clipboard -Value '$1'" >/dev/null 2>&1
}

start_app() {
  rm -f "$LOG"
  kill_app
  ( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_LOG="$ROOTW/.tmptest/sel/test.log" \
      PIGUI_PI_CMD="node $ROOTW/tools/fakemd.js" \
      PIGUI_POS=1 PIGUI_POSLOOP=1 PIGUI_LANG=en PIGUI_SCALE=1.0 PIGUI_SELDEBUG=1 \
      ./pigui.exe "$PROJW" --send "选字测试" >/dev/null 2>&1 & )
  sleep 3
  "$TYPEIT" --raise >>"$TMP/typeit.log" 2>&1
  for _ in $(seq 1 30); do
    grep -qa "ABCDEFGHIJ" "$LOG" && return 0
    sleep 0.4
  done
  return 1
}

# 控件树里某个 text= / name= 的那块：输出 "中心x 中心y 宽 高"
pos_of() {
  local key="$1" i line
  for i in $(seq 1 10); do
    line=$(grep -a "位置 " "$LOG" | grep -a -- "$key" | tail -1)
    if [ -n "$line" ]; then
      echo "$line" | sed -n 's/.*中心=\([0-9-]*\),\([0-9-]*\) 尺=\([0-9-]*\)x\([0-9-]*\).*/\1 \2 \3 \4/p'
      [ -n "$line" ] && return 0
    fi
    sleep 0.4
  done
  return 1
}

# 正文那一行（label）的左上角 + 中心 y
md_line_xy() { pos_of "text=ABCDEFGHIJ"; }

echo "== 聊天区拖选复制 =="
start_app || { echo "应用没起来 / 没看到那段文字"; tail -30 "$LOG"; kill_app; exit 1; }

read -r CX CY CW CH < <(md_line_xy)
if [ -z "${CX:-}" ]; then
  echo "!! 没拿到正文行坐标"; grep -a "位置 lb" "$LOG" | tail -8; kill_app; exit 1
fi
LX=$((CX - CW / 2)); LY=$((CY - CH / 2))
echo "  正文行：中心=$CX,$CY 尺=${CW}x${CH} 左上=$LX,$LY"

echo "-- 1) 拖一段（从左端起、拖到中间）→ Ctrl+C"
setclip "SENTINEL1"
"$TYPEIT" --dragwin "$((LX + 2))" "$CY" "$((LX + CW / 2))" "$CY" >>"$TMP/typeit.log" 2>&1
sleep 1
"$TYPEIT" --key ctrl+c >>"$TMP/typeit.log" 2>&1
sleep 1
GOT=$(clip)
echo "  剪贴板=「$GOT」"
case "$GOT" in
  SENTINEL1) bad "1) Ctrl+C 没写剪贴板（还是哨兵）" ;;
  ABCDEFGHIJ*)
    if [ "$GOT" = "ABCDEFGHIJ 中文测试 12345678" ]; then
      bad "1) 拖选把整行都选了（要的是半行）：「$GOT」"
    else
      ok "1) 拖选半行 + Ctrl+C：「$GOT」"
    fi ;;
  *) bad "1) 剪贴板开头不是 ABCDEFGHIJ：「$GOT」" ;;
esac

echo "-- 2) 双击选中一个词 → Ctrl+C"
setclip "SENTINEL2"
"$TYPEIT" --dblwin "$((LX + 8))" "$CY" >>"$TMP/typeit.log" 2>&1
sleep 1
"$TYPEIT" --key ctrl+c >>"$TMP/typeit.log" 2>&1
sleep 1
GOT=$(clip)
echo "  剪贴板=「$GOT」"
if [ "$GOT" = "ABCDEFGHIJ" ]; then ok "2) 双击选词：「$GOT」"; else bad "2) 双击选词要 ABCDEFGHIJ，得到「$GOT」"; fi

echo "-- 3) 代码块右上角 Copy 按钮"
read -r BX BY BW BH < <(pos_of "位置 code_copy")
if [ -z "${BX:-}" ]; then
  bad "3) 控件树里找不到 name=code_copy（按钮没建出来？）"
  grep -a "位置 " "$LOG" | grep -a "code" | tail -5
else
  setclip "SENTINEL3"
  echo "  按钮中心=$BX,$BY 尺=${BW}x${BH}"
  "$TYPEIT" --clickwin "$BX" "$BY" >>"$TMP/typeit.log" 2>&1
  sleep 1
  GOT=$(clip)
  echo "  剪贴板=「$GOT」"
  case "$GOT" in
    *'int main(void) { return 42; }'*) ok "3) 代码块一键复制：「$GOT」" ;;
    *) bad "3) 代码块复制内容不对：「$GOT」" ;;
  esac
fi

echo "-- 4) 右键「Copy selection」"
setclip "SENTINEL4"
"$TYPEIT" --dragwin "$((LX + 2))" "$CY" "$((LX + 20))" "$CY" >>"$TMP/typeit.log" 2>&1
sleep 1
"$TYPEIT" --rclickwin "$((LX + 10))" "$CY" >>"$TMP/typeit.log" 2>&1
sleep 1
read -r MX MY MW MH < <(pos_of "text=Copy selection")
if [ -z "${MX:-}" ]; then
  bad "4) 右键菜单里没有「Copy selection」"
  grep -a "text=Copy" "$LOG" | tail -4
else
  "$TYPEIT" --clickwin "$MX" "$MY" >>"$TMP/typeit.log" 2>&1
  sleep 1
  GOT=$(clip)
  echo "  剪贴板=「$GOT」"
  case "$GOT" in
    SENTINEL4) bad "4) 点了菜单项但剪贴板没变" ;;
    A*) ok "4) 右键复制选区：「$GOT」" ;;
    *) bad "4) 右键复制选区内容不对：「$GOT」" ;;
  esac
fi

echo "-- 5) 点空白处清选区：Ctrl+C 不该再动剪贴板"
setclip "SENTINEL5"
"$TYPEIT" --clickwin "$((CX + CW / 2 + 40))" "$((LY + CH + 30))" >>"$TMP/typeit.log" 2>&1
sleep 1
"$TYPEIT" --key ctrl+c >>"$TMP/typeit.log" 2>&1
sleep 1
GOT=$(clip)
if [ "$GOT" = "SENTINEL5" ]; then ok "5) 点空白处清掉了选区（Ctrl+C 没接管）"; else bad "5) 选区没清掉：剪贴板=「$GOT」"; fi

echo "-- 6) 拖完按 Esc 也清选区"
setclip "SENTINEL6"
"$TYPEIT" --dragwin "$((LX + 2))" "$CY" "$((LX + 40))" "$CY" >>"$TMP/typeit.log" 2>&1
sleep 1
"$TYPEIT" --key esc >>"$TMP/typeit.log" 2>&1
sleep 1
"$TYPEIT" --key ctrl+c >>"$TMP/typeit.log" 2>&1
sleep 1
GOT=$(clip)
if [ "$GOT" = "SENTINEL6" ]; then ok "6) Esc 清掉了选区"; else bad "6) Esc 没清选区：剪贴板=「$GOT」"; fi

echo "-- 8) 跨叶子拖选（正文行尾 → 代码块第一行）：两段之间补一个换行"
read -r VX VY VW VH < <(pos_of "位置 code_view")
if [ -z "${VX:-}" ]; then
  bad "8) 控件树里找不到 code_view（代码块没建出来？）"
else
  setclip "SENTINEL8"
  VVL=$((VX - VW / 2)); VTY=$((VY - VH / 2))
  echo "  代码块：中心=$VX,$VY 尺=${VW}x${VH} 左上=$VVL,$VTY"
  "$TYPEIT" --dragwin "$((CX + CW / 2 - 12))" "$CY" "$((VVL + 60))" "$((VTY + 10))" >>"$TMP/typeit.log" 2>&1
  sleep 1
  "$TYPEIT" --key ctrl+c >>"$TMP/typeit.log" 2>&1
  sleep 1
  GOT=$(clip)
  echo "  剪贴板=「$GOT」"
  case "$GOT" in
    SENTINEL8) bad "8) 跨叶子复制没写剪贴板" ;;
    *"|"*"|"*"int main"*) ok "8) 跨叶子（正文→语言标签→代码块）三截、用换行接上：「$GOT」" ;;
    *"|"*"int main"*) ok "8) 跨叶子补了换行：「$GOT」" ;;
    *) bad "8) 跨叶子内容不对：「$GOT」" ;;
  esac
fi

echo "-- 9) 输入框里的 Ctrl+C 不该被聊天区抢走"
setclip "SENTINEL9"
read -r IX IY IW IH < <(pos_of "位置 input")
if [ -z "${IX:-}" ]; then
  bad "9) 控件树里找不到输入框"
else
  "$TYPEIT" --clickwin "$IX" "$IY" >>"$TMP/typeit.log" 2>&1
  sleep 1
  "$TYPEIT" --text "clipme123" --wait 400 >>"$TMP/typeit.log" 2>&1
  "$TYPEIT" --key ctrl+a --wait 400 >>"$TMP/typeit.log" 2>&1
  "$TYPEIT" --key ctrl+c >>"$TMP/typeit.log" 2>&1
  sleep 1
  GOT=$(clip)
  echo "  剪贴板=「$GOT」"
  case "$GOT" in
    *clipme123*) ok "9) 输入框自己的 Ctrl+C 照常工作" ;;
    *) bad "9) 输入框的 Ctrl+C 被抢了/没选中：「$GOT」" ;;
  esac
fi

echo "-- 10) 空格不再开关多选（鼠标才算），Ctrl+A 仍然进多选"
grep -qa "多选模式=1" "$LOG" && bad "10) 前半：日志里已经有过多选模式"
"$TYPEIT" --key space >>"$TMP/typeit.log" 2>&1
sleep 1
if grep -qa "多选模式=1" "$LOG"; then
  bad "10) 按空格进了多选（空格该不管这个）"
else
  ok "10) 按空格没进多选"
fi
# 上一步焦点还留在输入框里（那是好事），Ctrl+A 得先离开输入框才该当“全选会话”
"$TYPEIT" --clickwin 1780 400 --wait 400 >>"$TMP/typeit.log" 2>&1
"$TYPEIT" --key ctrl+a >>"$TMP/typeit.log" 2>&1
sleep 1
if grep -qa "多选模式=1" "$LOG"; then ok "10) Ctrl+A 仍然进多选（对照：测试看得见那条工具条）"; else bad "10) Ctrl+A 没进多选，对照失效"; fi
"$TYPEIT" --key esc >>"$TMP/typeit.log" 2>&1
sleep 1

echo "-- 11) 流式刷新时选区不能没（pi 一直在改行，控件一直在换）"
setclip "SENTINEL11"
read -r AX AY AW AH < <(pos_of "text=ABCDEFGHIJ")
if [ -z "${AX:-}" ]; then
  bad "11) 测试文案不见了"
else
  X0=$((AX-AW/2+8))
  "$TYPEIT" --dragwin "$X0" "$AY" "$((X0+110))" "$AY" >>"$TMP/typeit.log" 2>&1
  sleep 6
  "$TYPEIT" --key ctrl+c >>"$TMP/typeit.log" 2>&1
  sleep 1
  GOT=$(clip)
  echo "  等 6 秒后 Ctrl+C → 剪贴板=「$(printf '%s' "$GOT" | tr '\n' '|')」"
  case "$GOT" in
    *DEFGHI*) ok "11) 选区活过了重建，Ctrl+C 仍拿到那段" ;;
    *) bad "11) 选区被流式刷新冲掉了：「$GOT」" ;;
  esac
fi

echo "-- 7) 崩了没有"
if grep -qa "崩了" "$LOG"; then bad "7) 日志里有崩溃记录"; grep -a -A4 "崩了" "$LOG" | tail -20; else ok "7) 无崩溃"; fi

grep -a "复制选区\|代码块一键复制\|Ctrl+C" "$LOG" | tail -6

kill_app
if [ "$fail" = "0" ]; then echo "全过"; else echo "有失败"; fi
exit "$fail"
