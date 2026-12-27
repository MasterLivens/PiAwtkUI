#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""会话切换的 UI 自动化测试（AWTK appium 协议 + tools/fakepi_switch.js）。

覆盖场景：
  1) 同项目空闲前台：点不同会话行走 switch_session，头部/侧栏当前行跟着变，不新起进程；
  2) switch_session 失败：界面按 pi 真实状态回滚，不会卡在目标会话上，再点一次能成功；
  3) 前台在跑（isStreaming=true）：点别的会话会另起进程并带 --session 绑定目标；
     再点回已经在后台跑的会话 → 接回原进程（进程数不再增加）。

跑法（先按 tools/build_linux.sh 最后一段编出 build_uiauto）：
    python3 tools/uiauto_switch_test.py
Windows 下如果 build_uiauto/pigui.exe 继承了工作目录的低完整性标签（进程写不了
%USERPROFILE%\\.pi 和 Temp），可把 exe+dll+res 复制到正常权限目录再用 --bin 指过去。
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def http_json(base, path, method="GET", body=None, tries=5):
    data = json.dumps(body, ensure_ascii=False).encode("utf-8") if body is not None else None
    last = ""
    for _ in range(tries):
        try:
            req = urllib.request.Request(
                base + path,
                data=data,
                method=method,
                headers={"Content-Type": "application/json"},
            )
            with urllib.request.urlopen(req, timeout=15) as r:
                return json.loads(r.read().decode("utf-8"))
        except Exception as e:
            last = str(e)
            time.sleep(0.3)
    raise RuntimeError("自动化代理没回可用 JSON：%s %s -> %s" % (method, path, last))


def source(base):
    return http_json(base, "/wd/hub/session/8888/source")["value"]


def tap(base, xy):
    return http_json(
        base,
        "/wd/hub/session/8888/touch/perform",
        "POST",
        {"actions": [{"action": "tap", "options": {"x": int(xy[0]), "y": int(xy[1])}}]},
    )


def walk(e, ox, oy, fn):
    a = e.attrib
    x = ox + int(a.get("x") or 0)
    y = oy + int(a.get("y") or 0)
    fn(e, x, y)
    for ch in e:
        walk(ch, x, y, fn)


