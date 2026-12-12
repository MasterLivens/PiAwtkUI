#!/usr/bin/env bash
# 开发用回归测试（只给开发跑，不进正式包）
#
# 用真鼠标点，验证这几件事：
#   1. 左边最上的「打开」→ 弹系统「选文件夹」框 → 选一个文件夹 → 在那个文件夹里启动 pi
#   2. 项目行右边的「+」→ 在这个文件夹下新建会话（不会把项目折叠掉）
#   3. 点项目名 → 折叠/展开
#
# 跑法：tools/test_new_folder.sh
# 前提：build_ft/pigui.exe 已经编好；pi 用 tools/fakepi.js 冒充，会话读 .tmptest/nf 里的假数据。
#
# 关键点：tools/typeit.exe 是 DPI 感知进程，--clickwin 用的就是 AWTK 里的坐标；
# 控件坐标从日志里「位置 xxx 中心=X,Y」抓（PIGUI_POS=1 打的），不写死，省得缩放一变就对不上。

set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD" 2>/dev/null || echo "$PWD")
EXE="$PWD/build_ft/pigui.exe"
TYPEIT="$PWD/tools/typeit.exe"
TMP="$PWD/.tmptest/nf"   # 别写 .tmptest 根：那下面还放着别的测试和开发用的小脚本
LOG="$TMP/test.log"
SHOTDIR="$TMP/shot"

fail=0
ok()   { echo "  通过：$1"; }
bad()  { echo "  失败：$1"; fail=1; }
kill_app() { taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 1; }

if [ ! -x "$EXE" ] || [ ! -x "$TYPEIT" ]; then
  echo "先编 build_ft/pigui.exe 和 tools/typeit.exe"
  echo "  gcc -Wall -O1 tools/typeit.c -o tools/typeit.exe -luser32"
  exit 1
fi

