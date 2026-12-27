#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""跨机器会话 / mDNS 发现 / 本机服务生命周期集成测试（单机完成）。

流程：
  1) 启动 piGui（独立 sessions / LOCALAPPDATA / hosts / mDNS 端口，假 pi）；
  2) 打开「远端主机」管理界面，在本机服务卡片启动内置 agent（自动生成 token）；
  3) 等 mDNS 发现本机服务，从发现结果添加主机（地址/端口预填、token 手填）；
  4) 点远程会话、发 prompt，验证经 agent 到达远端假 pi；
  5) 触发关闭界面：出现保留服务提示，选「保留服务并退出」，确认 agent 仍在运行。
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
    hosts_file = os.path.join(wd, "hosts.json")  # 不存在，稍后通过界面添加
    agent_log = os.path.join(wd, "agent.log")
    fake_log = os.path.join(wd, "fake.log")
    pigui_log = os.path.join(wd, "pigui.log")

    env = dict(os.environ)
    env.pop("PI_SESSION_FILE", None)
    env["PI_CODING_AGENT_SESSION_DIR"] = local_sessions
    env["PIGUI_AGENT_SESSION_DIR"] = remote_sessions
    env["PIGUI_AGENT_LOG"] = agent_log
    env["PIGUI_AGENT_ADVERTISE_HOST"] = "127.0.0.1"
    env["PIGUI_SHOW_LOCAL_DISCOVERY"] = "1"
    env["PIGUI_LOCAL_HUB_PORT"] = str(args.agent_port)
    env["PIGUI_MDNS_PORT"] = str(15353 + (args.agent_port % 1000))
    env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fake_js)
    env["FAKEPI_LOG"] = fake_log
    env["PIGUI_REMOTE_HOSTS"] = hosts_file
    env["LOCALAPPDATA"] = os.path.join(wd, "localappdata")
    env["XDG_DATA_HOME"] = os.path.join(wd, "localappdata")
    env["PIGUI_QUIT_TRIGGER"] = os.path.join(wd, "quit.trigger")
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

    def set_edit(name, text, delay=0.15):
        http_json(base, "/wd/hub/session/8888/element/%s/click" % name, "POST", {})
        time.sleep(delay)
        http_json(base, "/wd/hub/session/8888/element/%s/clear" % name, "POST", {})
        http_json(base, "/wd/hub/session/8888/element/%s/value" % name, "POST", {"text": text})

    def elem_text(name):
        return str(http_json(base, "/wd/hub/session/8888/element/%s/text" % name).get("value", ""))

    try:
        wait_until(lambda: _probe(base), 15.0, 0.4, "自动化代理应答")
        http_json(base, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
        time.sleep(1.0)

        # 打开「远端主机」管理界面：本机服务卡片 + 已保存主机 + 局域网发现
        pos = wait_until(lambda: node_center(source(base), "btn_remote"),
                         5.0, 0.25, "远端主机按钮")
        tap(base, pos)
        wait_until(lambda: node_center(source(base), "btn_local_start"),
                   8.0, 0.25, "远端主机管理对话框（本机服务卡片）")
        ok("打开远端主机管理界面，看到本机服务卡片")

        # 本机服务默认不自动启动，需用户手动点击「启动服务」（后台线程启动，不阻塞 UI）
        local_token = elem_text("ed_local_token")
        if len(local_token) >= 16:
            ok("本机服务卡片自动生成了 Token：%s…" % local_token[:8])
        else:
            bad("本机服务卡片没有自动生成 Token：%r" % (local_token,))
        if os.path.exists(agent_log):
            bad("默认启动时不应自动拉起本机服务")
        else:
            ok("应用启动时默认未启动本机服务")
        start_pos = wait_until(lambda: node_center(source(base), "btn_local_start"),
                               5.0, 0.25, "本机服务启动按钮")
        tap(base, start_pos)
        wait_until(lambda: "agent v1" in elem_text("lb_local_info"),
                   12.0, 0.3, "本机 Hub 后台启动完成信息")
        wait_until(lambda: "mdns listen" in read_log(agent_log),
                   5.0, 0.25, "mDNS 广播启动")
        if os.path.exists(hosts_file):
            bad("启动本机 Hub 不应自动写入 hosts.json")
        else:
            ok("本机 Hub 后台线程启动成功（显示 agent 信息，未写入 hosts.json）")

        # 局域网发现：等 mDNS 发现结果出现，点「添加」
        add_pos = wait_until(lambda: node_center(source(base), "btn_disc_add"),
                             8.0, 0.3, "mDNS 发现的局域网服务")
        disc_xml = source(base)
        if "127.0.0.1:%d" % args.agent_port in disc_xml:
            ok("mDNS 发现结果包含本机服务地址 127.0.0.1:%d" % args.agent_port)
        else:
            bad("mDNS 发现结果里没有地址 127.0.0.1:%d" % args.agent_port)
        tap(base, add_pos)
        wait_until(lambda: node_center(source(base), "ed_remote_host"),
                   5.0, 0.25, "从发现结果打开添加主机表单")
        edit_xml = source(base)
        if node_center(edit_xml, "btn_redit_start") is not None:
            bad("添加主机对话框不应再有启动服务按钮")
        else:
            ok("添加主机对话框只负责配置主机，不再包含启动服务按钮")
        if (str(http_json(base, "/wd/hub/session/8888/element/ed_remote_host/text").get("value", ""))
                == "127.0.0.1" and
                str(http_json(base, "/wd/hub/session/8888/element/ed_remote_port/text").get("value", ""))
                == str(args.agent_port)):
            ok("从 mDNS 发现结果添加主机时自动填好地址和端口")
        else:
            bad("从 mDNS 发现结果添加主机时没有填好地址/端口")
        if str(http_json(base, "/wd/hub/session/8888/element/ed_remote_token/text").get("value", "")) == "":
            ok("发现结果添加主机时 Token 留空，等待用户填写")
        else:
            bad("发现结果添加主机时 Token 不应自动生成")
        set_edit("ed_remote_name", "remote")
        set_edit("ed_remote_token", local_token)
        tap(base, wait_until(lambda: node_center(source(base), "btn_redit_test"),
                             5.0, 0.25, "测试连接按钮"))
        wait_until(lambda: "agent v1" in elem_text("lb_redit_test"),
                   8.0, 0.3, "测试连接结果显示 agent v1")
        ok("填写 Token 后测试连接显示 agent v1")
        tap(base, wait_until(lambda: node_center(source(base), "btn_redit_ok"),
                             5.0, 0.25, "保存按钮"))
        wait_until(lambda: os.path.exists(hosts_file), 5.0, 0.25, "hosts.json 写入")
        # 关掉管理对话框回到主窗口，再看侧栏
        close_pos = wait_until(lambda: node_center(source(base), "btn_remote_close"),
                               5.0, 0.25, "关闭管理对话框")
        tap(base, close_pos)
        def remote_sidebar_ready():
            xml = source(base)
            return ("Remote session" in xml and 'name="phost_name"' in xml and
                    'text="remote"' in xml)
        wait_until(remote_sidebar_ready, 8.0, 0.3, "侧栏合并远程会话")
        ok("通过界面保存主机后侧栏出现醒目的远程主机分组和远程会话")

        # 点远程会话
        pos = wait_until(lambda: srow_center(source(base), "Remote session"),
                         5.0, 0.25, "远程会话行")
        tap(base, pos)
        wait_until(lambda: any("Remote session" in x for x in current_rows(source(base))),
                   8.0, 0.3, "切到远程会话")
        ok("点击远程会话成功切进去")
        wait_until(lambda: "subscribe cwd=" in read_log(agent_log) and
                   "session=" in read_log(agent_log), 5.0, 0.25, "agent subscribe 日志")
        ok("远程 agent 收到 subscribe 请求并启动远端 pi")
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

        # 关闭应用时提示是否保留通过界面启动的服务；选「保留服务并退出」
        with open(env["PIGUI_QUIT_TRIGGER"], "w", encoding="utf-8") as f:
            f.write("quit")
        wait_until(lambda: node_center(source(base), "btn_quit_keep"),
                   8.0, 0.3, "退出保留服务提示")
        ok("关闭界面时提示是否保留通过界面启动的服务")
        tap(base, node_center(source(base), "btn_quit_keep"))
        rc = app.wait(timeout=8)
        app = None
        if rc == 0:
            ok("选择「保留服务并退出」后 piGui 正常退出")
        else:
            bad("piGui 退出码不符合预期：%r" % (rc,))
        alive = False
        try:
            import socket as _socket
            s = _socket.create_connection(("127.0.0.1", args.agent_port), timeout=2.0)
            s.close()
            alive = True
        except Exception:
            alive = False
        if alive:
            ok("选择保留后，本地 agent 服务仍在运行")
        else:
            bad("选择保留后，本地 agent 服务被一起结束了")

        # 远程 agent 必须拒绝明文旧协议（token/action 不能裸奔）
        try:
            import socket as _socket
            raw = _socket.create_connection(("127.0.0.1", args.agent_port), timeout=2.0)
            raw.settimeout(2.0)
            raw.sendall(('{"type":"__agent","action":"ping","token":"%s"}\n' % local_token).encode())
            try:
                reply = raw.recv(2048)
            except Exception:
                reply = b""
            raw.close()
            if b'"ok":true' not in reply and (b'PIGUI2-ERR' in reply or reply == b""):
                ok("远程 agent 拒绝明文协议，要求加密握手")
            else:
                bad("远程 agent 仍接受明文协议：%r" % (reply[:120],))
        except Exception as e:
            bad("测试明文拒绝异常：%s" % e)

        # 默认行为（正式版逻辑）：不再把本机 agent 放进局域网发现列表，只保留本机服务卡片
        env2 = dict(env)
        env2.pop("PIGUI_SHOW_LOCAL_DISCOVERY", None)
        env2.pop("PIGUI_QUIT_TRIGGER", None)
        port2 = args.port + 10
        env2["PIGUI_UIAUTO_PORT"] = str(port2)
        base2 = "http://127.0.0.1:%d" % port2
        app2 = subprocess.Popen([args.bin], env=env2,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            wait_until(lambda: _probe(base2), 15.0, 0.4, "过滤测试自动化代理应答")
            http_json(base2, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
            time.sleep(0.8)
            tap(base2, wait_until(lambda: node_center(source(base2), "btn_remote"),
                                  5.0, 0.25, "远端主机按钮"))
            wait_until(lambda: node_center(source(base2), "btn_local_start"),
                       8.0, 0.3, "远端主机管理对话框")
            def local_running():
                v = str(http_json(
                    base2, "/wd/hub/session/8888/element/lb_local_status/text").get("value", ""))
                return v if (("运行中" in v) or ("Running" in v)) else None
            status2 = wait_until(local_running, 6.0, 0.25, "本机服务异步探测结果")
            if node_center(source(base2), "btn_disc_add") is not None:
                bad("默认逻辑没有过滤发现的本机服务")
            else:
                ok("默认过滤发现的本机服务：本机服务卡片显示运行中，发现列表不重复显示它")
            tap(base2, wait_until(lambda: node_center(source(base2), "btn_remote_close"),
                                  5.0, 0.25, "关闭管理对话框"))
        finally:
            try:
                app2.terminate()
                app2.wait(timeout=5)
            except Exception:
                try:
                    app2.kill()
                except Exception:
                    pass
    except AssertionError as e:
        bad(str(e))
    except Exception as e:
        bad("异常：%s" % e)
    finally:
        try:
            if app is not None:
                app.terminate()
                app.wait(timeout=5)
        except Exception:
            try:
                if app is not None:
                    app.kill()
            except Exception:
                pass
        # 停掉通过「启动服务」拉起的本地 agent（按端口找 PID）
        try:
            if os.name == "nt":
                ps = ("Get-NetTCPConnection -LocalPort %d -State Listen -ErrorAction SilentlyContinue | "
                      "ForEach-Object { Stop-Process -Id $_.OwningProcess -Force -ErrorAction SilentlyContinue }"
                      % args.agent_port)
                subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=8)
            else:
                subprocess.run(["sh", "-c", "lsof -ti tcp:%d | xargs -r kill 2>/dev/null || true"
                                % args.agent_port],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=8)
        except Exception:
            pass
        if fails:
            print("--- agent.log ---")
            print(read_log(agent_log)[-800:])
            print("--- pigui.log ---")
            print(read_log(pigui_log)[-1600:])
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
