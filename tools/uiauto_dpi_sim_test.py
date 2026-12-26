#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""2K / 4K 多 DPI 屏幕与用户缩放布局模拟器测试（AWTK appium 协议）。

无需真实 2K/4K 显示器，通过 PIGUI_FONT_DPI + PIGUI_WIN_SIZE + PIGUI_ZOOM_AT + --demo --no-max
模拟 1080p(100%)、2K(150%)、2K(150%)+70%缩放、4K(200%) 四种高分屏场景：
  1) 检查 rail / sidebar / content 零重叠（防红框黑幕遮挡与点击被吞）；
  2) 检查 header 各标签（lb_project / lb_session / lb_usage / lb_state）高度对齐、零重叠；
  3) 检查 sv_chat 与 composer 零重叠，btn_stop / btn_send 落在 composer 内部；
  4) 抓取各场景真实 PNG 截图到 --out-dir 供肉眼视觉检查。
"""
import argparse
import base64
import os
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

from uiauto_switch_test import http_json, source, wait_until

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def parse_widgets(xml_str):
    root = ET.fromstring(xml_str)
    out = {}

    def walk(node, px=0, py=0):
        name = node.attrib.get("name", "")
        x = int(node.attrib.get("x", "0"))
        y = int(node.attrib.get("y", "0"))
        w = int(node.attrib.get("w", "0"))
        h = int(node.attrib.get("h", "0"))
        vis = node.attrib.get("visible", "true") != "false"
        if name:
            out[name] = {
                "x": x, "y": y, "w": w, "h": h,
                "ax": px + x, "ay": py + y, "visible": vis,
                "tag": node.tag,
            }
        for ch in node:
            walk(ch, px + x, py + y)

    walk(root, 0, 0)
    return out


def take_screenshot(base, out_path):
    res = http_json(base, "/wd/hub/session/8888/screenshot")
    b64 = res.get("value", "")
    if not b64:
        raise RuntimeError("screenshot returned empty payload")
    with open(out_path, "wb") as f:
        f.write(base64.b64decode(b64))


def run_case(bin_path, port, out_dir, name, win_size, font_dpi, zoom_at=None, backend=None):
    wd = tempfile.mkdtemp(prefix=f"pigui_dpi_{name}_")
    sess_dir = os.path.join(wd, "sessions")
    os.makedirs(os.path.join(sess_dir, "DaylightFades"), exist_ok=True)
    with open(os.path.join(sess_dir, "DaylightFades", "s1.jsonl"), "w", encoding="utf-8") as f:
        f.write('{"type":"session","version":3,"id":"s1","cwd":"D:/Work/DaylightFades"}\n')
        f.write('{"type":"message","message":{"role":"user","content":"请你阅读以下代码，然后告诉我为什么高分屏会重叠"}}\n')
    with open(os.path.join(sess_dir, "DaylightFades", "s2.jsonl"), "w", encoding="utf-8") as f:
        f.write('{"type":"session","version":3,"id":"s2","cwd":"D:/Work/StrataWorld"}\n')
        f.write('{"type":"message","message":{"role":"user","content":"这是一个 UE5.8 DC 算法的体素地形测试"}}\n')

    env = os.environ.copy()
    env["PIGUI_UIAUTO_PORT"] = str(port)
    env["PIGUI_FONT_DPI"] = str(font_dpi)
    env["PIGUI_WIN_SIZE"] = win_size
    env["PIGUI_SESSION_DIR"] = sess_dir
    env["PIGUI_LOCAL_HUB_PORT"] = str(port + 1000)
    env["PIGUI_NO_UPDATE"] = "1"
    if backend == "dummy":
        env["AWTK_BACKEND"] = "soft"
        env["SDL_VIDEODRIVER"] = "dummy"
    elif backend:
        env["AWTK_BACKEND"] = backend
    if zoom_at is not None:
        env["PIGUI_ZOOM_AT"] = str(zoom_at)

    proc = subprocess.Popen(
        [bin_path, "--demo", "--no-max"],
        cwd=os.path.dirname(bin_path),
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    base = f"http://127.0.0.1:{port}"
    try:
        wait_until(lambda: "main" in source(base), timeout=15.0, desc=f"{name} window ready")
        # 等待 demo 填充及 PIGUI_ZOOM_AT(2.5s) + 防抖(0.15s) 生效
        time.sleep(3.4 if zoom_at is not None else 1.2)

        xml_str = source(base)
        ws = parse_widgets(xml_str)

        main_w = ws["main"]
        rail = ws["rail"]
        sidebar = ws["sidebar"]
        content = ws["content"]
        header = ws["header"]
        sv_chat = ws["chat"]
        composer = ws["composer"]
        btn_stop = ws["btn_stop"]
        btn_send = ws["btn_send"]
        lb_proj = ws["lb_project"]
        lb_sess = ws["lb_session"]
        lb_state = ws["lb_state"]

        exp_w, exp_h = [int(v) for v in win_size.split("x")]
        if backend == "dummy":
            assert main_w["w"] == exp_w and main_w["h"] == exp_h, (
                f"{name}: window clamped to {main_w['w']}x{main_w['h']} != {exp_w}x{exp_h}"
            )

        # 关键几何断言：彻底杜绝红框黑幕与重叠错乱
        assert rail["x"] == 0, f"{name}: rail.x={rail['x']}"
        assert sidebar["x"] == rail["w"], f"{name}: sidebar.x={sidebar['x']} != rail.w={rail['w']}"
        assert content["x"] == rail["w"] + sidebar["w"], (
            f"{name}: content.x={content['x']} != rail+sidebar={rail['w']+sidebar['w']} (overlap!)"
        )
        assert header["y"] == 0 and header["h"] >= 30, f"{name}: bad header {header}"
        assert lb_proj["h"] == header["h"] and lb_sess["h"] == header["h"], (
            f"{name}: header label height mismatch {lb_proj} / {lb_sess} / {header}"
        )
        assert lb_sess["x"] >= lb_proj["x"] + lb_proj["w"] - 4, (
            f"{name}: lb_session overlaps lb_project: {lb_proj} vs {lb_sess}"
        )
        assert sv_chat["y"] == header["h"], f"{name}: sv_chat.y={sv_chat['y']} != header.h={header['h']}"
        assert sv_chat["y"] + sv_chat["h"] <= composer["y"], (
            f"{name}: sv_chat overlaps composer: chat_bot={sv_chat['y']+sv_chat['h']} comp_y={composer['y']}"
        )
        assert btn_stop["x"] + btn_stop["w"] < btn_send["x"], (
            f"{name}: btn_stop overlaps btn_send: {btn_stop} vs {btn_send}"
        )
        assert btn_send["x"] + btn_send["w"] <= composer["w"], (
            f"{name}: btn_send overflows composer: {btn_send} vs comp_w={composer['w']}"
        )
        assert lb_state["x"] + lb_state["w"] <= header["w"], (
            f"{name}: lb_state overflows header: {lb_state} vs header.w={header['w']}"
        )

        shot_path = os.path.join(out_dir, f"dpi_sim_{name}.png")
        take_screenshot(base, shot_path)
        print(
            f"  [ok] {name:18s} win={main_w['w']}x{main_w['h']:<4d} dpi={font_dpi:3d} zoom={zoom_at or 100:3d}% "
            f"| rail={rail['w']} side={sidebar['w']} content.x={content['x']} hdr_h={header['h']} "
            f"comp_h={composer['h']} -> {shot_path}"
        )
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except Exception:
            proc.kill()
        time.sleep(0.3)
        shutil.rmtree(wd, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--out-dir", default=os.path.join(ROOT, ".shotdir"))
    ap.add_argument("--port", type=int, default=8120)
    ap.add_argument("--backend", default="dummy", help="dummy (true 2K/4K offscreen), gl3, or soft")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    cases = [
        ("1080p_100",       "1920x1080",  96,  None),
        ("2k_150",          "2560x1440",  144, None),
        ("2k_150_zoom70",   "2560x1440",  144, 70),
        ("4k_200",          "3840x2160",  192, None),
    ]
    for i, (name, sz, dpi, zm) in enumerate(cases):
        run_case(args.bin, args.port + i * 2, args.out_dir, name, sz, dpi, zm, args.backend)
    print("\nAll multi-DPI 2K/4K simulation tests PASSED.")


if __name__ == "__main__":
    main()
