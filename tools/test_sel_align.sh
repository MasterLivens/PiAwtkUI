#!/usr/bin/env bash
# 开发用回归：200% 缩放下多选工具条的按钮必须仍然卡在侧栏那一行里（左右都不许顶出去），
# 而且“已选几个”得看得见——条里放不下就搬到顶部「Sessions」标题里。
#
# 跑法：tools/test_sel_align.sh    （前提：build_ft/pigui.exe、tools/typeit.exe 已编好）
# 为什么写这条：以前按钮宽度写死 SC(70)/SC(52)/SC(52)，200%（或德语那种长文案）时
# 整排比行还宽 → 左边顶出侧栏、计数被压在按钮底下。

set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD" 2>/dev/null || echo "$PWD")
ROOTF=${ROOTW//\\//}
EXE="$PWD/build_ft/pigui.exe"
TYPEIT="$PWD/tools/typeit.exe"
TMP="$PWD/.tmptest/selalign"
SESS="$TMP/sess/pA"
PROJ="$TMP/projA"
LOG="$TMP/test.log"
PROJW=$(cygpath -w "$PROJ")

fail=0
ok()  { echo "  通过：$1"; }
bad() { echo "  失败：$1"; fail=1; }
kill_app() { taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 1; }
[ -x "$EXE" ] && [ -x "$TYPEIT" ] || { echo "先编 build_ft/pigui.exe 和 tools/typeit.exe"; exit 1; }

rm -rf "$TMP"; mkdir -p "$SESS" "$PROJ"
for n in aaa bbb; do
  printf '{"type":"session","id":"%s","cwd":"%s/.tmptest/selalign/projA"}\n{"type":"message","message":{"role":"user","content":"%s"}}\n' "$n" "$ROOTF" "$n" > "$SESS/$n.jsonl"
done

kill_app
( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_POS=1 PIGUI_POSLOOP=1 PIGUI_ROWS=1 PIGUI_LANG=en \
    PIGUI_SCALE=2.0 PI_CODING_AGENT_SESSION_DIR="$ROOTW\\.tmptest\\selalign\\sess" \
    PIGUI_LOG="$ROOTW/.tmptest/selalign/test.log" \
    PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js" ./pigui.exe "$PROJW" >/dev/null 2>&1 & )
sleep 3.5
"$TYPEIT" --raise >/dev/null 2>&1
for _ in $(seq 1 20); do grep -qa "位置 btn_send " "$LOG" && break; sleep 0.5; done

# 矩形：<name> -> "left top right bottom"
boxof() {
  local line l w x y
  line=$(grep -a "位置 $1 " "$LOG" | grep -v "可见=0" | tail -1)
  [ -z "$line" ] && return 1
  x=$(echo "$line" | sed 's/.*中心=\([0-9-]*\),.*/\1/')
  y=$(echo "$line" | sed 's/.*,中心=[0-9-]*,\([0-9-]*\).*/\1/')
  y=$(echo "$line" | sed 's/.*中心=[0-9-]*,\([0-9-]*\).*/\1/')
  w=$(echo "$line" | sed 's/.*尺=\([0-9]*\)x.*/\1/')
  h=$(echo "$line" | sed 's/.*x\([0-9]*\) 可见.*/\1/')
  echo "$((x - w / 2)) $((y - h / 2)) $((x + w / 2)) $((y + h / 2))"
}

for L in 1 2 3; do   # 进多选，顺便等一遍新的坐标
  "$TYPEIT" --key "ctrl+a" >/dev/null 2>&1
  sleep 1.2
  grep -qa "位置 selbar " "$LOG" && break
done

sb=$(boxof selbar) || true
if [ -z "${sb:-}" ]; then bad "日志里没有 selbar（没进多选模式？）"; kill_app; exit 1
fi
read -r SL ST SR SB <<<"$sb"
ok "多选那条：x $SL..$SR"

badcnt=0
for b in btn_sel_del btn_sel_done btn_sel_stop; do
  bb=$(boxof "$b") || true
  if [ -z "${bb:-}" ]; then bad "$b 看不见"; badcnt=1; continue; fi
  read -r bl bt br bb2 <<<"$bb"
  if [ "$bl" -lt "$SL" ] || [ "$br" -gt "$SR" ]; then
    bad "$b 顶出那条之外了（$bl..$br 不在 $SL..$SR 里）"; badcnt=1
  else
    ok "$b 在行内（$bl..$br）"
  fi
done
[ "$badcnt" = 0 ] && ok "三颗按钮都卡在行的左右边界里"

# 计数那颗（要是还看得见）不能被按钮压住：它的右边界必须在「停止」的左边界左边
lc=$(boxof lb_sel_count) || true
if [ -n "${lc:-}" ]; then
  read -r cl ct cr cb <<<"$lc"
  st=$(boxof btn_sel_stop); read -r _ _ _ _ <<<"$st"; sl2=$(echo "$st" | awk '{print $1}')
  if [ "$cl" -lt "$SL" ]; then
    bad "「已选 N 个」顶出行的左边界（$cl < $SL）"
  elif [ "$cr" -gt "$sl2" ]; then
    bad "「已选 N 个」被「停止」压住了（它到 $cr，停止从 $sl2 起）"
  else
    ok "「已选 N 个」在左边、没被按钮压住（$cl..$cr，停止从 $sl2 起）"
  fi
else
  ok "条里没放计数（挤不下，走顶部标题那条路）"
fi

if grep -qa "text=2 selected" "$LOG" || grep -qa "text=Sessions (2 selected)" "$LOG"; then
  ok "已选 2 个看得到（条里或顶部标题里）"
else
  bad "已选几个没地方显示（条里、顶部标题里都没有）"
fi

kill_app
[ "$fail" = 0 ] && echo "全过（日志：$LOG）" || echo "有失败项，日志：$LOG"
exit $fail