def find_row_center(xml_text, title_substr):
    root = ET.fromstring(xml_text)
    found = []

    def fn(e, x, y):
        if e.attrib.get("name") != "srow":
            return
        title = ""
        for c in e.iter():
            if c.attrib.get("name") == "title":
                title = c.attrib.get("text", "")
                break
        if title_substr not in title:
            return
        rw = int(e.attrib.get("w") or 0)
        rh = int(e.attrib.get("h") or 0)
        found.append(((x + rw // 2, y + rh // 2), title))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def current_rows(xml_text):
    root = ET.fromstring(xml_text)
    out = []

    def fn(e, x, y):
        if e.attrib.get("name") != "srow":
            return
        title = ""
        # carbon-slate 主题起当前行不再单独建 curmark 控件，改由行样式 *_active 表示
        is_cur = "active" in (e.attrib.get("style") or "")
        for c in e.iter():
            if c.attrib.get("name") == "title":
                title = c.attrib.get("text", "")
            elif c.attrib.get("name") == "curmark":
                is_cur = True
        if is_cur:
            out.append(title)

    walk(root, 0, 0, fn)
    return out


def header_session(xml_text):
    root = ET.fromstring(xml_text)
    for e in root.iter():
        if e.attrib.get("name") == "lb_session":
            return e.attrib.get("text", "")
    return ""


def wait_until(fn, timeout=8.0, interval=0.25, desc=""):
    end = time.time() + timeout
    last = None
    while time.time() < end:
        last = fn()
        if last:
            return last
        time.sleep(interval)
    raise AssertionError("等待超时：%s（最后=%r）" % (desc, last))


def session_folder_name(project):
    key = (
        project.replace("\\", "/")
        .replace(":", "-")
        .replace("/", "-")
        .strip("-")
        .replace(".", "-")
    )
    return "--%s--" % key


def seed_session(sessions_root, project, filename, session_id, title, ts):
    folder = os.path.join(sessions_root, session_folder_name(project))
    os.makedirs(folder, exist_ok=True)
    p = os.path.join(folder, filename)
    lines = [
        {
            "type": "session",
            "version": 3,
            "id": session_id,
            "timestamp": ts,
            "cwd": project,
        },
        {
            "type": "message",
            "id": "m-" + session_id,
            "parentId": None,
            "timestamp": ts,
            "message": {
                "role": "user",
                "content": [{"type": "text", "text": title}],
            },
        },
    ]
    with open(p, "w", encoding="utf-8") as f:
        for rec in lines:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")
    return p


def read_log(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def starts(log_text):
    return [ln for ln in log_text.splitlines() if ln.startswith("start ")]


class App:
    def __init__(self, args, workdir, sessions_root, project, fake_log,
                 fail_substr=None, busy=False, extra_env=None):
        self.base = "http://127.0.0.1:%d" % args.port
        self.log_path = os.path.join(workdir, "pigui.log")
        env = dict(os.environ)
        env.pop("PI_SESSION_FILE", None)
        env["PIGUI_LOG"] = self.log_path
        env["PIGUI_NO_MSGBOX"] = "1"
        env["PIGUI_UIAUTO_PORT"] = str(args.port)
        env["PI_CODING_AGENT_SESSION_DIR"] = sessions_root
        env["LOCALAPPDATA"] = os.path.join(workdir, "localappdata")
        env["XDG_DATA_HOME"] = os.path.join(workdir, "localappdata")
        env["PIGUI_LOCAL_HUB_PORT"] = str(18700 + (args.port % 1000))
        env["FAKEPI_LOG"] = fake_log
        if fail_substr:
            env["FAKEPI_FAIL_SUBSTR"] = fail_substr
        if busy:
            env["FAKEPI_BUSY"] = "1"
        node = shutil.which("node") or "node"
        fake_js = os.path.join(ROOT, "tools", "fakepi_switch.js")
        env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fake_js)
        if extra_env:
            env.update(extra_env)
        self.proc = subprocess.Popen(
            [args.bin, project], env=env,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )

    def wait_ready(self):
        wait_until(self._probe, 15.0, 0.4, "自动化代理应答")
        http_json(self.base, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
        time.sleep(0.8)
        return source(self.base)

    def _probe(self):
        try:
            http_json(self.base, "/wd/hub/status", tries=1)
            return True
        except Exception:
            return False

    def close(self):
        try:
            self.proc.terminate()
            self.proc.wait(timeout=5)
        except Exception:
            try:
                self.proc.kill()
            except Exception:
                pass


def scenario_idle_and_failonce(args, bin_path):
    print("[场景 1/2] 空闲前台切换 + switch_session 失败回滚")
    workdir = tempfile.mkdtemp(prefix="pigui_sw1_")
    sessions_root = os.path.join(workdir, "sessions")
    project = os.path.join(workdir, "proj")
    os.makedirs(sessions_root, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    fake_log = os.path.join(workdir, "fakepi.log")
    seed_session(sessions_root, project, "2026-01-01T00-00-01-000Z_alpha.jsonl",
                 "alpha", "Alpha session", "2026-01-01T00:00:01.000Z")
    seed_session(sessions_root, project, "2026-01-01T00-00-02-000Z_failonce.jsonl",
                 "failonce", "Failonce session", "2026-01-01T00:00:02.000Z")
    app = App(args, workdir, sessions_root, project, fake_log, fail_substr="failonce")
    try:
        src = app.wait_ready()
        alpha_xy, alpha_title = wait_until(
            lambda: find_row_center(source(app.base), "Alpha session"), 10.0, 0.3, "Alpha 行")
        fail_xy, _ = wait_until(
            lambda: find_row_center(source(app.base), "Failonce session"), 10.0, 0.3, "Failonce 行")
        print("  行坐标：Alpha=%s Failonce=%s" % (alpha_xy, fail_xy))

        tap(app.base, alpha_xy)
        wait_until(lambda: "Alpha session" in current_rows(source(app.base)) and
                   "Alpha session" in header_session(source(app.base)),
                   6.0, 0.25, "切到 Alpha")
        print("  通过：空闲前台切到 Alpha session，头部/当前行同步")

        log_text = read_log(fake_log)
        assert len(starts(log_text)) == 1, "空闲切换不应新起进程：\n" + log_text
        assert "switch to=" in log_text and "alpha" in log_text, "应走 switch_session：\n" + log_text

        # 第一次切 failonce：假 pi 返回 fail，界面必须回滚到 Alpha，不能卡死
        tap(app.base, fail_xy)
        wait_until(lambda: "fail-switch" in read_log(fake_log), 5.0, 0.2, "fail-switch 请求")
        wait_until(lambda: "Alpha session" in current_rows(source(app.base)) and
                   "Alpha session" in header_session(source(app.base)),
                   6.0, 0.25, "失败后回滚到 Alpha")
        print("  通过：switch_session 失败后回滚到 Alpha（界面没有假切过去）")

        # 再点一次 failonce：假 pi 第二次成功，必须能切过去
        tap(app.base, fail_xy)
        wait_until(lambda: "Failonce session" in current_rows(source(app.base)) and
                   "Failonce session" in header_session(source(app.base)),
                   6.0, 0.25, "第二次切到 Failonce")
        print("  通过：失败后再次点击同一行可以成功切到 Failonce session")

        # 再切回 Alpha
        tap(app.base, alpha_xy)
        wait_until(lambda: "Alpha session" in current_rows(source(app.base)),
                   6.0, 0.25, "切回 Alpha")
        assert len(starts(read_log(fake_log))) == 1, "全程不应新起进程：\n" + read_log(fake_log)
        print("  通过：全程复用同一个前台进程")
    finally:
        app.close()
        shutil.rmtree(workdir, ignore_errors=True)


def scenario_busy_and_background(args, bin_path):
    print("[场景 2/2] 前台在跑 → 另起进程绑定；点回后台在跑会话 → 接回原进程")
    workdir = tempfile.mkdtemp(prefix="pigui_sw2_")
    sessions_root = os.path.join(workdir, "sessions")
    project = os.path.join(workdir, "proj")
    os.makedirs(sessions_root, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    fake_log = os.path.join(workdir, "fakepi.log")
    alpha_path = seed_session(sessions_root, project, "2026-01-01T00-00-01-000Z_alpha.jsonl",
                              "alpha", "Alpha session", "2026-01-01T00:00:01.000Z")
    fail_path = seed_session(sessions_root, project, "2026-01-01T00-00-02-000Z_failonce.jsonl",
                             "failonce", "Failonce session", "2026-01-01T00:00:02.000Z")
    app = App(args, workdir, sessions_root, project, fake_log, busy=True)
    try:
        app.wait_ready()
        alpha_xy, _ = wait_until(
            lambda: find_row_center(source(app.base), "Alpha session"), 10.0, 0.3, "Alpha 行")
        fail_xy, _ = wait_until(
            lambda: find_row_center(source(app.base), "Failonce session"), 10.0, 0.3, "Failonce 行")

        tap(app.base, alpha_xy)
        wait_until(lambda: "Alpha session" in current_rows(source(app.base)),
                   6.0, 0.25, "忙时切到 Alpha（新进程绑定）")
        log_text = wait_until(
            lambda: read_log(fake_log) if len(starts(read_log(fake_log))) >= 2 else None,
            6.0, 0.25, "前台忙时另起进程")
        starts2 = starts(log_text)
        assert "alpha" in starts2[-1], "新进程应带 --session 绑定 Alpha：\n" + log_text
        print("  通过：前台在跑时切 Alpha，另起进程带 --session 绑定目标")

        tap(app.base, fail_xy)
        wait_until(lambda: "Failonce session" in current_rows(source(app.base)),
                   6.0, 0.25, "忙时切到 Failonce")
        log_text = wait_until(
            lambda: read_log(fake_log) if len(starts(read_log(fake_log))) >= 3 else None,
            6.0, 0.25, "再另起进程绑定 Failonce")
        starts3 = starts(log_text)
        assert "failonce" in starts3[-1], "第三个进程应绑定 Failonce：\n" + log_text
        print("  通过：再切 Failonce 又起一个绑定进程（不打断前面在跑的）")

        # 点回 Alpha：它已经有后台进程在跑 → 接回原进程，不再多起
        tap(app.base, alpha_xy)
        wait_until(lambda: "Alpha session" in current_rows(source(app.base)),
                   6.0, 0.25, "接回后台 Alpha")
        time.sleep(1.0)
        log_text = read_log(fake_log)
        assert len(starts(log_text)) == 3, "接回已有后台会话不应新起进程：\n" + log_text
        print("  通过：点回后台会话接回原进程（start 数保持 %d）" % len(starts(log_text)))
    finally:
        app.close()
        shutil.rmtree(workdir, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8001)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1
    try:
        scenario_idle_and_failonce(args, args.bin)
        scenario_busy_and_background(args, args.bin)
    except AssertionError as e:
        print("  失败：" + str(e))
        return 1
    except Exception as e:
        print("  异常：%s" % e)
        return 1
    print("\n结论：会话切换 UI 自动化全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
