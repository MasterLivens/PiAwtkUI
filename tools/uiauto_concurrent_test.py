#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""多会话并发压力 UI 自动化测试（AWTK appium 协议 + tools/fakepi_switch.js）。

场景：
  1) 前台在跑时依次打开 3 个会话 → 形成多个并行的 pi 进程；
  2) 每个带 --session 的假 pi 都在真实“工作轮次”里：持续发 agent_start / message_start、
     thinking/text 流式更新、message_end、tool_execution_start/update/end（工具调用）；
  3) 三路同时工作时反复抓界面树，断言当前会话在持续产出实时文本、其他会话的标题/历史/工作
     文本不会串进来，且界面请求不超时；通过假 pi 日志确认其他会话工作步数在增长；
  4) 压力期间切到后台 Alpha 再切回 Gamma，验证被切到的会话也在继续产出新的实时工作内容。

注意：只验证 piGui 单实例多会话的界面隔离与响应性；真实模型/CPU 压力不在 CI 里测。
"""
import argparse
import json
import os
import re
import shutil
import sys
import tempfile
import time
import urllib.request

from uiauto_switch_test import (
    App,
    current_rows,
    find_row_center,
    header_session,
    read_log,
    seed_session,
    tap,
    wait_until,
)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def fast_json(base, path, method="GET", body=None, timeout=8.0):
    data = json.dumps(body, ensure_ascii=False).encode("utf-8") if body is not None else None
    last_err = None
    for attempt in range(2):
        try:
            req = urllib.request.Request(
                base + path,
                data=data,
                method=method,
                headers={"Content-Type": "application/json"},
            )
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return json.loads(r.read().decode("utf-8"))
        except Exception as e:
            last_err = e
            msg = str(e).lower()
            # 超时说明界面可能卡住/挂了，不能重试掩盖；连接被重置只重试一次
            if "timed out" in msg or "timeout" in msg or attempt == 1:
                raise
            time.sleep(0.15)
    raise last_err


def fast_source(base):
    return fast_json(base, "/wd/hub/session/8888/source", timeout=8.0)["value"]


def fast_tap(base, xy):
    fast_json(
        base,
        "/wd/hub/session/8888/touch/perform",
        method="POST",
        body={"actions": [{"action": "tap", "options": {"x": int(xy[0]), "y": int(xy[1])}}]},
        timeout=8.0,
    )


def work_text(fname):
    """假 pi 每次工作步流式输出的业务文本前缀（assistant text，会显示在聊天区）。"""
    return "WORK-TEXT-%s-" % fname


def max_step(log_text, fname):
    vals = [
        int(m.group(1))
        for m in re.finditer(
            r"stress step session=" + re.escape(fname) + r" step=(\d+)", log_text
        )
    ]
    return vals[-1] if vals else 0


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8009)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1

    workdir = tempfile.mkdtemp(prefix="pigui_concurrent_")
    sessions_root = os.path.join(workdir, "sessions")
    project = os.path.join(workdir, "proj")
    os.makedirs(sessions_root, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    fake_log = os.path.join(workdir, "fakepi.log")

    specs = [
        ("Stress Alpha", "2026-01-01T00-00-01-000Z_stress_alpha.jsonl",
         "2026-01-01T00:00:01.000Z"),
        ("Stress Beta", "2026-01-01T00-00-02-000Z_stress_beta.jsonl",
         "2026-01-01T00:00:02.000Z"),
        ("Stress Gamma", "2026-01-01T00-00-03-000Z_stress_gamma.jsonl",
         "2026-01-01T00:00:03.000Z"),
    ]
    for title, fname, ts in specs:
        seed_session(sessions_root, project, fname, fname.split("_")[-1].split(".")[0], title, ts)

    # busy=True：每个会话的假 pi 都报 isStreaming=true，切到别的会话时会另起绑定进程，
    # 从而形成真正的多进程并发，而不是复用同一个空闲进程。
    app = App(
        args,
        workdir,
        sessions_root,
        project,
        fake_log,
        busy=True,
        extra_env={"FAKEPI_STRESS_EVENTS": "1"},
    )
    fails = []

    def ok(m):
        print("  通过：" + m)

    def bad(m):
        fails.append(m)
        print("  失败：" + m)

    def switch_to(title, fname):
        xy, _ = wait_until(
            lambda: find_row_center(fast_source(app.base), title),
            8.0,
            0.2,
            title + " 行",
        )
        fast_tap(app.base, xy)

        def ready():
            src = fast_source(app.base)
            if title not in header_session(src):
                return None
            if title not in current_rows(src):
                return None
            if fname not in src:
                return None
            return src

        return wait_until(ready, 10.0, 0.2, "切到 " + title + " 并加载历史")

    try:
        app.wait_ready()
        # 依次打开 3 个会话：Alpha 先成为前台，随后被 Beta 挤到后台，再开 Gamma。
        # 初始进程（无会话）也会留在后台，所以最终有多个 pi 进程同时运行。
        switch_to("Stress Alpha", specs[0][1])
        switch_to("Stress Beta", specs[1][1])
        src = switch_to("Stress Gamma", specs[2][1])
        if "Stress Gamma" not in current_rows(src) or specs[2][1] not in src:
            raise AssertionError("初始切换到 Gamma 后内容不对")

        fnames = [sp[1] for sp in specs]

        # 等三个带 --session 的假 pi 都进入真实工作轮次（每 500ms 一个步骤：思考/文本/工具调用）
        def all_stress_started():
            txt = read_log(fake_log)
            if not all(("stress start session=" + fn) in txt for fn in fnames):
                return None
            if not all(("stress step session=" + fn) in txt for fn in fnames):
                return None
            return txt

        stress_log = wait_until(all_stress_started, 10.0, 0.25, "三路并发工作轮次启动")
        if len([ln for ln in stress_log.splitlines() if ln.startswith("start ")]) < 4:
            raise AssertionError("应存在多个并行 pi 进程：\n" + stress_log)
        # 前台 Gamma 必须真的在把流式/工具事件显示出来（不是只有 isStreaming 状态位）
        wait_until(
            lambda: work_text(specs[2][1]) in fast_source(app.base),
            8.0,
            0.15,
            "Gamma 实时工作输出",
        )
        ok("3 个会话进程同时处于真实工作轮次（thinking/text 流式 + 工具调用）")

        # 压力期间反复抓界面树：当前会话持续有新工作输出、其他会话内容不串进来、请求不超时
        before_counts = {fn: max_step(read_log(fake_log), fn) for fn in fnames}
        max_ms = 0.0
        for i in range(12):
            t0 = time.time()
            src = fast_source(app.base)
            ms = (time.time() - t0) * 1000.0
            if ms > max_ms:
                max_ms = ms
            rows = current_rows(src)
            hdr = header_session(src)
            if "Stress Gamma" not in rows or "Stress Gamma" not in hdr:
                raise AssertionError("工作期间当前会话不再是 Gamma：rows=%r header=%r" % (rows, hdr))
            if specs[2][1] not in src or work_text(specs[2][1]) not in src:
                raise AssertionError("工作期间 Gamma 历史/实时输出丢失")
            for other in (specs[0][1], specs[1][1]):
                if other in src:
                    raise AssertionError("并发串台：Gamma 界面出现了 %s" % other)
            time.sleep(0.15)
        if max_ms > 7000:
            raise AssertionError("并发工作期间界面响应过慢：%.0fms" % max_ms)
        after_counts = {fn: max_step(read_log(fake_log), fn) for fn in fnames}
        for fn in fnames:
            if after_counts[fn] <= before_counts[fn]:
                raise AssertionError(
                    "会话 %s 在观察窗口内没有继续工作：step %d -> %d"
                    % (fn, before_counts[fn], after_counts[fn])
                )
        ok(
            "三路并发工作期间界面保持响应（最大界面树请求 %.0fms）、内容不串台，"
            "三路工作步数都在增长" % max_ms
        )

        # 切到后台 Alpha：它必须正在工作（接回后很快看到 Alpha 自己的新实时输出），
        # 同时 Beta/Gamma 仍在后台继续产出工作步骤。
        switch_to("Stress Alpha", specs[0][1])
        wait_until(
            lambda: work_text(specs[0][1]) in fast_source(app.base),
            8.0,
            0.15,
            "Alpha 切回后的实时工作输出",
        )
        src = fast_source(app.base)
        if specs[0][1] not in src or specs[1][1] in src or specs[2][1] in src:
            raise AssertionError("切到 Alpha 后聊天内容串台")
        bg_before = {fn: max_step(read_log(fake_log), fn) for fn in (specs[1][1], specs[2][1])}
        wait_until(
            lambda: all(
                max_step(read_log(fake_log), fn) > bg_before[fn]
                for fn in (specs[1][1], specs[2][1])
            ),
            5.0,
            0.2,
            "Beta/Gamma 在后台继续工作",
        )
        ok("压力期间从 Gamma 切到后台 Alpha：Alpha 有实时工作输出，Beta/Gamma 仍在后台工作")

        switch_to("Stress Gamma", specs[2][1])
        wait_until(
            lambda: work_text(specs[2][1]) in fast_source(app.base),
            8.0,
            0.15,
            "Gamma 切回后的实时工作输出",
        )
        src = fast_source(app.base)
        if specs[2][1] not in src or specs[0][1] in src or specs[1][1] in src:
            raise AssertionError("切回 Gamma 后聊天内容串台")
        ok("压力期间再切回 Gamma：仍在持续产出实时工作内容，历史不串台")

        # 最后确认自动化代理与进程还活着，且三路工作步骤计数继续增长
        st = fast_json(app.base, "/wd/hub/status", timeout=8.0)
        if st.get("value", {}).get("status", 0) != 0:
            raise AssertionError("status 异常：%r" % (st,))
        if app.proc.poll() is not None:
            raise AssertionError("piGui 进程已退出")
        c1 = sum(max_step(read_log(fake_log), fn) for fn in fnames)
        time.sleep(0.8)
        c2 = sum(max_step(read_log(fake_log), fn) for fn in fnames)
        if c2 <= c1:
            raise AssertionError("三路并发工作已停止输出：steps %d -> %d" % (c1, c2))
        ok("全部并发流程结束：界面、进程与三路真实工作事件均正常")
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
