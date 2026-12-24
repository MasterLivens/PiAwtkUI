#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""排队消息跨会话隔离的 UI 自动化测试（AWTK appium 协议 + tools/fakepi_switch.js）。

回归：
  会话 A 正在跑时发消息 -> pi 返回 disposition=queued，输入框上方出现排队条；
  此时切到会话 B，排队条和“1 queued”状态绝不能跟到 B，更不能在 B 上点 ↑/插队把
  A 的排队消息发给 B；切回 A 后排队条应恢复，点 ↑ 只向 A 发 clear_queue + steer。

流程：
  1) 打开 Alpha（busy 假 pi），输入消息发出去，假 pi 回 queued + queue_update；
  2) 切到 Beta：排队条/按钮隐藏，头部不再显示 queued；点击旧 ↑ 坐标不应产生任何
     clear_queue/steer 请求；
  3) 切回 Alpha：排队条恢复，点 ↑ 后假 pi 日志里只有 Alpha 收到 clear_queue 和 steer。
"""
import argparse
import os
import shutil
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

from uiauto_mention_test import KEY_RETURN, clear_input, node_center, type_text
from uiauto_switch_test import (
    App,
    current_rows,
    find_row_center,
    header_session,
    read_log,
    seed_session,
    source,
    tap,
    wait_until,
)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def node_visible(xml_text, name):
    root = ET.fromstring(xml_text)
    for e in root.iter():
        if e.attrib.get("name") == name:
            return e.attrib.get("visible", "true") != "false"
    return False


def node_text(xml_text, name):
    root = ET.fromstring(xml_text)
    for e in root.iter():
        if e.attrib.get("name") == name:
            return e.attrib.get("text", "")
    return ""


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8010)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1

    workdir = tempfile.mkdtemp(prefix="pigui_queue_")
    sessions_root = os.path.join(workdir, "sessions")
    project = os.path.join(workdir, "proj")
    os.makedirs(sessions_root, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    fake_log = os.path.join(workdir, "fakepi.log")

    seed_session(sessions_root, project, "2026-01-01T00-00-01-000Z_alpha.jsonl",
                 "alpha", "Alpha", "2026-01-01T00:00:01.000Z")
    seed_session(sessions_root, project, "2026-01-01T00-00-02-000Z_beta.jsonl",
                 "beta", "Beta", "2026-01-01T00:00:02.000Z")

    app = App(
        args,
        workdir,
        sessions_root,
        project,
        fake_log,
        busy=True,
        extra_env={"FAKEPI_QUEUE_TEST": "1", "PIGUI_LANG": "en"},
    )
    fails = []

    def ok(m):
        print("  通过：" + m)

    def bad(m):
        fails.append(m)
        print("  失败：" + m)

    def open_session(title):
        xy, _ = wait_until(
            lambda: find_row_center(source(app.base), title), 8.0, 0.2, title + " 行"
        )
        tap(app.base, xy)
        return wait_until(
            lambda: source(app.base)
            if title in header_session(source(app.base)) and title in current_rows(source(app.base))
            else None,
            8.0,
            0.2,
            "切到 " + title,
        )

    try:
        app.wait_ready()
        open_session("Alpha")

        # 发一条消息：busy 假 pi 回 queued + queue_update，排队条应出现
        xy = wait_until(lambda: node_center(source(app.base), "input"), 5.0, 0.2, "输入框")
        tap(app.base, xy)
        time.sleep(0.2)
        clear_input(app.base)
        type_text(app.base, "alpha queued msg")
        type_text(app.base, KEY_RETURN)
        wait_until(
            lambda: "queued session=2026-01-01T00-00-01-000Z_alpha.jsonl msg=alpha queued msg"
            in read_log(fake_log),
            6.0,
            0.2,
            "Alpha 收到 queued",
        )
        wait_until(
            lambda: node_visible(source(app.base), "btn_queue_steer"),
            5.0,
            0.2,
            "Alpha 排队条出现",
        )
        src = source(app.base)
        if "alpha queued msg" not in node_text(src, "lb_queued"):
            raise AssertionError("Alpha 排队条没有显示排队消息：%r" % node_text(src, "lb_queued"))
        if "1 queued" not in node_text(src, "lb_mode"):
            raise AssertionError("Alpha 头部没有显示 1 queued：%r" % node_text(src, "lb_mode"))
        alpha_btn_xy = node_center(src, "btn_queue_steer")
        ok("Alpha 排队条 + 头部 1 queued 显示正常")

        # 切到 Beta：排队条必须隐藏、头部不能带 queued，旧 ↑ 坐标点下去不能发到 Beta
        src = open_session("Beta")
        if node_visible(src, "lb_queued") or node_visible(src, "btn_queue_steer"):
            raise AssertionError("切到 Beta 后 Alpha 的排队条仍然可见")
        if "queued" in node_text(src, "lb_mode").lower():
            raise AssertionError("切到 Beta 后头部仍显示 queued：%r" % node_text(src, "lb_mode"))
        before = read_log(fake_log)
        if alpha_btn_xy is not None:
            tap(app.base, alpha_btn_xy)
            time.sleep(0.5)
        after = read_log(fake_log)
        new_lines = after[len(before):]
        if "session=2026-01-01T00-00-02-000Z_beta.jsonl" in new_lines and (
            "steer " in new_lines or "clear_queue " in new_lines
        ):
            raise AssertionError("切到 Beta 后点排队 ↑ 把操作发给了 Beta：\n" + new_lines)
        if "steer " in new_lines or "clear_queue " in new_lines:
            raise AssertionError("Beta 界面不应触发 Alpha 的排队操作：\n" + new_lines)
        ok("切到 Beta 后排队条隐藏、头部无 queued、旧 ↑ 坐标不会发到 Beta")

        # 切回 Alpha：排队条恢复，点 ↑ 只向 Alpha clear_queue + steer
        src = open_session("Alpha")
        if not node_visible(src, "lb_queued") or not node_visible(src, "btn_queue_steer"):
            raise AssertionError("切回 Alpha 后排队条没有恢复")
        if "1 queued" not in node_text(src, "lb_mode"):
            raise AssertionError("切回 Alpha 后头部没有恢复 1 queued")
        btn_xy = node_center(src, "btn_queue_steer")
        if btn_xy is None:
            raise AssertionError("切回 Alpha 后找不到排队 ↑ 按钮")
        tap(app.base, btn_xy)
        log_text = wait_until(
            lambda: read_log(fake_log)
            if "started session=2026-01-01T00-00-01-000Z_alpha.jsonl msg=alpha queued msg"
            in read_log(fake_log)
            else None,
            8.0,
            0.2,
            "Alpha 中断后开始跑排队消息",
        )
        if "clear_queue session=2026-01-01T00-00-01-000Z_alpha.jsonl" not in log_text:
            raise AssertionError("Alpha 插队前没有向 Alpha 发 clear_queue")
        if "abort session=2026-01-01T00-00-01-000Z_alpha.jsonl" not in log_text:
            raise AssertionError("Alpha 插队没有先 abort 当前任务：\n" + log_text)
        lines = [ln for ln in log_text.splitlines() if "2026-01-01T00-00-01-000Z_alpha.jsonl" in ln]
        i_clear = next((i for i, ln in enumerate(lines) if ln.startswith("clear_queue ")), -1)
        i_abort = next((i for i, ln in enumerate(lines) if ln.startswith("abort ")), -1)
        i_start = next((i for i, ln in enumerate(lines) if ln.startswith("started ")), -1)
        if not (0 <= i_clear < i_abort < i_start):
            raise AssertionError("插队顺序应为 clear_queue -> abort -> 发送排队消息：\n" + log_text)
        if "steer session=2026-01-01T00-00-01-000Z_alpha.jsonl" in log_text:
            raise AssertionError("插队不应再发 streamingBehavior=steer")
        if "session=2026-01-01T00-00-02-000Z_beta.jsonl" in log_text and (
            "abort " in log_text or "clear_queue " in log_text or "started " in log_text
        ):
            raise AssertionError("Alpha 的排队/插队操作被发到了 Beta：\n" + log_text)
        ok("切回 Alpha 后点 ↑：先 clear_queue + abort 中断当前任务，再把排队消息作为新 prompt 发到 Alpha")

        # 排队过程中点底部「Stop」：排队条和 ↑ 也应当立刻消失
        xy = node_center(source(app.base), "input")
        if xy is None:
            raise AssertionError("找不到输入框")
        tap(app.base, xy)
        time.sleep(0.2)
        clear_input(app.base)
        type_text(app.base, "queued then stop")
        type_text(app.base, KEY_RETURN)
        wait_until(
            lambda: "queued session=2026-01-01T00-00-01-000Z_alpha.jsonl msg=queued then stop"
            in read_log(fake_log),
            6.0,
            0.2,
            "Alpha 再次收到 queued",
        )
        wait_until(
            lambda: node_visible(source(app.base), "btn_queue_steer"),
            5.0,
            0.2,
            "排队条再次出现",
        )
        stop_xy = wait_until(
            lambda: node_center(source(app.base), "btn_stop"), 5.0, 0.2, "Stop 按钮"
        )
        tap(app.base, stop_xy)
        wait_until(
            lambda: not node_visible(source(app.base), "btn_queue_steer")
            and not node_visible(source(app.base), "lb_queued"),
            5.0,
            0.2,
            "停止后排队条/↑ 消失",
        )
        src = source(app.base)
        if "queued" in node_text(src, "lb_mode").lower():
            raise AssertionError("停止后头部仍显示 queued：%r" % node_text(src, "lb_mode"))
        ok("排队过程中按 Stop：排队条、↑ 按钮和头部 queued 状态立即清除")
    except AssertionError as e:
        bad(str(e))
    except Exception as e:
        bad("异常：%s" % (e,))
    finally:
        app.close()
        if fails:
            print("  现场保留：%s" % workdir)
        else:
            shutil.rmtree(workdir, ignore_errors=True)

    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
