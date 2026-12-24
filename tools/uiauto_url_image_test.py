#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""工具结果带图片 URL 时界面保持响应的 UI 自动化测试（AWTK appium 协议 + fakepi_switch.js）。

覆盖回归：
  模型输出的工具结果里带 Markdown 图片链接（https://.../a.png、//host/a.png、UNC 路径）时，
  img_collect_from_text() 不能把 URL 当成本地路径去调 path_exists()；Windows 上 //host/...
  会被当 UNC 网络共享连接 SMB，主线程卡死在系统调用里，整个窗口“未响应”。

测试流程：
  1) 启动假 pi + piGui，确认自动化代理正常；
  2) 创建触发文件，让假 pi 发一轮 tool_execution_start / tool_execution_end（result 带图片 URL）
     并 agent_settled；
  3) 用短超时请求 /wd/hub/status 与 /source，断言界面在结果到达后仍能快速响应并渲染出工具行。
"""
import argparse
import json
import os
import shutil
import sys
import tempfile
import time
import urllib.request

from uiauto_switch_test import App, read_log, wait_until

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def fast_json(base, path, timeout=3.0):
    req = urllib.request.Request(base + path)
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8008)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1

    workdir = tempfile.mkdtemp(prefix="pigui_urlimg_")
    sessions_root = os.path.join(workdir, "sessions")
    project = os.path.join(workdir, "proj")
    os.makedirs(sessions_root, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    fake_log = os.path.join(workdir, "fakepi.log")
    trigger = os.path.join(workdir, "trigger")

    app = App(
        args,
        workdir,
        sessions_root,
        project,
        fake_log,
        extra_env={
            "FAKEPI_URL_IMAGE_RESULT": "1",
            "FAKEPI_URL_TRIGGER_FILE": trigger,
        },
    )
    fails = []

    def ok(m):
        print("  通过：" + m)

    def bad(m):
        fails.append(m)
        print("  失败：" + m)

    try:
        app.wait_ready()
        # 触发假 pi 发工具结果（结果里含 https/.png、协议相对 //host/.png、UNC 路径）
        with open(trigger, "w", encoding="utf-8") as f:
            f.write("go\n")
        wait_until(
            lambda: "url-image-result settled" in read_log(fake_log),
            8.0,
            0.2,
            "假 pi 发送带图片 URL 的工具结果",
        )

        # 给界面一点时间把事件排完；之后请求必须及时返回，卡住就说明主线程被阻塞
        time.sleep(0.5)
        src = None
        hung = False
        last_err = ""
        for _ in range(12):
            try:
                st = fast_json(app.base, "/wd/hub/status", timeout=5.0)
                src = fast_json(app.base, "/wd/hub/session/8888/source", timeout=5.0)["value"]
                if st.get("value", {}).get("status", 0) != 0:
                    raise AssertionError("status 返回异常：%r" % (st,))
                if "row_tool" in src or "code_view" in src:
                    break
            except Exception as e:
                hung = True
                last_err = str(e)
                break
            time.sleep(0.25)

        if hung:
            bad("收到带图片 URL 的工具结果后界面无响应：%s" % last_err)
        elif not src:
            bad("收到工具结果后拿不到界面树（%s）" % last_err)
        elif "row_tool" not in src and "code_view" not in src:
            bad("界面仍响应，但没有渲染出工具行（界面树长度 %d）" % len(src))
        else:
            ok("工具结果含 https://...png / //host/...png / UNC 路径后界面仍正常响应并渲染工具行")
    except AssertionError as e:
        bad(str(e))
    except Exception as e:
        bad("异常：%s" % (e,))
    finally:
        app.close()
        shutil.rmtree(workdir, ignore_errors=True)

    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
