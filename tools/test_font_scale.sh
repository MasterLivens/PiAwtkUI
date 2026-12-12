#!/usr/bin/env bash
# 字号缩放回归：样式/代码里的字号是 100%（96 DPI）基准下的真像素（字身 EM），
# 放大只走 AWTK 原生那一个口子 system_info()->font_scale：
#     font_scale = 屏幕 DPI ÷ 96 × 用户倍数 × 系统“文本大小”倍数
# 见 src/app.c 的 scale_compute / src/main.c 的 standard_font_size。
#
# 检查两件事：
#   1) font_scale 这个数按 DPI / 用户倍数算对（日志那行）；
#   2) 真渲染的像素确实等比变（PIGUI_DEMO + PIGUI_LAYOUT_DEBUG 量实测行高）。
# PIGUI_FONT_DPI=<dpi> = 假装这台屏是这个 DPI（把比例定死，回归才可控）。
# 用法：bash tools/test_font_scale.sh
set -u
cd "$(dirname "$0")/.."
ROOT="$(pwd)"
ROOTW="$(cygpath -w "$ROOT")"
D=".tmptest/fscale"
BIN_DEFAULT="./build_ft/pigui.exe"
BIN_HOOK="./build_fixdbg/pigui.exe"   # 有 PIGUI_ZOOM_AT 这类测试钩子
mkdir -p "$D"

fails=0
fail() { fails=$((fails + 1)); echo "  失败：$1"; }
ok()   { echo "  ok：$1"; }

# 起一次，抓「font_scale=」那行，然后关掉
# 用法：scale_line <日志> <PIGUI_FONT_DPI(可空)> <PIGUI_SCALE(可空)> [额外环境变量...]
scale_line() {
  local log="$1" fdpi="$2" zoom="$3"; shift 3
  local line app wlog extra="$*"
  rm -f "$log"
  wlog="$(echo "$log" | sed 's|/|\\\\|g')"
  local envs=(PIGUI_DEBUG=1 PIGUI_LANG=en PIGUI_NO_TEXT_SCALE=1 PIGUI_NO_MAX=1
              PIGUI_LOG="$ROOTW\\$wlog")
  [[ -n "$fdpi" ]] && envs+=(PIGUI_FONT_DPI="$fdpi")
  [[ -n "$zoom" ]] && envs+=(PIGUI_SCALE="$zoom")
  env "${envs[@]}" $extra "$BIN_DEFAULT" --project "$ROOT/.tmptest/fscale" >/dev/null 2>&1 &
  app=$!
  line=""
  for i in $(seq 1 60); do
    sleep 0.5
    line="$(grep -m1 'font_scale=' "$log" 2>/dev/null)"
    [[ -n "$line" ]] && break
  done
  kill $app 2>/dev/null
  wait $app 2>/dev/null
  echo "$line"
}

fs_of()  { echo "$1" | sed -n 's/.*font_scale=\([0-9.]*\).*/\1/p'; }
px_of()  { echo "$1" | sed -n 's/.*→\([0-9]*\)像素.*/\1/p'; }
sc_of()  { echo "$1" | sed -n 's/.*比例=\([0-9.]*\).*/\1/p'; }

# 实测宽度：开 demo 会话 + 排版调试，取第一条「排版 … -> w=N h=M」里没换行的那条
# （宽度只跟字号有关，不混行距；行距另量）
layout_wh() {
  local log="$1" fdpi="$2" zoom="$3" app wlog
  rm -f "$log"
  wlog="$(echo "$log" | sed 's|/|\\\\|g')"
  PIGUI_DEBUG=1 PIGUI_DEMO=1 PIGUI_LAYOUT_DEBUG=1 PIGUI_LANG=en PIGUI_NO_TEXT_SCALE=1 \
    PIGUI_NO_MAX=1 PIGUI_FONT_DPI="$fdpi" PIGUI_SCALE="$zoom" \
    PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js" \
    PIGUI_LOG="$ROOTW\\$wlog" "$BIN_HOOK" --project "$ROOT/.tmptest/fscale" >/dev/null 2>&1 &
  app=$!
  for i in $(seq 1 60); do
    sleep 0.5
    grep -m1 '排版 ' "$log" >/dev/null 2>&1 && break
  done
  sleep 1
  kill $app 2>/dev/null
  wait $app 2>/dev/null
  grep -m1 '排版 ' "$log" | sed -n 's/.*w=\([0-9]*\) h=\([0-9]*\).*/\1 \2/p'
}

