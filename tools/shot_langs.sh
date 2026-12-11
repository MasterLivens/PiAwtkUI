#!/usr/bin/env bash
# 开发用：一门语言截两张图（主界面 + 关于框），看看哪门语言显示不出来
# （字形缺 / 表没读到 / 文案溢出）。跑法：bash tools/shot_langs.sh
set -u
cd "$(dirname "$0")/.."
ROOTW=$(cygpath -w "$PWD")
OUT="$ROOTW/.tmptest/langs"
rm -rf "$PWD/.tmptest/langs"; mkdir -p "$OUT"
# 三行假会话，够看出字形缺不缺
S="$ROOTW\\.tmptest\\langs\\sess\\pL"
mkdir -p "$PWD/.tmptest/langs/sess/pL"
printf '{"type":"session","id":"u1","cwd":"%s/.tmptest/langs/proj"}\n{"type":"message","message":{"role":"user","content":"hello there"}}\n' "$ROOTW" > "$PWD/.tmptest/langs/sess/pL/s1.jsonl"
taskkill //F //IM pigui.exe >/dev/null 2>&1
for L in zh en ja ko de fr es ru vi; do
  for A in "" "1"; do
    SFX=$([ -n "$A" ] && echo "_about" || echo "")
    ( cd build_ft && PIGUI_DEBUG=1 PIGUI_LOG="$ROOTW/.tmptest/langs/$L$SFX.log" \
        PI_CODING_AGENT_SESSION_DIR="$ROOTW\\.tmptest\\langs\\sess" \
        PIGUI_PI_CMD="node $ROOTW/tools/fakepi.js notify" PIGUI_LANG=$L \
        PIGUI_ABOUT=${A:-} ./pigui.exe >/dev/null 2>&1 & )
    sleep $([ -n "$A" ] && echo 6 || echo 4)
    tools/typeit.exe --raise >/dev/null 2>&1
    sleep 0.5
    powershell -NoProfile -ExecutionPolicy Bypass -File tools/shot.ps1 -Out "$OUT/$L$SFX.png" -NoRaise >/dev/null 2>&1
    taskkill //F //IM pigui.exe >/dev/null 2>&1
    sleep 0.8
  done
  echo "$L: $(grep -a '界面语言' "$PWD/.tmptest/langs/$L.log" | tail -1 | sed 's/.*piGui: //')"
done
echo "图在 $OUT"
