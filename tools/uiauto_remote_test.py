#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""跨机器会话 MVP 集成测试（本地起一个 pigui-agent 当“远端”）。

流程：
  1) 启动 tools/pigui-agent.js（独立端口 + token，独立 sessions 目录，假 pi）；
  2) 写 hosts.json 让 piGui 连 127.0.0.1 当远程主机；
  3) 启动 piGui：本机会话目录为空，侧栏应出现远程项目（带 [host] 标记）和远程会话；
  4) 点远程会话：应通过 agent 启动远程 pi 进程并切进去；
  5) 输入一句话回车：prompt 应经 agent 到达远程假 pi，输入框清空。
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

from uiauto_switch_test import http_json, source, tap, wait_until, walk, read_log

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def touch(path, text="x"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def node_center(xml_text, name, text_substr=None):
    root = ET.fromstring(xml_text)
    found = []

    def fn(e, x, y):
        if e.attrib.get("name") != name:
            return
        if text_substr is not None and text_substr not in e.attrib.get("text", ""):
            return
        w = int(e.attrib.get("w") or 0)
        h = int(e.attrib.get("h") or 0)
        found.append((x + w // 2, y + h // 2))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def srow_center(xml_text, title_substr):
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
        w = int(e.attrib.get("w") or 0)
        h = int(e.attrib.get("h") or 0)
        found.append((x + w // 2, y + h // 2))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def current_rows(xml_text):
    root = ET.fromstring(xml_text)
    out = []

    def fn(e, x, y):
        if e.attrib.get("name") != "srow":
            return
        for c in e.iter():
            if c.attrib.get("name") == "title":
                t = c.attrib.get("text", "")
                if t.startswith("* "):
                    out.append(t[2:])
                break

    walk(root, 0, 0, fn)
    return out


def input_text(base):
    return http_json(base, "/wd/hub/session/8888/element/input/text")["value"]


def session_folder_name(project):
    key = (
        project.replace("\\", "/")
        .replace(":", "-")
        .replace("/", "-")
        .strip("-")
        .replace(".", "-")
    )
    return "--%s--" % key


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8005)
    ap.add_argument("--agent-port", type=int, default=8766)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1
    node = shutil.which("node") or "node"
    agent_js = os.path.join(ROOT, "tools", "pigui-agent.js")
    fake_js = os.path.join(ROOT, "tools", "fakepi_switch.js")

    wd = tempfile.mkdtemp(prefix="pigui_remote_")
    local_sessions = os.path.join(wd, "local_sessions")
    remote_sessions = os.path.join(wd, "remote_sessions")
    project = os.path.join(wd, "remote_proj")
    os.makedirs(local_sessions, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    touch(os.path.join(project, "README.md"), "# remote")
    # 远程会话文件（agent 扫描用）
    sfolder = os.path.join(remote_sessions, session_folder_name(project))
    os.makedirs(sfolder, exist_ok=True)
    session_path = os.path.join(sfolder, "2026-01-01T00-00-01-000Z_remote1.jsonl")
    with open(session_path, "w", encoding="utf-8") as f:
        f.write(json.dumps({"type": "session", "version": 3, "id": "remote1",
                            "timestamp": "2026-01-01T00:00:01.000Z", "cwd": project}) + "\n")
        f.write(json.dumps({"type": "message", "id": "m1", "parentId": None,
                            "timestamp": "2026-01-01T00:00:01.000Z",
                            "message": {"role": "user",
                                        "content": [{"type": "text", "text": "Remote session"}]}}) + "\n")
    hosts_file = os.path.join(wd, "hosts.json")
    with open(hosts_file, "w", encoding="utf-8") as f:
        json.dump([{"name": "remote", "host": "127.0.0.1", "port": args.agent_port,
                    "token": "secret"}], f)
    agent_log = os.path.join(wd, "agent.log")
    fake_log = os.path.join(wd, "fake.log")
    pigui_log = os.path.join(wd, "pigui.log")

    agent_env = dict(os.environ)
    agent_env["PI_CODING_AGENT_SESSION_DIR"] = remote_sessions
    agent_env["PIGUI_AGENT_LOG"] = agent_log
    agent_env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fake_js)
    agent_env["FAKEPI_LOG"] = fake_log
    agent = subprocess.Popen(
        [node, agent_js, "--port", str(args.agent_port), "--bind", "127.0.0.1", "--token", "secret"],
        env=agent_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    env = dict(os.environ)
    env.pop("PI_SESSION_FILE", None)
    env["PI_CODING_AGENT_SESSION_DIR"] = local_sessions
    env["PIGUI_REMOTE_HOSTS"] = hosts_file
    env["PIGUI_LOG"] = pigui_log
    env["PIGUI_NO_MSGBOX"] = "1"
    env["PIGUI_UIAUTO_PORT"] = str(args.port)
    app = subprocess.Popen([args.bin], env=env,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    base = "http://127.0.0.1:%d" % args.port
    fails = []

    def ok(m):
        print("  通过：" + m)

    def bad(m):
        fails.append(m)
        print("  失败：" + m)

    try:
        wait_until(lambda: _probe(base), 15.0, 0.4, "自动化代理应答")
        http_json(base, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
        time.sleep(1.0)
        src = source(base)
        if "Remote session" in src and "[remote]" in src:
            ok("侧栏出现远程项目 [remote] 和远程会话")
        else:
            bad("侧栏没合并到远程会话（源里找不到 Remote session / [remote]）")

        # 点远程会话
        pos = wait_until(lambda: srow_center(source(base), "Remote session"),
                         5.0, 0.25, "远程会话行")
        tap(base, pos)
        wait_until(lambda: any("Remote session" in x for x in current_rows(source(base))),
                   8.0, 0.3, "切到远程会话")
        ok("点击远程会话成功切进去")
        wait_until(lambda: "open cwd=" in read_log(agent_log) and
                   "session=" in read_log(agent_log), 5.0, 0.25, "agent open 日志")
        ok("远程 agent 收到 open 请求并启动远端 pi")
        wait_until(lambda: any(ln.startswith("start ") for ln in read_log(fake_log).splitlines()),
                   5.0, 0.25, "远端假 pi 启动日志")
        ok("远端假 pi 进程已启动")

        # 发送一条 prompt 经过远程连接
        ipos = node_center(source(base), "input")
        tap(base, ipos)
        time.sleep(0.2)
        http_json(base, "/wd/hub/session/8888/element/input/clear", "POST", {})
        http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": "hello remote"})
        time.sleep(0.3)
        http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": "\ue006"})
        wait_until(lambda: "prompt" in read_log(fake_log), 5.0, 0.25, "远程 prompt 到达")
        wait_until(lambda: input_text(base) == "", 5.0, 0.25, "发送后输入框清空")
        ok("输入并回车后 prompt 经远程 agent 到达远端 pi，输入框清空")
    except AssertionError as e:
        bad(str(e))
    except Exception as e:
        bad("异常：%s" % e)
    finally:
        for p in (app, agent):
            try:
                p.terminate()
                p.wait(timeout=5)
            except Exception:
                try:
                    p.kill()
                except Exception:
                    pass
        if fails:
            print("--- pigui.log ---")
            print(read_log(pigui_log)[-1200:])
        shutil.rmtree(wd, ignore_errors=True)

    if fails:
        print("\n结论：%d 项失败：%s" % (len(fails), "；".join(fails)))
        return 1
    print("\n结论：跨机器会话 MVP 集成测试全部通过")
    return 0


def _probe(base):
    try:
        http_json(base, "/wd/hub/status", tries=1)
        return True
    except Exception:
        return False


if __name__ == "__main__":
    sys.exit(main())
