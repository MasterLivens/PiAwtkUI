#!/usr/bin/env bash
# 开发用回归测试（只给开发跑，不进正式包）
#
# 验证多语言这条链路：
#   1. PIGUI_LANG=de 启动 → 读到 de 的语言表；左侧竖栏是图标，宽度不跟语言变
#   2. 真鼠标点「语言」→ 弹选择框 → 点列表里的 Deutsch → 换语言成功，并把选择存到
#      %LOCALAPPDATA%\piGui\lang.txt
#   3. PIGUI_LANG_PICK=ja → 走与点列表项同一条刷新路（不存盘），程序不崩
#
# 跑法：tools/test_lang.sh
# 前提：build_ft/pigui.exe 已编好；tools/typeit.exe 已编好。
# 坐标一律从日志「位置 xxx 中心=X,Y 尺=WxH」抓（PIGUI_POS=1 打的），不写死。

set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD" 2>/dev/null || echo "$PWD")
EXE="$PWD/build_ft/pigui.exe"
TYPEIT="$PWD/tools/typeit.exe"
TMP="$PWD/.tmptest/langtest"
LOG="$TMP/test.log"
LANGFILE="$LOCALAPPDATA/piGui/lang.txt"
[ -f "$LANGFILE" ] || LANGFILE="$USERPROFILE/AppData/Local/piGui/lang.txt"

fail=0
ok()   { echo "  通过：$1"; }
bad()  { echo "  失败：$1"; fail=1; }
kill_app() { taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 2; }

if [ ! -x "$EXE" ] || [ ! -x "$TYPEIT" ]; then
  echo "先编 build_ft/pigui.exe 和 tools/typeit.exe"
  exit 1
fi

kill_app
rm -rf "$TMP"; mkdir -p "$TMP"
SAVE_LANG=""
if [ -f "$LANGFILE" ]; then SAVE_LANG=$(cat "$LANGFILE"); fi

