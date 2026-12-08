#!/usr/bin/env python3
"""从 TrueType Collection (.ttc) 里抽出一个字体另存为 .ttf。

AWTK 用 stb_truetype 载入字体，不认 .ttc（msyh.ttc / simsun.ttc 都是集合），
所以要把系统的微软雅黑抽成单个 ttf 再用。

用法: python tools/ttc2ttf.py C:/Windows/Fonts/msyh.ttc res/assets/default/raw/fonts/msyh.ttf [index]
"""
import struct
import sys


def extract(src, dst, index=0):
    data = open(src, "rb").read()
    if data[:4] == b"ttcf":
        num = struct.unpack(">I", data[8:12])[0]
        if index >= num:
            raise SystemExit("index %d 超出，集合里只有 %d 个字体" % (index, num))
        base = struct.unpack(">I", data[12 + 4 * index:16 + 4 * index])[0]
    else:
        base = 0

    sfnt = data[base:base + 12]
    num_tables = struct.unpack(">H", sfnt[4:6])[0]
    entries = []
    for i in range(num_tables):
        off = base + 12 + 16 * i
        tag, chksum, toff, tlen = struct.unpack(">4sIII", data[off:off + 16])
        entries.append((tag, chksum, toff, tlen))

    out = bytearray()
    out += sfnt
    head_size = 12 + 16 * num_tables
    pos = head_size
    for tag, chksum, toff, tlen in entries:
        out += struct.pack(">4sIII", tag, chksum, pos, tlen)
        pos += (tlen + 3) & ~3
    for tag, chksum, toff, tlen in entries:
        out += data[toff:toff + tlen]
        pad = ((tlen + 3) & ~3) - tlen
        out += b"\x00" * pad

    open(dst, "wb").write(bytes(out))
    print("ok: %s -> %s (%d tables, %d bytes)" % (src, dst, num_tables, len(out)))


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    idx = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    extract(sys.argv[1], sys.argv[2], idx)
