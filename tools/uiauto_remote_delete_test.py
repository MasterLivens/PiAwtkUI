#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""远端会话删除 + 撤销：真实加密协议 agent + 假 pi（不连模型）。

流程：预置一条远端会话 → pigui 侧栏出现该行 → 测试钩子 PIGUI_DELTEST 触发 do_delete →
断言远端原文件消失、已移入远端回收目录、侧栏行消失 → 点击撤销条「Undo」→
断言文件恢复到原路径、侧栏重新出现该会话。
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

from uiauto_switch_test import http_json, source, tap, wait_until, walk, read_log, seed_session

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def center(base, name, text_sub=None):
    root = ET.fromstring(source(base))
    found = []

    def fn(e, x, y):
        if e.attrib.get("name") != name:
            return
        if text_sub is not None and text_sub not in e.attrib.get("text", ""):
            return
        w, h = int(e.attrib.get("w") or 0), int(e.attrib.get("h") or 0)
        found.append((x + w // 2, y + h // 2))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def srow_titles(base):
    root = ET.fromstring(source(base))
    out = []

    def fn(e, x, y):
        if e.attrib.get("name") != "srow":
            return
        title = ""
        for c in e.iter():
            if c.attrib.get("name") == "title":
                title = c.attrib.get("text", "")
                break
        out.append(title)

    walk(root, 0, 0, fn)
    return out


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8007)
    ap.add_argument("--agent-port", type=int, default=8769)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1
    node = shutil.which("node") or "node"
    agent_js = os.path.join(ROOT, "res", "assets", "default", "raw", "agent", "pigui-agent.js")
    fake_js = os.path.join(ROOT, "tools", "fakepi_switch.js")

    wd = tempfile.mkdtemp(prefix="pigui_rdel_")
    local_sessions = os.path.join(wd, "local_sessions")
    remote_sessions = os.path.join(wd, "remote_sessions")
    remote_home = os.path.join(wd, "remote_home")
    local_proj = os.path.join(wd, "localproj")
    remote_proj = os.path.join(remote_home, "projects", "demo")
    for d in (local_sessions, remote_sessions, local_proj, remote_proj):
        os.makedirs(d, exist_ok=True)
    remote_session = seed_session(remote_sessions, remote_proj,
                                  "2026-01-01T00-00-01-000Z_delme.jsonl", "delme",
                                  "Remote deletable", "2026-01-01T00:00:01.000Z")
    hosts_file = os.path.join(wd, "hosts.json")
    with open(hosts_file, "w", encoding="utf-8") as f:
        json.dump([{"name": "gpu-box", "host": "127.0.0.1", "port": args.agent_port,
                    "token": "testtoken1234567890abcdef"}], f)
    agent_log = os.path.join(wd, "agent.log")
    pigui_log = os.path.join(wd, "pigui.log")
    agent_env = dict(os.environ)
    agent_env.pop("PI_SESSION_FILE", None)
    agent_env["PIGUI_AGENT_SESSION_DIR"] = remote_sessions
    agent_env["PIGUI_AGENT_HOME"] = remote_home
    agent_env["PIGUI_AGENT_LOG"] = agent_log
    agent_env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fake_js)
    agent = subprocess.Popen(
        [node, agent_js, "--port", str(args.agent_port), "--token", "testtoken1234567890abcdef",
         "--bind", "127.0.0.1", "--no-mdns"],
        env=agent_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    time.sleep(0.8)

    env = dict(os.environ)
    env.pop("PI_SESSION_FILE", None)
    env["PIGUI_LOG"] = pigui_log
    env["PIGUI_NO_MSGBOX"] = "1"
    env["PIGUI_UIAUTO_PORT"] = str(args.port)
    env["PIGUI_LANG"] = "en"
    env["PI_CODING_AGENT_SESSION_DIR"] = local_sessions
    env["PIGUI_REMOTE_HOSTS"] = hosts_file
    env["PIGUI_LOCAL_HUB_PORT"] = str(args.agent_port + 100)
    env["LOCALAPPDATA"] = os.path.join(wd, "localappdata")
    env["XDG_DATA_HOME"] = os.path.join(wd, "localappdata")
    env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fake_js)
    env["PIGUI_DELTEST"] = "delme.jsonl"  # 6s 后走 do_delete（跳过确认框）
    app = subprocess.Popen([args.bin, local_proj], env=env,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    base = "http://127.0.0.1:%d" % args.port

    def ok(msg):
        print("  通过：" + msg)

    try:
        for _ in range(70):
            try:
                http_json(base, "/wd/hub/status", tries=1)
                break
            except Exception:
                time.sleep(0.25)
        else:
            raise AssertionError("自动化代理没起来")
        http_json(base, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
        wait_until(lambda: any("Remote deletable" in t for t in srow_titles(base)), 8.0, 0.25,
                   "远端会话行出现")
        ok("启动后侧栏出现远端会话 Remote deletable")

        wait_until(lambda: not os.path.exists(remote_session), 14.0, 0.25, "远端会话文件被删除")
        wait_until(lambda: not any("Remote deletable" in t for t in srow_titles(base)), 6.0, 0.2,
                   "侧栏远端会话行消失")
        trash_files = [os.path.join(dp, fn) for dp, _, fns in
                       os.walk(os.path.join(remote_home, ".pi", "agent", "trash")) for fn in fns]
        assert any(fn.endswith("delme.jsonl") for fn in trash_files), \
            "远端文件没有进远端回收目录：%r" % (trash_files,)
        assert "delete session" in read_log(agent_log), "远端 agent 没收到 delete_session"
        ok("远端会话文件移入远端回收目录，侧栏行消失")

        wait_until(lambda: center(base, "btn_undo"), 4.0, 0.15, "撤销按钮")
        tap(base, center(base, "btn_undo"))
        wait_until(lambda: os.path.exists(remote_session), 8.0, 0.25, "远端会话文件恢复")
        wait_until(lambda: any("Remote deletable" in t for t in srow_titles(base)), 8.0, 0.25,
                   "撤销后侧栏会话行恢复")
        ok("撤销后远端文件恢复且侧栏重新出现会话")

        # 回归：do_delete() 调用 sel_refresh() 创建并隐藏 s_wSelBar（位于 Local 行正上方）后，
        # 点击 sec_local 仍必须正常折叠/展开，绝不能被隐藏的 selbar 吃掉点击！
        def local_collapsed():
            root = ET.fromstring(source(base))
            for e in root.iter():
                if e.attrib.get("name") == "sec_local":
                    for c in e.iter():
                        t = c.attrib.get("text", "")
                        if "Local" in t or "本机" in t:
                            # 字体缺 U+25B8 时 project_mark 会退回 ASCII 的 "+"
                            return ("\u25b8" in t) or t.lstrip().startswith("+")
            return False

        pt_loc = wait_until(lambda: center(base, "sec_local"), 4.0, 0.15, "sec_local 按钮")
        tap(base, pt_loc)
        wait_until(lambda: local_collapsed(), 4.0, 0.15, "删除后点击 Local 正常折叠（未被隐藏 selbar 遮挡）")
        tap(base, center(base, "sec_local"))
        wait_until(lambda: not local_collapsed(), 4.0, 0.15, "再次点击 Local 正常展开")
        ok("删除后隐藏 selbar 不遮挡 sec_local，Local 折叠/展开正常")
        print("\n全部通过。")
        return 0
    except AssertionError as e:
        print("\n失败：%s" % e)
        print("--- pigui.log 末尾 ---\n" + read_log(pigui_log)[-2000:])
        print("--- agent.log 末尾 ---\n" + read_log(agent_log)[-1200:])
        return 1
    finally:
        try:
            app.terminate()
            app.wait(timeout=5)
        except Exception:
            try:
                app.kill()
            except Exception:
                pass
        try:
            agent.terminate()
            agent.wait(timeout=3)
        except Exception:
            try:
                agent.kill()
            except Exception:
                pass
        shutil.rmtree(wd, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