# ---------- 假项目 + 假会话 ----------
# 选框里输的路径用反斜杠；写进假会话 json 里的 cwd 必须用正斜杠：json 字符串里
# \W \p 这种是非法转义，cJSON 解不出来，cwd 就丢了，侧栏会按会话目录的子目录名
# 分组（测出来就不是“项目 projA”，项目行的「+」也就不是你要的那个文件夹）
ROOTF=${ROOTW//\\//}
PROJA="$ROOTW\\.tmptest\\nf\\projA"
PROJB="$ROOTW\\.tmptest\\nf\\projB"
PROJC="$ROOTW\\.tmptest\\nf\\projC"
SESS="$ROOTW\\.tmptest\\nf\\sess"
FW_A="$ROOTF/.tmptest/nf/projA"
FW_B="$ROOTF/.tmptest/nf/projB"
rm -rf "$TMP"
mkdir -p "$TMP/sess/pA" "$TMP/projA" "$TMP/projB" "$TMP/projC" "$SHOTDIR"
printf '{"type":"session","id":"s1","cwd":"%s"}\n{"type":"message","message":{"role":"user","content":"会话 A"}}\n' "$FW_A" > "$TMP/sess/pA/a.jsonl"
printf '{"type":"session","id":"s2","cwd":"%s"}\n{"type":"message","message":{"role":"user","content":"会话 B"}}\n' "$FW_B" > "$TMP/sess/pA/b.jsonl"

start_app() {
  rm -f "$LOG"
  kill_app   # 上一个实例的窗口还在的话，真鼠标会点到它身上（同一个标题，看不出来）
  ( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_LOG="$ROOTW/.tmptest/nf/test.log" \
      PI_CODING_AGENT_SESSION_DIR="$SESS" \
      PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js notify" \
      PIGUI_POS=1 PIGUI_ROWS=1 PIGUI_LANG=zh PIGUI_SCALE=1.0 ./pigui.exe >/dev/null 2>&1 & )
  sleep 3
  "$TYPEIT" --raise >>"$TMP/typeit.log" 2>&1   # 拉最前，不然后明白点了哪
  # 日志是分块刷盘的：等「位置」那批行真到磁盘上再抓坐标（不等一下就会“找不到坐标”）
  for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16; do
    grep -q "位置 btn_send" "$LOG" && return 0
    sleep 0.5
  done
  echo "  日志里迟迟没有「位置」行（PIGUI_POS=1 没生效？窗口没建起来？）"
}

# 从日志抓某个控件的中心坐标，吐 "x y"（日志刷盘有延迟，自己等一下）
pos_of() {
  local line x y i
  line=""
  for i in 1 2 3 4 5 6 7 8 9 10; do
    line=$(grep -m1 "位置 $1 " "$LOG" || true)
    [ -n "$line" ] && break
    sleep 0.4
  done
  [ -z "$line" ] && return 1
  x=$(printf '%s' "$line" | sed -n 's/.*中心=\([0-9-]*\),.*/\1/p')
  y=$(printf '%s' "$line" | sed -n 's/.*,\([0-9-]*\) 尺=.*/\1/p')
  if [ -z "$x" ] || [ -z "$y" ]; then return 1; fi
  echo "$x $y"
}

# 点一下，然后等日志里出现某句话；没等到就再点一次。
# （窗口刚被拉起来的时候头一发点击经常被系统吃掉，这跟真人遇到的“头一下没反应”是同一件事）
click_until() {
  local x=$1 y=$2 pat=$3 n k
  for n in 1 2 3; do
    "$TYPEIT" --clickwin "$x" "$y" >>"$TMP/typeit.log" 2>&1
    for k in 1 2 3 4 5 6 7 8; do
      grep -q "$pat" "$LOG" && return 0
      sleep 0.4
    done
  done
  return 1
}

echo "== 用例 1：「打开」→ 选文件夹 → 在那个文件夹里开 pi =="
start_app
if ! p=$(pos_of btn_folder); then echo "  日志里没找到 btn_folder 的坐标"; kill_app; exit 1; fi
set -- $p; BN_X=$1; BN_Y=$2
echo "  「打开」中心 = $BN_X,$BN_Y"
if click_until "$BN_X" "$BN_Y" "按了「打开」"; then ok "「打开」按钮真的响应了"; else bad "「打开」按钮没反应（这就是用户报的那个毛病）"; fi
powershell -NoProfile -ExecutionPolicy Bypass -File tools/shot.ps1 -Out "$ROOTW\\.tmptest\\nf\\shot\\1_after_open.png" -Full >/dev/null 2>&1
grep -q "弹系统「选文件夹」框" "$LOG" && ok "去弹系统选文件夹框了" || bad "根本没去弹框"
# 在框里输入路径 + 两次回车（第一次确认名字，第二次=选中这个文件夹）
"$TYPEIT" --wait 900 --text "$PROJC" --enter --wait 600 --enter --wait 1200 >>"$TMP/typeit.log" 2>&1
grep -q "选了项目文件夹" "$LOG" && ok "选到了文件夹：$(grep -m1 '选了项目文件夹' "$LOG" | sed 's/.*选了项目文件夹 //')" || bad "没拿到文件夹：$(grep -m1 '没选成' "$LOG")"
grep -q "piGui: 启动 pi：" "$LOG" && ok "在这个文件夹里启动了 pi" || bad "没启动 pi"
grep -q "侧栏行" "$LOG" && ok "侧栏刷了" || true
kill_app

echo "== 用例 2：项目行的「+」→ 在这个文件夹下新建会话 =="
start_app
if ! p=$(pos_of pnew); then echo "  日志里没找到 pnew 的坐标（侧栏没建出项目行？）"; kill_app; exit 1; fi
set -- $p; PL_X=$1; PL_Y=$2
echo "  第一个项目行「+」中心 = $PL_X,$PL_Y"
if click_until "$PL_X" "$PL_Y" "项目行「+」"; then ok "「+」真的响应了"; else bad "「+」没反应"; fi
grep -q "piGui: 启动 pi：" "$LOG" && ok "在这个文件夹里开了新会话" || bad "没开新会话"
powershell -NoProfile -ExecutionPolicy Bypass -File tools/shot.ps1 -Out "$ROOTW\\.tmptest\\nf\\shot\\2_after_plus.png" -Title piGui >/dev/null 2>&1
grep -q "点了项目名" "$LOG" && bad "点「+」把项目折叠了（RET_STOP 没起作用）" || ok "没顺手把项目折叠"
kill_app

echo "== 用例 3：点项目名 → 折叠 =="
start_app
if ! p=$(pos_of prow); then echo "  日志里没找到 prow 的坐标（项目行）"; kill_app; exit 1; fi
set -- $p; SR_X=$1; SR_Y=$2
grep -q "位置 btn_new " "$LOG" && bad "左边竖栏里还有「新建」按钮（应该只留「打开」）" || ok "「新建」已删掉，只剩「打开」"
echo "  第一个项目行(prow)中心 = $SR_X,$SR_Y"
if click_until "$((SR_X - 60))" "$SR_Y" "点了项目名.*折叠=1"; then ok "项目折叠了"; else bad "点项目名没折叠（看看是不是点到别的窗口上了）"; fi
# 折叠以后 projA 底下那条会话应该不见（projB 的会话还在，它没折叠）
last=$(awk '/点了项目名/{n=NR} n && NR>n && /侧栏行/' "$LOG" | tail -20)
printf '%s\n' "$last" | grep -q "会话 A" && bad "折叠后还能看见 projA 的会话行" || ok "折叠后 projA 的会话行藏起来了"
printf '%s\n' "$last" | tail -4
kill_app

echo
if [ "$fail" = 0 ]; then echo "全部通过（日志：$LOG，截图：$SHOTDIR）"; else echo "有失败，看日志：$LOG"; fi
exit $fail
