#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""添加项目文件夹（远程）：菜单选主机 → 浏览/滚动全部目录 → 新建文件夹 → 选择并出现会话。

使用真实加密协议的本地轻量远端 agent + 假 pi（不连模型）：
  1) 预置 hosts.json 指向本测试启动的 pigui-agent（独立端口、独立会话目录/home）；
  2) 点左上 📂 → 出现右键风格位置菜单（本机文件夹 + 主机名）→ 选主机；
  3) 远程文件夹对话框列出 home 下全部目录（>8 个，验证虚拟高度/滚动到最后一个目录并点进去）；
  4) 进入目录 → 新建文件夹 fresh → 自动进入 fresh；
  5) 选择此文件夹 → 远端 pi 启动并创建会话文件 → 侧栏出现 fresh 项目和 Remote new session 会话。

跑法：
    python3 tools/uiauto_remote_folder_test.py --bin build_uiauto/pigui --port 8006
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


def nodes(base, name):
    root = ET.fromstring(source(base))
    out = []

    def fn(e, x, y):
        if e.attrib.get("name") == name:
            out.append((e.attrib, x, y))

    walk(root, 0, 0, fn)
    return out


def center(base, name, text_sub=None):
    for a, x, y in nodes(base, name):
        if text_sub is not None and text_sub not in a.get("text", ""):
            continue
        w = int(a.get("w") or 0)
        h = int(a.get("h") or 0)
        return (x + w // 2, y + h // 2)
    return None


def node_text(base, name):
    ns = nodes(base, name)
    return ns[0][0].get("text", "") if ns else ""


def crumb(path):
    """"/home/u" -> "/ home / u"；"C:\\Users\\u" -> "C: / Users / u"（与 C 端一致）。"""
    p = path.replace("\\", "/")
    unix = p.startswith("/")
    parts = [x for x in p.split("/") if x]
    if not parts:
        return "/"
    s = " / ".join(parts)
    return ("/ " + s) if unix else s


def dir_style(base, name):
    for a, _, _ in nodes(base, "rf_dir"):
        if a.get("text") == name:
            return a.get("style", "")
    return ""


def project_center(base, name):
    root = ET.fromstring(source(base))
    found = []

    def fn(e, x, y):
        if e.attrib.get("name") != "prow":
            return
        texts = [c.attrib.get("text", "") for c in e.iter() if c.tag == "label"]
        if not any(name in t for t in texts):
            return
        w, h = int(e.attrib.get("w") or 0), int(e.attrib.get("h") or 0)
        found.append((x + w // 2, y + h // 2))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def row_titles(base):
    """项目行/会话行的文字（prow 没给标题 label 命名，取子节点里所有 label 文本）。"""
    root = ET.fromstring(source(base))
    prows, srows = [], []

    def fn(e, x, y):
        nm = e.attrib.get("name")
        if nm == "prow":
            txts = [c.attrib.get("text", "") for c in e.iter() if c.tag == "label"]
            styles = [c.attrib.get("style", "") for c in e.iter() if c.tag == "label"]
            prows.append((" ".join(txts), ",".join(styles)))
        elif nm == "srow":
            title = ""
            for c in e.iter():
                if c.attrib.get("name") == "title":
                    title = c.attrib.get("text", "")
                    break
            srows.append(title)

    walk(root, 0, 0, fn)
    return prows, srows


def set_prop(base, name, prop, value):
    return http_json(
        base,
        "/wd/hub/session/8888/element/%s/property/%s" % (name, prop),
        "POST",
        {"value": str(value)},
    )


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8006)
    ap.add_argument("--agent-port", type=int, default=8768)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1
    node = shutil.which("node") or "node"
    agent_js = os.path.join(ROOT, "res", "assets", "default", "raw", "agent", "pigui-agent.js")
    fake_js = os.path.join(ROOT, "tools", "fakepi_switch.js")

    wd = tempfile.mkdtemp(prefix="pigui_rf_")
    local_sessions = os.path.join(wd, "local_sessions")
    remote_sessions = os.path.join(wd, "remote_sessions")
    remote_home = os.path.join(wd, "remote_home")
    local_proj = os.path.join(wd, "localproj")
    os.makedirs(local_sessions, exist_ok=True)
    os.makedirs(remote_sessions, exist_ok=True)
    os.makedirs(local_proj, exist_ok=True)
    seed_session(local_sessions, local_proj, "2026-01-01T00-00-01-000Z_l1.jsonl",
                 "l1", "Local session", "2026-01-01T00:00:01.000Z")

    # 远端 home：>8 个目录（验证列表能滚到最后），其中 aa_projects 是接下来要新建子目录的项目
    os.makedirs(os.path.join(remote_home, "aa_projects", "demo"), exist_ok=True)
    for i in range(1, 11):
        os.makedirs(os.path.join(remote_home, "d%02d" % i), exist_ok=True)
    os.makedirs(os.path.join(remote_home, "zz_last"), exist_ok=True)
    expected_dirs = ["aa_projects"] + ["d%02d" % i for i in range(1, 11)] + ["zz_last"]

    hosts_file = os.path.join(wd, "hosts.json")
    with open(hosts_file, "w", encoding="utf-8") as f:
        json.dump([{"name": "gpu-box", "host": "127.0.0.1", "port": args.agent_port,
                    "token": "testtoken1234567890abcdef"}], f)
    agent_log = os.path.join(wd, "agent.log")
    fake_log = os.path.join(wd, "fake.log")
    pigui_log = os.path.join(wd, "pigui.log")

    agent_env = dict(os.environ)
    agent_env.pop("PI_SESSION_FILE", None)
    agent_env["PIGUI_AGENT_SESSION_DIR"] = remote_sessions
    agent_env["PIGUI_AGENT_HOME"] = remote_home
    agent_env["PIGUI_AGENT_LOG"] = agent_log
    agent_env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fake_js)
    agent_env["FAKEPI_LOG"] = fake_log
    agent_env["FAKEPI_AUTO_SESSION_ROOT"] = remote_sessions
    agent_env["FAKEPI_AUTO_SESSION_ON_PROMPT"] = "1"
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
    env["FAKEPI_LOG"] = os.path.join(wd, "local_fake.log")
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
        time.sleep(0.8)

        # 1) 位置菜单：本机 + 已配置远端主机
        tap(base, wait_until(lambda: center(base, "btn_folder"), 5.0, 0.2, "btn_folder"))
        wait_until(lambda: center(base, "pitem", "gpu-box"), 5.0, 0.2, "主机菜单项")
        src = source(base)
        assert "Local folder" in src, "位置菜单缺少「本机文件夹」项"
        ok("点文件夹按钮出现菜单位置：本机文件夹 + gpu-box")
        tap(base, center(base, "pitem", "gpu-box"))

        # 2) 远程文件夹对话框：home 下所有目录都建出来了
        wait_until(lambda: center(base, "rf_dir"), 5.0, 0.2, "远程目录列表")
        assert node_text(base, "lb_rf_path") == crumb(remote_home), \
            "初始路径不是远端 home：%r != %r" % (node_text(base, "lb_rf_path"), crumb(remote_home))
        dirs = [a.get("text", "") for a, _, _ in nodes(base, "rf_dir")]
        assert dirs == expected_dirs, "远端目录列表不完整：%r" % (dirs,)
        rfl = nodes(base, "rf_list")[0][0]
        vh, hh = int(rfl.get("virtual_h")), int(rfl.get("h"))
        assert vh > hh, "目录超过一屏时 virtual_h 应大于列表高度：%s <= %s" % (vh, hh)
        ok("远端 home 的全部 %d 个目录都在列表中（超过一屏：virtual_h=%d > h=%d）"
           % (len(dirs), vh, hh))

        # 3) 滚到列表底部并点最后一个目录（验证滚动后能点到屏幕外的目录）
        max_off = vh - hh
        set_prop(base, "rf_list", "yoffset", max_off)
        time.sleep(0.25)
        rfl = nodes(base, "rf_list")[0][0]
        yoff = int(rfl.get("yoffset") or 0)
        assert yoff > 0, "滚动列表后 yoffset 应 > 0"
        target = None
        for a, x, y in nodes(base, "rf_dir"):
            if a.get("text") == "zz_last":
                w, h = int(a.get("w") or 0), int(a.get("h") or 0)
                # 源码坐标不扣 yoffset；屏幕坐标 = 行绝对 y - yoffset
                target = (x + w // 2, y + h // 2 - yoff)
                break
        assert target is not None, "找不到最后一个目录 zz_last"
        tap(base, target)
        wait_until(lambda: dir_style(base, "zz_last") == "rf_row_sel", 2.0, 0.05, "选中 zz_last")
        ok("单击目录行选中（rf_row_sel 高亮）")
        tap(base, target)
        wait_until(lambda: node_text(base, "lb_rf_path").endswith("zz_last"), 4.0, 0.2,
                   "进入最后一个目录")
        ok("再次点击已选中行进入最后一个目录 zz_last")
        tap(base, wait_until(lambda: center(base, "btn_rf_up"), 3.0, 0.2, "btn_rf_up"))
        wait_until(lambda: node_text(base, "lb_rf_path") == crumb(remote_home), 4.0, 0.2, "返回 home")
        tap(base, wait_until(lambda: center(base, "btn_rf_refresh"), 3.0, 0.2, "btn_rf_refresh"))
        time.sleep(0.4)
        assert node_text(base, "lb_rf_path") == crumb(remote_home), "刷新后路径不应变化"
        ok("「Up」返回远端 home，刷新按钮保持当前目录")

        # 4) 进入项目目录，新建 fresh，自动进入
        tap(base, wait_until(lambda: center(base, "rf_dir", "aa_projects"), 3.0, 0.2, "aa_projects"))
        wait_until(lambda: dir_style(base, "aa_projects") == "rf_row_sel", 2.0, 0.05,
                   "选中 aa_projects")
        tap(base, center(base, "rf_dir", "aa_projects"))
        wait_until(lambda: node_text(base, "lb_rf_path").endswith("aa_projects"), 4.0, 0.2,
                   "进入 aa_projects")
        tap(base, wait_until(lambda: center(base, "btn_rf_new"), 3.0, 0.2, "btn_rf_new"))
        wait_until(lambda: center(base, "ed_value"), 3.0, 0.2, "新文件夹输入框")
        http_json(base, "/wd/hub/session/8888/element/ed_value/value", "POST", {"text": "fresh"})
        time.sleep(0.15)
        http_json(base, "/wd/hub/session/8888/element/ed_value/value", "POST", {"text": "\ue006"})
        wait_until(lambda: node_text(base, "lb_rf_path").endswith("fresh"), 5.0, 0.2,
                   "进入新建目录 fresh")
        fresh_dir = os.path.join(remote_home, "aa_projects", "fresh")
        assert os.path.isdir(fresh_dir), "远端没有真正创建 fresh 目录"
        last_txt = "\n".join(a.get("text", "") for a, _, _ in nodes(base, "lb_rf_status"))
        assert "fresh" in last_txt, "状态栏没有显示新建结果：%r" % (last_txt,)
        ok("新建远端文件夹 fresh 并自动进入")

        # 5) 选择此文件夹：远端 pi 创建会话后，侧栏应出现 fresh 项目 + Remote new session
        tap(base, wait_until(lambda: center(base, "btn_rf_ok"), 3.0, 0.2, "btn_rf_ok"))
        wait_until(lambda: center(base, "btn_rf_ok") is None, 4.0, 0.2, "远程文件夹框关闭")

        # 刚启动时真实 pi 只返回 sessionFile 路径、还没把文件写盘：项目先出现但 (no sessions)
        wait_until(lambda: any("fresh" in t and "side_remote_project" in st
                               for t, st in row_titles(base)[0]), 5.0, 0.2, "侧栏出现 fresh 项目")
        prows, srows = row_titles(base)
        assert any("(no sessions)" in t for t, _ in prows if "fresh" in t), \
            "会话尚未发消息时 fresh 应显示 (no sessions)：%r" % (prows,)
        assert not any("Remote new session" in t for t in srows), "会话文件未写盘前不应出现会话行"
        ok("选择文件夹后项目 fresh 先出现（尚无会话）")

        # 此时新远端会话还没落盘、不能输入内容：折叠其他文件夹应能保持折叠（不能被周期补扫重置）
        tap(base, wait_until(lambda: project_center(base, "localproj"), 3.0, 0.2, "本机项目行"))
        wait_until(lambda: not any("Local session" in t for t in row_titles(base)[1]), 2.0, 0.1,
                   "折叠 localproj")
        time.sleep(3.6)  # 跨过 catalog_ensure_session 的 3 秒补扫周期 / 远端刷新
        prows2, srows2 = row_titles(base)
        assert not any("Local session" in t for t in srows2), "等待重扫后折叠状态被重置了"
        cfiles = [os.path.join(dp, fn) for dp, _, fns in os.walk(wd)
                  for fn in fns if fn == "sidebar-collapsed.json"]
        assert cfiles and "localproj" in read_log(cfiles[0]), \
            "折叠状态没有记录到 sidebar-collapsed.json"
        ok("折叠状态已记录到 sidebar-collapsed.json，刷新后保持")
        tap(base, project_center(base, "localproj"))
        wait_until(lambda: any("Local session" in t for t in row_titles(base)[1]), 2.0, 0.1,
                   "重新展开 localproj")
        ok("新远端文件夹还没输入内容时，其他文件夹仍可正常折叠/展开")

        # 发一条消息：真实 pi 此时才把会话文件写盘 → 侧栏应自动刷新出会话
        wait_until(lambda: center(base, "input"), 3.0, 0.2, "输入框")
        tap(base, center(base, "input"))
        time.sleep(0.2)
        http_json(base, "/wd/hub/session/8888/element/input/clear", "POST", {})
        http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": "hello remote"})
        time.sleep(0.15)
        http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": "\ue006"})
        wait_until(lambda: "prompt prompt" in read_log(fake_log), 4.0, 0.2, "远端收到 prompt")

        def session_visible():
            prows, srows = row_titles(base)
            has_proj = any("fresh" in t and "(no sessions)" not in t and "side_remote_project" in st
                           for t, st in prows)
            has_sess = any("Remote new session" in t for t in srows)
            return has_proj and has_sess

        wait_until(session_visible, 12.0, 0.3, "发消息后侧栏出现远端新会话")
        prows, srows = row_titles(base)
        ok("发送消息后侧栏自动出现 fresh 的新会话 Remote new session")
        assert "subscribe cwd=" in read_log(agent_log) and "fresh" in read_log(agent_log), \
            "远端 agent 没有在 fresh 目录启动 pi"
        assert "auto session=" in read_log(fake_log), "假 pi 没有在首次 prompt 时写会话文件"
        ok("远端 agent 在 fresh 启动 pi，首次消息落盘后会话自动出现在侧栏")

        print("\n全部通过。")
        return 0
    except AssertionError as e:
        print("\n失败：%s" % e)
        print("--- pigui.log 末尾 ---\n" + read_log(pigui_log)[-2500:])
        print("--- agent.log 末尾 ---\n" + read_log(agent_log)[-1500:])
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
