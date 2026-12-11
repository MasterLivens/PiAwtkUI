#!/usr/bin/env bash
# 字号单位（磅）回归：磅→像素必须跟着 DPI 走（DPI 从系统取），且不能双重放大。
#   换算式：像素 = round(磅 × 字号DPI ÷ 72)，字号DPI = 系统 DPI × 用户倍数
# 用法：bash tools/test_font_pt.sh
set -u
cd "$(dirname "$0")/.."
ROOT="$(pwd)"
ROOTW="$(cygpath -w "$ROOT")"
D=".tmptest/fontpt"
LOG="$D/test.log"
mkdir -p "$D"

fails=0
fail() {
  fails=$((fails + 1))
  echo "  失败：$1"
}
ok() {
  echo "  ok：$1"
}

# 起一次，抓「字号DPI=… （…16磅=N像素）」那行，然后关掉
# 用法：scale_line <日志> <PIGUI_FONT_DPI(可空)> <PIGUI_SCALE(可空)>
scale_line() {
  local log="$1" fdpi="$2" zoom="$3" line app i wlog
  rm -f "$log"
  wlog="$(echo "$log" | sed 's|/|\\\\|g')"
  if [[ -n "$fdpi" && -n "$zoom" ]]; then
    PIGUI_DEBUG=1 PIGUI_LANG=en PIGUI_FONT_DPI="$fdpi" PIGUI_SCALE="$zoom" \
      PIGUI_LOG="$ROOTW\\$wlog" ./build_ft/pigui.exe --project "$ROOT/.tmptest/fontpt" >/dev/null 2>&1 &
  elif [[ -n "$fdpi" ]]; then
    PIGUI_DEBUG=1 PIGUI_LANG=en PIGUI_FONT_DPI="$fdpi" \
      PIGUI_LOG="$ROOTW\\$wlog" ./build_ft/pigui.exe --project "$ROOT/.tmptest/fontpt" >/dev/null 2>&1 &
  elif [[ -n "$zoom" ]]; then
    PIGUI_DEBUG=1 PIGUI_LANG=en PIGUI_SCALE="$zoom" \
      PIGUI_LOG="$ROOTW\\$wlog" ./build_ft/pigui.exe --project "$ROOT/.tmptest/fontpt" >/dev/null 2>&1 &
  else
    PIGUI_DEBUG=1 PIGUI_LANG=en \
      PIGUI_LOG="$ROOTW\\$wlog" ./build_ft/pigui.exe --project "$ROOT/.tmptest/fontpt" >/dev/null 2>&1 &
  fi
  app=$!
  line=""
  for i in $(seq 1 60); do
    sleep 0.5
    line="$(grep -m1 '字号DPI=' "$log" 2>/dev/null)"
    [[ -n "$line" ]] && break
  done
  kill $app 2>/dev/null
  wait $app 2>/dev/null
  echo "$line"
}

# 从日志行里取「字号DPI=」后面的数和「=N像素」里的 N
dpi_of() {
  echo "$1" | sed -n 's/.*字号DPI=\([0-9.]*\).*/\1/p'
}
px_of() {
  echo "$1" | sed -n 's/.*=\([0-9]*\)像素.*/\1/p'
}

echo "== 用例 1：磅→像素按 DPI 换算（用户倍数 1.0：16磅 → 16 / 21 / 32 像素）=="
for pair in "72 16" "96 21" "144 32"; do
  set -- $pair
  dpi="$1" want="$2"
  line="$(scale_line "$D/c1.log" "$dpi" 1)"
  echo "    $line"
  got="$(px_of "$line")"
  if [[ -z "$got" ]]; then
    fail "PIGUI_FONT_DPI=$dpi 没抓到字号DPI 那行"
  elif [[ "$got" != "$want" ]]; then
    fail "PIGUI_FONT_DPI=$dpi：期望 16磅=$want像素，实际 $got"
  else
    ok "DPI=$dpi：16磅=$got像素"
  fi
done

echo "== 用例 2：用户倍数打包进 DPI（系统 96 × 1.5 = 144 → 16磅=32像素）=="
line="$(scale_line "$D/c2.log" 96 1.5)"
echo "    $line"
d="$(dpi_of "$line")"
got="$(px_of "$line")"
if [[ "$d" != "144.0" || "$got" != "32" ]]; then
  fail "期望 字号DPI=144.0 且 16磅=32像素，实际 字号DPI=$d 像素=$got"
else
  ok "Ctrl+= 那种放大只改 DPI 一个值，磅数不用动"
fi

echo "== 用例 3：不指定 DPI 时从系统取（不是写死的 72/96）=="
line="$(scale_line "$D/c3.log" "" 1)"
echo "    $line"
d="$(dpi_of "$line")"
px="$(px_of "$line")"
if [[ -z "$d" || -z "$px" ]]; then
  fail "没抓到字号DPI / 像素数"
else
  awk -v d="$d" 'BEGIN { exit !(d > 71 && d <= 480) }' || fail "系统 DPI=$d 不合理"
  # 同一个 DPI 用 PIGUI_FONT_DPI 再喂一遍，像素数应当一样：说明这个值真在换算路径上
  line2="$(scale_line "$D/c3b.log" "$d" 1)"
  px2="$(px_of "$line2")"
  if [[ "$px" != "$px2" ]]; then
    fail "系统 DPI=$d 时 16磅=$px像素，但喂同一个 DPI 得到 $px2像素（换算路径不一致）"
  else
    ok "系统 DPI=$d（os_window_dpi 取的）：16磅=$px像素，和显式喂同一个 DPI 一致"
  fi
fi

echo
if [[ $fails == 0 ]]; then
  echo "全过（日志：$ROOT/$D）"
  exit 0
fi
echo "$fails 条失败（日志：$ROOT/$D）"
exit 1
