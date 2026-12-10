#!/bin/sh
# 把启动日志里的崩溃现场变成源码行。
#   用法：tools/resolve.sh pigui.log
# 日志里那种 "awtk.dll + 0x5862F0"（模块 + 偏移）会被逐条解析：
#   有调试信息（pigui.exe 发布版也带 -g）-> addr2line 给出 函数 + 文件:行；
#   没有（比如 AWTK 的 awtk.dll）-> 退到最近的符号名（nm），也够定大方向。
# 注意：PE 的调试信息按"映像基址 + 偏移"寻址，所以脚本会把 Image Base 加上再查。
set -u
NM=${NM:-/d/w64devkit/bin/nm.exe}
A2L=${A2L:-/d/w64devkit/bin/addr2line.exe}
OBJ=${OBJ:-/d/w64devkit/bin/objdump.exe}
log=${1:-}
if [ -z "$log" ] || [ ! -f "$log" ]; then
  echo "用法：tools/resolve.sh <日志文件>（日志一般在 exe 旁边，叫 pigui.log）"
  exit 1
fi

find_mod() {
  for d in build_ft dist/*/ third_party/awtk/build_ft .; do
    if [ -f "$d/$1" ]; then echo "$d/$1"; return 0; fi
  done
  return 1
}

nearest() { # $1=带调试信息的文件 $2=映像基址 $3=偏移
  "$NM" "$1" 2>/dev/null | grep -E '^[0-9a-fA-F]+ [TtWwDdBbRrGgSsVv] ' | awk -v want="$2" -v off="$3" '
    function hx(s,  i, c, v) {
      v = 0; s = tolower(s);
      for (i = 1; i <= length(s); i++) {
        c = substr(s, i, 1);
        v = v * 16 + (index("0123456789abcdef", c) - 1);
      }
      return v
    }
    BEGIN { w = hx(want) + hx(off); best = -1 }
    { v = hx($1); if (v <= w && v > best) { best = v; name = $3 } }
    END {
      if (name != "" && best >= 0) printf "最近符号 %s（离它还有 0x%X）", name, w - best;
      else printf "(这个文件没有符号表)";
    }'
}

tr -d '\r' < "$log" | grep -o '[A-Za-z0-9_.-]*\.\(exe\|dll\)[ ]*+[ ]*0x[0-9A-Fa-f]*' |
  sed -e 's/[ ]*+[ ]*/ + /' | sort -u |
  while read -r line; do
    mod=${line% + *}
    off=${line##* + }
    off=${off#0x}
    f=$(find_mod "$mod")
    if [ -z "$f" ]; then
      echo "$mod + $off  ->  本地找不到 $mod（系统 dll 就忽略；自己的一定要放对版本）"
      continue
    fi
    ib=$("$OBJ" -p "$f" 2>/dev/null | awk '/[Ii]mage[Bb]ase/{print $2; exit}')
    [ -z "$ib" ] && ib=0
    out=$("$A2L" -f -C -i -e "$f" 0x$(printf '%x' $((0x$ib + 0x$off))) 2>/dev/null | tr '\n' ' ')
    case "$out" in
      *'??:0'*) out="$out | $(nearest "$f" "$ib" "$off")" ;;
    esac
    echo "$mod + $off  ->  $out   [$f]"
  done