echo "== 用例 1：font_scale 跟 DPI 走（用户倍数 1.0 → 1.00 / 1.50 / 2.00）=="
for pair in "96 1.00 18" "144 1.50 27" "192 2.00 36"; do
  set -- $pair
  dpi="$1"; want_fs="$2"; want_px="$3"
  line="$(scale_line "$D/c1_$dpi.log" "$dpi" 1)"
  echo "    $line"
  fs="$(fs_of "$line")"; px="$(px_of "$line")"
  if [[ "$fs" != "$want_fs" || "$px" != "$want_px" ]]; then
    fail "PIGUI_FONT_DPI=$dpi：期望 font_scale=$want_fs（18像素=$want_px像素），实际 $fs（$px）"
  else
    ok "DPI=$dpi：font_scale=$fs，18像素=$px像素"
  fi
done

echo "== 用例 2：用户倍数（Ctrl+= 那个）只改 font_scale，样式里的字号不动 =="
line="$(scale_line "$D/c2.log" 96 1.5)"
echo "    $line"
fs="$(fs_of "$line")"; px="$(px_of "$line")"
if [[ "$fs" != "1.50" || "$px" != "27" ]]; then
  fail "96 DPI × 1.5 期望 font_scale=1.50（18像素=27像素），实际 $fs（$px）"
else
  ok "96 DPI × 用户 1.5：font_scale=1.50，18像素=27像素"
fi

echo "== 用例 3：不指定 DPI 时真从系统取（不是写死 96）=="
line="$(scale_line "$D/c3.log" "" 1)"
echo "    $line"
sc="$(sc_of "$line")"; px="$(px_of "$line")"
if [[ -z "$sc" || -z "$px" ]]; then
  fail "没抓到比例 / 像素数"
else
  dpi="$(awk -v s="$sc" 'BEGIN { printf "%d", s * 96 + 0.5 }')"
  line2="$(scale_line "$D/c3b.log" "$dpi" 1)"
  px2="$(px_of "$line2")"
  if [[ "$px" != "$px2" ]]; then
    fail "系统比例=$sc（≈DPI $dpi）时 18像素=$px，但喂 PIGUI_FONT_DPI=$dpi 得到 $px2"
  else
    ok "系统比例=$sc（≈DPI $dpi）：18像素=$px，和显式喂同一个 DPI 一致"
  fi
fi

echo "== 用例 4：真渲染等比放大（量排版实测行高，不是日志里的换算）=="
if [[ ! -x "$BIN_HOOK" ]]; then
  echo "  跳过（没有 $BIN_HOOK，用例 4/5 需要带测试钩子的构建）"
