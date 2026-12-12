#!/usr/bin/env bash
# 开发用回归测试（只给开发跑，不进正式包）
#
# 验证侧栏会话行的时间：不能全显示“刚刚”。
#   5 个假会话，修改时间分别是 现在 / 7 分钟前 / 3 小时前 / 3 天前 / 20 天前，
#   期望分别打成：Just now / 7 min ago / 3 h ago / 3 days ago / 今年的日期
#   （20 天前那条走“打日期”那条路：以前 FILETIME 换算少加了 1601→1970，会打成 1657-xx-xx）
#
# 跑法：tools/test_side_times.sh
# 前提：build_ft/pigui.exe 已编好。日志靠 PIGUI_ROWS=1（它会打“时间=xxx”）。

set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD" 2>/dev/null || echo "$PWD")
EXE="$PWD/build_ft/pigui.exe"
TYPEIT="$PWD/tools/typeit.exe"
TMP="$PWD/.tmptest/times"
SESS="$TMP/sess/pT"
PROJ="$TMP/projX"
LOG="$TMP/test.log"

fail=0
ok()   { echo "  通过：$1"; }
bad()  { echo "  失败：$1"; fail=1; }
kill_app() { taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 2; }

if [ ! -x "$EXE" ] || [ ! -x "$TYPEIT" ]; then
  echo "先编 build_ft/pigui.exe 和 tools/typeit.exe"
  exit 1
fi

kill_app
rm -rf "$TMP"; mkdir -p "$SESS" "$PROJ"
# 假会话 json 里的 cwd 用正斜杠（反斜杠在 json 里是非法转义，cwd 会丢）
ROOTF=${ROOTW//\\//}
i=1
for n in now 7min 3h 3d 20d; do
  printf '{"type":"session","id":"tm%d","cwd":"%s/.tmptest/times/projX"}\n{"type":"message","message":{"role":"user","content":"T %s"}}\n' "$i" "$ROOTF" "$n" > "$SESS/$n.jsonl"
  i=$((i + 1))
done

# 改修改时间（PowerShell：Windows 下最稳的写法）
SESSW=$(cygpath -w "$SESS")
powershell -NoProfile -Command "\$d=Get-Date; \$m=@{'now.jsonl'=0;'7min.jsonl'=-7;'3h.jsonl'=-180;'3d.jsonl'=-4320;'20d.jsonl'=-28800}; foreach(\$k in \$m.Keys){ \$f='$SESSW\'+\$k; (Get-Item \$f).LastWriteTime=\$d.AddMinutes(\$m[\$k]) }" >/dev/null 2>&1

( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_LOG="$ROOTW/.tmptest/times/test.log" \
    PI_CODING_AGENT_SESSION_DIR="$ROOTW\.tmptest\times\sess" \
    PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js notify" \
    PIGUI_ROWS=1 PIGUI_LANG=en PIGUI_SCALE=1.0 ./pigui.exe >/dev/null 2>&1 & )
sleep 4
for _ in $(seq 1 16); do
  if grep -qa "侧栏行 4 = " "$LOG" 2>/dev/null; then break; fi
  sleep 0.5
done

YEAR=$(date +%Y)
grep -a "侧栏行 .*时间=" "$LOG" | sed 's/^.*piGui: /  /'
grep -qa "时间=T now）*.*=Just now" "$LOG" 2>/dev/null || true
if grep -a "T 7min" "$LOG" | grep -qa "时间=7 min ago"; then ok "7 分钟前那条打对了"; else bad "7 分钟前那条打错"; fi
if grep -a "T 3h" "$LOG" | grep -qa "时间=3 h ago"; then ok "3 小时前那条打对了"; else bad "3 小时前那条打错"; fi
if grep -a "T 3d" "$LOG" | grep -qa "时间=3 days ago"; then ok "3 天前那条打对了"; else bad "3 天前那条打错"; fi
if grep -a "T 20d" "$LOG" | grep -qa "时间=$YEAR-"; then ok "20 天前那条打的是今年日期（不是 1657 年）"; else bad "20 天前那条日期不对"; fi
if grep -a "T now" "$LOG" | grep -qa "时间=Just now"; then ok "刚写的那条是 Just now"; else bad "刚写的那条不是 Just now"; fi
# 数“有几条会话打成了刚刚”——得按会话名去重：侧栏 dump 会打好几遍（pi 启动、刷新都会）。
N=$(grep -a "时间=Just now" "$LOG" | sed -n 's/.*侧栏行 [0-9]* = 会话 \(.*\) 状态=.*/\1/p' | sort -u | wc -l)
if [ "$N" -le 1 ]; then ok "没有“全部刚刚”（只有 $N 条）"; else bad "有 $N 条都是刚刚（时间算错了）"; fi
kill_app
echo
if [ "$fail" = "0" ]; then echo "全过"; else echo "有失败项（日志：$LOG）"; fi
exit $fail
