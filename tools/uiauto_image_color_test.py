#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""聊天里的图片显示颜色 UI 自动化测试（AWTK appium 协议 + tools/fakepi_switch.js）。

覆盖：
  1) 用带 alpha 通道的 RGBA PNG（红/绿/蓝三竖条）在聊天里显示缩略图；
  2) 抓窗口截图，检查红色条在左、绿色居中、蓝色在右；
  3) 防止 GPU 后端把 BGRA8888 图直接当 RGBA 上传导致红蓝通道互换（蓝色文件夹变橙黄）。

只用 Python 标准库写/读 PNG，所以 Linux Xvfb / macOS / Windows CI 都能直接跑，不依赖 Pillow。
"""
import argparse
import base64
import os
import shutil
import struct
import sys
import tempfile
import time
import zlib

from uiauto_switch_test import App, find_row_center, http_json, source, tap, wait_until

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def make_test_png(path, w=150, h=100):
    """写一张 RGBA PNG：左红、中绿、右蓝，alpha=255。必须保留 alpha 通道（color type 6），
    这样 AWTK 在 WITH_BITMAP_BGRA 下走 BGRA8888 路径，才能复现红蓝互换。"""
    rows = bytearray()
    for _y in range(h):
        rows.append(0)  # filter: None
        for x in range(w):
            if x < w // 3:
                rows += bytes((255, 0, 0, 255))
            elif x < 2 * w // 3:
                rows += bytes((0, 255, 0, 255))
            else:
                rows += bytes((0, 0, 255, 255))

    def chunk(kind, data):
        return (
            struct.pack(">I", len(data))
            + kind
            + data
            + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)
        )

    png = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(bytes(rows), 6))
        + chunk(b"IEND", b"")
    )
    with open(path, "wb") as f:
        f.write(png)


def decode_png(data):
    """最小 PNG 解码器：只支持 8bit RGB/RGBA、非隔行（AWTK 截图就是这两种）。"""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("不是 PNG")
    off = 8
    w = h = bit_depth = color_type = interlace = 0
    idat = []
    while off + 8 <= len(data):
        ln = struct.unpack(">I", data[off:off + 4])[0]
        kind = data[off + 4:off + 8]
        payload = data[off + 8:off + 8 + ln]
        off += 12 + ln
        if kind == b"IHDR":
            w, h, bit_depth, color_type, _comp, _flt, interlace = struct.unpack(
                ">IIBBBBB", payload
            )
        elif kind == b"IDAT":
            idat.append(payload)
        elif kind == b"IEND":
            break
    if bit_depth != 8 or color_type not in (2, 6) or interlace != 0:
        raise ValueError("不支持的 PNG 格式 depth=%r type=%r interlace=%r" %
                         (bit_depth, color_type, interlace))
    ch = 3 if color_type == 2 else 4
    raw = zlib.decompress(b"".join(idat))
    stride = w * ch
    rows = []
    prev = bytearray(stride)
    pos = 0
    for _y in range(h):
        ft = raw[pos]
        pos += 1
        cur = bytearray(raw[pos:pos + stride])
        pos += stride
        if ft == 1:
            for i in range(ch, stride):
                cur[i] = (cur[i] + cur[i - ch]) & 255
        elif ft == 2:
            for i in range(stride):
                cur[i] = (cur[i] + prev[i]) & 255
        elif ft == 3:
            for i in range(stride):
                a = cur[i - ch] if i >= ch else 0
                cur[i] = (cur[i] + ((a + prev[i]) >> 1)) & 255
        elif ft == 4:
            for i in range(stride):
                a = cur[i - ch] if i >= ch else 0
                b = prev[i]
                c = prev[i - ch] if i >= ch else 0
                p = a + b - c
                pa = abs(p - a)
                pb = abs(p - b)
                pc = abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (cur[i] + pr) & 255
        elif ft != 0:
            raise ValueError("未知 PNG filter %r" % (ft,))
        rows.append(bytes(cur))
        prev = cur
    return w, h, ch, rows


def screenshot_rgb(base):
    v = http_json(base, "/wd/hub/session/8888/screenshot")["value"]
    if isinstance(v, str) and v.startswith("data:"):
        v = v.split(",", 1)[1]
    return decode_png(base64.b64decode(v))


def color_metrics(w, h, ch, rows):
    """统计聊天区域（排除左侧栏）里纯红/绿/蓝像素的数量和平均 x 坐标。"""
    counts = {"r": 0, "g": 0, "b": 0}
    sx = {"r": 0, "g": 0, "b": 0}
    x_start = int(w * 0.25)
    x_step = max(1, w // 700)
    y_step = max(1, h // 500)
    for y in range(0, h, y_step):
        row = rows[y]
        for x in range(x_start, w, x_step):
            o = x * ch
            r = row[o]
            g = row[o + 1]
            b = row[o + 2]
            if r > 180 and g < 80 and b < 80:
                counts["r"] += 1
                sx["r"] += x
            elif g > 180 and r < 80 and b < 80:
                counts["g"] += 1
                sx["g"] += x
            elif b > 180 and r < 80 and g < 80:
                counts["b"] += 1
                sx["b"] += x
    avg = {}
    for k in counts:
        avg[k] = (float(sx[k]) / counts[k]) if counts[k] else None
    return counts, avg


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8005)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1

    workdir = tempfile.mkdtemp(prefix="pigui_imgcolor_")
    sessions_root = os.path.join(workdir, "sessions")
    project = os.path.join(workdir, "proj")
    os.makedirs(sessions_root, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    fake_log = os.path.join(workdir, "fakepi.log")
    img_path = os.path.join(workdir, "color_rgb.png")
    make_test_png(img_path)

    # 种一个会话，让点击/切换链路也走真实路径（fake pi 回包含图片的助手消息）
    from uiauto_switch_test import seed_session
    seed_session(sessions_root, project, "2026-01-01T00-00-03-000Z_img.jsonl",
                 "img", "image color test", "2026-01-01T00:00:03.000Z")

    app = App(args, workdir, sessions_root, project, fake_log,
              extra_env={"FAKEPI_IMAGE_PATH": img_path})
    fails = []

    def ok(m):
        print("  通过：" + m)

    def bad(m):
        fails.append(m)
        print("  失败：" + m)

    try:
        app.wait_ready()
        row_xy, _ = wait_until(
            lambda: find_row_center(source(app.base), "image color test"),
            10.0, 0.3, "会话行")
        tap(app.base, row_xy)

        def grab():
            w, h, ch, rows = screenshot_rgb(app.base)
            counts, avg = color_metrics(w, h, ch, rows)
            if min(counts.values()) >= 20:
                return w, h, counts, avg
            return None

        w, h, counts, avg = wait_until(grab, 10.0, 0.4, "聊天里出现红/绿/蓝图片")
        print("  截图 %dx%d，颜色像素=%r，平均x=%r" % (w, h, counts, avg))
        if avg["r"] is not None and avg["g"] is not None and avg["b"] is not None and \
                avg["r"] < avg["g"] < avg["b"]:
            ok("聊天缩略图颜色顺序正确：红在左、绿居中、蓝在右（没有红蓝通道互换）")
        else:
            bad("缩略图颜色顺序错误（疑似 BGRA/RGBA 通道互换）：平均x=%r" % (avg,))
    except AssertionError as e:
        bad(str(e))
    except Exception as e:
        bad("异常：%s" % (e,))
    finally:
        app.close()
        shutil.rmtree(workdir, ignore_errors=True)

    if fails:
        print("\n结论：%d 项失败：%s" % (len(fails), "；".join(fails)))
        return 1
    print("\n结论：图片显示颜色 UI 自动化测试通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