else
  read w96 h96 <<<"$(layout_wh "$D/c4_96.log" 96 1)"
  read w144 h144 <<<"$(layout_wh "$D/c4_144.log" 144 1)"
  read w192 h192 <<<"$(layout_wh "$D/c4_192.log" 192 1)"
  echo "    实测：宽 $w96 → $w144 → $w192（行高 $h96 → $h144 → $h192）"
  if [[ -z "$w96" || -z "$w144" || -z "$w192" ]]; then
    fail "没量到排版宽度（demo 会话没起来？）"
  else
    # 宽度只由字号定（每个字模的前进量取整，允许 ±12%）；行距、边距不掺进来。
    awk -v a="$w96" -v b="$w144" 'BEGIN { r=b/a; exit !(r>1.30 && r<1.70) }' \
      || fail "DPI96→144 宽比应≈1.5，实际 $w96→$w144"
    awk -v a="$w96" -v b="$w192" 'BEGIN { r=b/a; exit !(r>1.70 && r<2.30) }' \
      || fail "DPI96→192 宽比应≈2.0，实际 $w96→$w192"
    [[ -n "$h96" && -n "$h192" && "$h192" -gt "$h96" ]] \
      || fail "行高没跟着放大：$h96 → $h192"
    ok "字号、行高一起等比走（宽 $w96 → $w144 → $w192）"
  fi

  echo "== 用例 5：运行时改倍数（PIGUI_ZOOM_AT），改完实测也要跟上 =="
  rm -f "$D/c5.log"
  wlog="$(echo "$D/c5.log" | sed 's|/|\\\\|g')"
  PIGUI_DEBUG=1 PIGUI_DEMO=1 PIGUI_LAYOUT_DEBUG=1 PIGUI_LANG=en PIGUI_NO_TEXT_SCALE=1 \
    PIGUI_NO_MAX=1 PIGUI_FONT_DPI=96 PIGUI_SCALE=1 PIGUI_ZOOM_AT=150 \
    PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js" \
    PIGUI_LOG="$ROOTW\\$wlog" "$BIN_HOOK" --project "$ROOT/.tmptest/fscale" >/dev/null 2>&1 &
  app=$!
  sleep 14
  kill $app 2>/dev/null
  wait $app 2>/dev/null
  line="$(grep '缩放生效' "$D/c5.log" | tail -1)"
  echo "    $line"
  fs="$(fs_of "$line")"
    # demo 里是 fakepi（文案固定）。把放大前 / 放大后的排版行按「文案 -> 宽」各存一份，
  # 取两边都出现的文案（挑放大前最宽的那条，量起来最准）比宽度。
  awk -v bef="$D/c5_before" -v aft="$D/c5_after" '{
         if (index($0, "缩放生效") > 0) { f = 1; next }
         if (match($0, /-> w=[0-9]+ h=[0-9]+ \|/)) {
           head = substr($0, RSTART, RLENGTH); t = substr($0, RSTART + RLENGTH + 1);
           w = head; sub(/.*-> w=/, "", w); sub(/ .*/, "", w);
           print t "\t" w > (f ? aft : bef)
         }
       }' "$D/c5.log"
  pair="$(join -t $'\t' -1 1 -2 1 <(sort -u "$D/c5_before") <(sort -u "$D/c5_after") \
          | awk -F'\t' '$2+0 > 0 && $3+0 > 0 { print $1 "\t" $2 "\t" $3 }' \
          | sort -t $'\t' -k2,2nr | head -1)"
  txt="$(printf '%s' "$pair" | cut -f1 | cut -c1-32)"
  w0="$(printf '%s' "$pair" | cut -f2)"
  w="$(printf '%s' "$pair" | cut -f3)"
  echo "    放大前后同文案「$txt」：宽 $w0 → $w"
  if [[ "$fs" != "1.50" ]]; then
    fail "PIGUI_ZOOM_AT=150 后 font_scale 应为 1.50，实际 $fs"
  elif [[ -z "$w" || -z "$w0" ]]; then
    fail "没量到放大前后的宽度（放大前后没有共同文案的排版行）"
  else
    awk -v a="$w0" -v b="$w" 'BEGIN { r=b/a; exit !(r>1.25) }' \
      || fail "运行时放大没生效：$w0 → $w"
    ok "运行时 Ctrl+= 到位：font_scale=1.50，宽 $w0 → $w"
  fi
fi

echo
if [[ $fails == 0 ]]; then
  echo "全过（日志：$ROOT/$D）"
  exit 0
fi
echo "$fails 条失败（日志：$ROOT/$D）"
exit 1