start_app() {  # $1 = PIGUI_LANG（要多加 env 就在调用处写 VAR=x start_app ...）
  rm -f "$LOG"
  ( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_LOG="$ROOTW/.tmptest/langtest/test.log" \
      PI_CODING_AGENT_SESSION_DIR="$ROOTW/.tmptest/sess" \
      PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js notify" \
      PIGUI_POS=1 PIGUI_SCALE=1.0 PIGUI_LANG="$1" ./pigui.exe >"$TMP/run.err" 2>&1 & )
  sleep 3
  # 日志文件得先出来（上一个实例的句柄可能还没关，rm 就会没删掉/新的建不出来）
  for _ in $(seq 1 10); do
    if [ -f "$LOG" ]; then break; fi
    sleep 0.5
  done
  if [ ! -f "$LOG" ]; then
    echo "  (调试) 日志没出来：dir=$(ls "$TMP" 2>&1)  proc=$(tasklist //FI "IMAGENAME eq pigui.exe" 2>&1 | grep -ci pigui)"
  fi
  "$TYPEIT" --raise >>"$TMP/typeit.log" 2>&1
  # 日志分块刷盘：等到 2 秒那次控件树打出来再抓坐标
  for _ in $(seq 1 20); do
    if grep -qa "位置 btn_send" "$LOG" 2>/dev/null; then break; fi
    sleep 0.5
  done
}

# 从日志里拿某个控件的中心坐标（取最后一次出现）
posof() {
  grep -a "位置 $1 type=" "$LOG" | tail -1 | sed 's/.*中心=\([0-9-]*\),\([0-9-]*\).*/\1 \2/'
}
click_pos() { # $1=x $2=y
  "$TYPEIT" --clickwin "$1" "$2" >>"$TMP/typeit.log" 2>&1
}

echo "== 用例 1：PIGUI_LANG=de 启动"
start_app de ""
if grep -qa "语言表 .*de.txt：读到" "$LOG"; then ok "读到 de 的语言表"; else bad "没读到 de 的语言表"; fi
if grep -qa "界面语言=de" "$LOG"; then ok "界面语言=de"; else bad "界面语言不是 de"; fi
RAIL=$(grep -a "位置 rail type=" "$LOG" | tail -1 | sed 's/.*尺=\([0-9]*\)x.*/\1/')
if [ -n "$RAIL" ] && [ "$RAIL" -lt 70 ]; then ok "竖栏还是窄的那条（图标按钮，不跟语言变宽：$RAIL px）"; else bad "竖栏宽了（$RAIL px）：左边应该只有图标"; fi
kill_app

echo "== 用例 2：点「语言」→ 选 Deutsch"
# 先把已存的语言设成 zh，保证点 Deutsch 是“真换语言”
mkdir -p "$(dirname "$LANGFILE")" 2>/dev/null; printf 'zh\n' > "$LANGFILE"
start_app zh ""
P=$(posof btn_lang)
if [ -z "$P" ]; then bad "找不到「语言」按钮的坐标"; kill_app; else
  set -- $P; click_pos "$1" "$2"
  # 弹窗的控件树是 80ms 后打的（open_dialog 里挂的 pos_dlg_timer）
  for _ in $(seq 1 10); do
    if grep -qa "打弹窗控件树位置 dlg_select" "$LOG" 2>/dev/null; then break; fi
    sleep 0.5
  done
  if grep -qa "按了「语言」" "$LOG"; then ok "「语言」按钮真的响应了"; else bad "「语言」按钮没响应"; fi
  if grep -qa "打弹窗控件树位置 dlg_select" "$LOG"; then ok "弹出了语言选择框"; else bad "没弹出语言选择框"; fi
  # 列表项是动态建的（没名字），按 y 排：zh en ja ko de ... 取第 5 个就是 Deutsch
  NTH=$(grep -aE "位置 (\?|pitem) type=button" "$LOG" | sed 's/.*中心=\([0-9-]*\),\([0-9-]*\).*/\2 \1/' \
        | sort -n | sed -n '5p' | awk '{print $2, $1}')
  if [ -z "$NTH" ]; then bad "抓不到列表项的坐标"; else
    set -- $NTH; click_pos "$1" "$2"
    sleep 2
    if grep -qa "选语言 Deutsch" "$LOG"; then ok "点到了列表里的 Deutsch"; else bad "没点到 Deutsch"; fi
    if grep -qa "语言表 .*de.txt：读到" "$LOG"; then ok "换语言：读到了 de 的表"; else bad "换语言没读表"; fi
    GOT=$(cat "$LANGFILE" 2>/dev/null)
    if [ "$GOT" = "de" ]; then ok "存下了选择（lang.txt=de）"; else bad "没存下选择（lang.txt=$GOT）"; fi
    if "$TYPEIT" --where >/dev/null 2>&1; then ok "换完语言程序还在（没崩）"; else bad "换完语言窗口没了"; fi
  fi
fi
kill_app

echo "== 用例 3：PIGUI_LANG_PICK=ja（换语言后重画界面）"
PIGUI_LANG_PICK=ja start_app en
for _ in $(seq 1 12); do
  if grep -qa "语言表 .*ja.txt：读到" "$LOG" 2>/dev/null; then break; fi
  sleep 0.5
done
if grep -qa "测试：换语言 ja" "$LOG"; then ok "触发换语言"; else bad "没触发换语言"; fi
if grep -qa "语言表 .*ja.txt：读到" "$LOG"; then ok "读到 ja 的语言表并重画"; else bad "没读到 ja 的表"; fi
if "$TYPEIT" --where >/dev/null 2>&1; then ok "重画之后窗口还在（没崩）"; else bad "重画后窗口没了"; fi
kill_app

if [ -n "$SAVE_LANG" ]; then printf '%s\n' "$SAVE_LANG" > "$LANGFILE"; fi
echo
if [ "$fail" = "0" ]; then echo "全过"; else echo "有失败项"; fi
exit $fail
