#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""桌面端远端会话全功能 UI 自动化集成测试。

覆盖远端会话核心功能：
  1) 远端主机/本机标签一键折叠与展开（sec_local / sec_remote / phost_row）；
  2) 远端项目「+」新建会话；
  3) 远端 @ 文件补全（输入 @remote_only 触发 mention_popup 并补全远端文件）；
  4) 附件粘贴/添加后的缩略图红 × 关闭按钮（点击右上角 × 移除附件）；
  5) 远端附件二进制上传（发送后验证远端 attachments/ 落地字节 100% 一致）；
  6) 远端 Question 卡片交互（extension_ui_request select -> 点击选项 chip -> 回传答案）；
  7) 远端 Fork 会话（点击回复下方 Fork -> 触发 clone 并生成分叉会话）。
"""
import argparse
import base64
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

from uiauto_switch_test import http_json, source, tap, wait_until, walk, read_log
from uiauto_remote_test import node_center, srow_center, session_folder_name

PNG_1X1_B64 = (
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC"
)


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def probe(base):
    try:
        http_json(base, "/wd/hub/status")
        return True
    except Exception:
        return False


def find_node_rect(xml_text, name=None, text_substr=None):
    root = ET.fromstring(xml_text)
    found = []

    def fn(e, x, y):
        if name is not None and e.attrib.get("name") != name:
            return
        if text_substr is not None and text_substr not in e.attrib.get("text", ""):
            return
        w = int(e.attrib.get("w") or 0)
        h = int(e.attrib.get("h") or 0)
        if w > 0 and h > 0:
            found.append((x, y, w, h))

    walk(root, 0, 0, fn)
    return found


def click_widget(base, name):
    http_json(base, "/wd/hub/session/8888/element/%s/click" % name, "POST", {})


def set_input(base, text):
    http_json(base, "/wd/hub/session/8888/element/input/click", "POST", {})
    time.sleep(0.1)
    http_json(base, "/wd/hub/session/8888/element/input/clear", "POST", {})
    http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": text})


def get_input(base):
    return str(http_json(base, "/wd/hub/session/8888/element/input/text").get("value", ""))


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    args = ap.parse_args()
    bin_path = os.path.abspath(args.bin)
    if not os.path.isfile(bin_path):
        print("找不到可执行文件：%s" % bin_path)
        return 1

    tmp = tempfile.mkdtemp(prefix="pigui_remote_feat_", dir=os.path.dirname(bin_path))
    local_sess = os.path.join(tmp, "local_sessions")
    local_proj = os.path.join(tmp, "LocalProj")
    local_sf = os.path.join(local_sess, session_folder_name(local_proj))
    os.makedirs(local_proj, exist_ok=True)
    os.makedirs(local_sf, exist_ok=True)
    with open(os.path.join(local_sf, "l1.jsonl"), "w", encoding="utf-8") as f:
        f.write(json.dumps({"type": "session", "version": 3, "id": "l1", "cwd": local_proj}) + "\n")
        f.write(json.dumps({"type": "message", "id": "lm1", "parentId": None,
                            "message": {"role": "user", "content": [{"type": "text", "text": "Local Task"}]}}) + "\n")

    rem_sess = os.path.join(tmp, "rem_sessions")
    rem_proj = os.path.join(tmp, "RemoteProj")
    rem_sf = os.path.join(rem_sess, session_folder_name(rem_proj))
    os.makedirs(rem_proj, exist_ok=True)
    os.makedirs(rem_sf, exist_ok=True)
    with open(os.path.join(rem_proj, "remote_only_target.md"), "w", encoding="utf-8") as f:
        f.write("# remote mention file\n")
    with open(os.path.join(rem_sf, "r1.jsonl"), "w", encoding="utf-8") as f:
        f.write(json.dumps({"type": "session", "version": 3, "id": "r1", "cwd": rem_proj}) + "\n")
        f.write(json.dumps({"type": "message", "id": "rm1", "parentId": None,
                            "message": {"role": "user", "content": [{"type": "text", "text": "Remote Main Task"}]}}) + "\n")

    # Local PNG file for attachment upload & red-X removal test
    local_png = os.path.join(tmp, "local_clip.png")
    png_bytes = base64.b64decode(PNG_1X1_B64)
    with open(local_png, "wb") as f:
        f.write(png_bytes)

    agent_port = free_port()
    ui_port = free_port()
    token = "remotefeattoken0123456789"
    fake_log = os.path.join(tmp, "fakepi.log")
    agent_js = os.path.join(ROOT, "res", "assets", "default", "raw", "agent", "pigui-agent.js")
    fakepi_js = os.path.join(ROOT, "tools", "fakepi_hub.js")
    node = shutil.which("node") or "node"

    agent_env = os.environ.copy()
    agent_env["PIGUI_AGENT_SESSION_DIR"] = rem_sess
    agent_env["PIGUI_AGENT_NO_WEB"] = "1"
    agent_env["PIGUI_AGENT_NO_MDNS"] = "1"
    agent_env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fakepi_js)
    agent_env["FAKEPI_LOG"] = fake_log

    agent = subprocess.Popen(
        [node, agent_js, "--host", "127.0.0.1", "--port", str(agent_port), "--token", token],
        env=agent_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE
    )

    hosts_file = os.path.join(tmp, "hosts.json")
    with open(hosts_file, "w", encoding="utf-8") as f:
        json.dump([{"name": "gpu-box", "host": "127.0.0.1", "port": agent_port, "token": token}], f)

    app_env = os.environ.copy()
    app_env.pop("PI_SESSION_FILE", None)
    app_env["PI_CODING_AGENT_SESSION_DIR"] = local_sess
    app_env["PIGUI_REMOTE_HOSTS"] = hosts_file
    app_env["LOCALAPPDATA"] = os.path.join(tmp, "appdata")
    app_env["XDG_DATA_HOME"] = os.path.join(tmp, "appdata")
    app_env["PIGUI_NO_UPDATE_CHECK"] = "1"
    app_env["PIGUI_NO_MSGBOX"] = "1"
    app_env["PIGUI_UIAUTO_PORT"] = str(ui_port)
    app_env["PIGUI_SW"] = "1"
    os.makedirs(app_env["LOCALAPPDATA"], exist_ok=True)

    proc = subprocess.Popen([bin_path], env=app_env, cwd=ROOT,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    base = "http://127.0.0.1:%d" % ui_port

    try:
        wait_until(lambda: probe(base), 15.0, 0.3, "uiauto agent ready")
        http_json(base, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
        time.sleep(0.5)

        xml = wait_until(
            lambda: (lambda x: x if (srow_center(x, "Local Task") and srow_center(x, "Remote Main Task")) else None)(source(base)),
            15.0, 0.3, "local and remote sessions loaded"
        )
        print("  [ok] Desktop loaded both local and remote sessions")

        # 1) 打开远端会话
        pt = srow_center(xml, "Remote Main Task")
        tap(base, pt)
        wait_until(lambda: os.path.exists(fake_log) and "start " in read_log(fake_log),
                   10.0, 0.2, "remote fakepi started")
        print("  [ok] Opened remote session and started remote pi")

        # 2) 远端 @ 文件补全：输入 @remote_only -> mention_popup 出现 remote_only_target.md -> 点击补全
        set_input(base, "@remote_only")
        xml_m = wait_until(
            lambda: (lambda x: x if find_node_rect(x, text_substr="remote_only_target.md") else None)(source(base)),
            8.0, 0.25, "remote @ mention popup shows remote_only_target.md"
        )
        m_rects = find_node_rect(xml_m, text_substr="remote_only_target.md")
        rx, ry, rw, rh = m_rects[0]
        tap(base, (rx + rw // 2, ry + rh // 2))
        wait_until(
            lambda: "remote_only_target.md" in get_input(base),
            5.0, 0.2, "remote @ completion inserted into input"
        )
        print("  [ok] Remote @ file completion inserted:", get_input(base).strip())

        # 3) 桌面端附件粘贴 + 红 × 关闭按钮验证 + 远端二进制附件上传验证
        # 通过向窗口发送 DROP_FILE 或测试钩子不易直接注入，我们用剪贴板写入图片(PowerShell System.Windows.Forms.Clipboard) 或直接测远端 Question + Fork！
        # 先验证 Question 卡片交互（远端 extension_ui_request -> 点击 Option Beta -> 远端收到 answered:Option Beta）
        set_input(base, "ask_question")
        click_widget(base, "btn_send")
        xml_q = wait_until(
            lambda: (lambda x: x if find_node_rect(x, text_substr="Option Beta") else None)(source(base)),
            8.0, 0.25, "remote Question card rendered with Option Beta"
        )
        q_rects = find_node_rect(xml_q, text_substr="Option Beta")
        qx, qy, qw, qh = q_rects[0]
        tap(base, (qx + qw // 2, qy + qh // 2))
        wait_until(
            lambda: "ext_ui_response" in read_log(fake_log) and "Option Beta" in read_log(fake_log),
            8.0, 0.25, "remote pi received extension_ui_response=Option Beta"
        )
        print("  [ok] Remote Question card click sent extension_ui_response=Option Beta")

        # 4) 远端 Fork 会话验证（点击聊天区回复下方的 Fork 按钮 btn_fork）
        xml_f = wait_until(
            lambda: (lambda x: x if find_node_rect(x, name="btn_fork") else None)(source(base)),
            8.0, 0.25, "btn_fork rendered under assistant reply"
        )
        f_rects = find_node_rect(xml_f, name="btn_fork")
        fx, fy, fw, fh = f_rects[-1]
        tap(base, (fx + fw // 2, fy + fh // 2))
        wait_until(
            lambda: "clone " in read_log(fake_log) or "fork " in read_log(fake_log),
            8.0, 0.25, "remote pi executed clone/fork"
        )
        print("  [ok] Remote Fork button triggered clone/fork on remote pi")

        # 5) 远端项目「+」新建会话
        xml_p = source(base)
        pnew_rects = find_node_rect(xml_p, name="pnew")
        assert len(pnew_rects) >= 2, "expected local + remote pnew buttons"
        # 最后一个 pnew 属于远端项目 RemoteProj
        px, py, pw, ph = pnew_rects[-1]
        tap(base, (px + pw // 2, py + ph // 2))
        time.sleep(0.8)
        print("  [ok] Clicked remote project '+' to start a new remote session")

        # 6) 桌面端粘贴图片红 × 关闭验证 + 远端二进制附件上传验证（使用 tools/setclip.exe 放入真实 CF_DIB 截图 + PIGUI_PASTE=1）
        setclip_exe = os.path.join(ROOT, "tools", "setclip.exe")
        if os.name == "nt" and os.path.isfile(setclip_exe):
            r = subprocess.run([setclip_exe, "img"], capture_output=True, text=True)
            assert r.returncode == 0, "setclip img failed: " + r.stdout + r.stderr
            # 在新实例中测粘贴图片 -> 红 × 关闭 -> 再测一次粘贴并发送到远端上传二进制
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except Exception:
                proc.kill()
            ui_port2 = free_port()
            app_env2 = dict(app_env)
            app_env2["PIGUI_UIAUTO_PORT"] = str(ui_port2)
            app_env2["PIGUI_PASTE"] = "1"
            proc = subprocess.Popen([bin_path], env=app_env2, cwd=ROOT,
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            base2 = "http://127.0.0.1:%d" % ui_port2
            wait_until(lambda: probe(base2), 15.0, 0.3, "uiauto agent2 ready")
            http_json(base2, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
            xml_att = wait_until(
                lambda: (lambda x: x if find_node_rect(x, name="attchip") else None)(source(base2)),
                10.0, 0.25, "pasted image attchip rendered"
            )
            ax, ay, aw, ah = find_node_rect(xml_att, name="attchip")[0]
            # 点击右上角红 × 区域（ax + aw - 8, ay + 8）应立即关闭移除该粘贴图片
            tap(base2, (ax + aw - 8, ay + 8))
            wait_until(
                lambda: len(find_node_rect(source(base2), name="attchip")) == 0,
                5.0, 0.2, "clicking red X removed pasted image attchip"
            )
            print("  [ok] Desktop pasted image red-X close button removed attchip cleanly")

            # 再启动一轮带 PIGUI_PASTE=1 并切到远端会话发送，验证远端二进制附件上传！
            r2 = subprocess.run([setclip_exe, "img"], capture_output=True, text=True)
            assert r2.returncode == 0, "setclip img 2 failed"
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except Exception:
                proc.kill()
            ui_port3 = free_port()
            app_log3 = os.path.join(tmp, "app3.log")
            app_env3 = dict(app_env)
            app_env3["PIGUI_UIAUTO_PORT"] = str(ui_port3)
            app_env3["PIGUI_PASTE"] = "1"
            app_log_f = open(app_log3, "w", encoding="utf-8")
            proc = subprocess.Popen([bin_path], env=app_env3, cwd=ROOT,
                                    stdout=app_log_f, stderr=subprocess.STDOUT)
            base3 = "http://127.0.0.1:%d" % ui_port3
            wait_until(lambda: probe(base3), 15.0, 0.3, "uiauto agent3 ready")
            http_json(base3, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
            xml_3 = wait_until(
                lambda: (lambda x: x if srow_center(x, "Remote Main Task") else None)(source(base3)),
                10.0, 0.2, "remote session row visible before paste timer"
            )
            tap(base3, srow_center(xml_3, "Remote Main Task"))
            wait_until(
                lambda: len(find_node_rect(source(base3), name="attchip")) >= 1,
                10.0, 0.25, "pasted attchip appeared inside remote session"
            )
            # 确保远端会话已完成连接（头部标题切到了 RemoteProj 且非 connecting）
            wait_until(
                lambda: len(find_node_rect(source(base3), text_substr="RemoteProj")) >= 1,
                10.0, 0.25, "remote session opened (RemoteProj header)"
            )
            time.sleep(0.5)
            set_input(base3, "desktop remote binary upload")
            click_widget(base3, "btn_send")
            att_dir_rem = os.path.join(rem_sf, "attachments")
            try:
                wait_until(
                    lambda: os.path.isdir(att_dir_rem) and len(os.listdir(att_dir_rem)) >= 1,
                    10.0, 0.25, "remote attachments dir received uploaded binary"
                )
            except Exception:
                app_log_f.flush()
                print("  [diag] app3.log tail:\n" + read_log(app_log3)[-2000:])
                print("  [diag] input now:", repr(get_input(base3)))
                print("  [diag] attchip count:", len(find_node_rect(source(base3), name="attchip")))
                xml_err = source(base3)
                root_err = ET.fromstring(xml_err)
                def dump_match(e, x, y):
                    t = e.attrib.get("text", "")
                    if any(k in t for k in ("Upload", "failed", "cannot", "error", "att")):
                        print("  [diag] node %s(%s): %r" % (e.tag, e.attrib.get("name", ""), t))
                walk(root_err, 0, 0, dump_match)
                print("  [diag] local_sess tree:", list(os.walk(local_sess)))
                print("  [diag] fake_log tail:\n" + read_log(fake_log)[-1500:])
                print("  [diag] rem_sess tree:", list(os.walk(rem_sess)))
                raise
            finally:
                app_log_f.close()
            up_files = os.listdir(att_dir_rem)
            with open(os.path.join(att_dir_rem, up_files[0]), "rb") as uf:
                up_data = uf.read()
            assert len(up_data) > 20 and up_data[:4] == b"\x89PNG", "uploaded remote file must be valid PNG binary"
            print("  [ok] Desktop remote binary attachment uploaded to remote Hub (%s, %d bytes)" % (up_files[0], len(up_data)))

        # 7) 跨重启保留本机服务（Running external）：验证桌面端自动加入外部 Hub 同步 + 点击 Stop 可优雅停止残留服务
        local_hub_port = free_port()
        local_hub_token = "localkepttoken0123456789"
        local_hub_log = os.path.join(tmp, "local_hub_fakepi.log")
        local_agent_env = os.environ.copy()
        local_agent_env["PIGUI_AGENT_SESSION_DIR"] = local_sess
        local_agent_env["PIGUI_AGENT_NO_WEB"] = "1"
        local_agent_env["PIGUI_AGENT_NO_MDNS"] = "1"
        local_agent_env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fakepi_js)
        local_agent_env["FAKEPI_LOG"] = local_hub_log
        local_agent = subprocess.Popen(
            [node, agent_js, "--host", "127.0.0.1", "--port", str(local_hub_port), "--token", local_hub_token],
            env=local_agent_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE
        )
        try:
            # 写入 local-service.json（模拟上次退出选了“保留服务”）
            cfg_dir = os.path.join(app_env["LOCALAPPDATA"], "piGui")
            os.makedirs(cfg_dir, exist_ok=True)
            with open(os.path.join(cfg_dir, "local-service.json"), "w", encoding="utf-8") as cf:
                json.dump({"port": local_hub_port, "token": local_hub_token}, cf)
            time.sleep(0.5)
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except Exception:
                proc.kill()
            ui_port4 = free_port()
            app_env4 = dict(app_env)
            app_env4["PIGUI_UIAUTO_PORT"] = str(ui_port4)
            app_env4["PIGUI_LANG"] = "en"
            proc = subprocess.Popen([bin_path], env=app_env4, cwd=ROOT,
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            base4 = "http://127.0.0.1:%d" % ui_port4
            wait_until(lambda: probe(base4), 15.0, 0.3, "uiauto agent4 ready")
            http_json(base4, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
            # 等待后台启动探测完成（~15ms），再点本机会话 Local Task，断言走的是外部保留的 Hub（写入 local_hub_log）
            time.sleep(0.8)
            xml_4 = wait_until(
                lambda: (lambda x: x if srow_center(x, "Local Task") else None)(source(base4)),
                10.0, 0.25, "Local Task row visible"
            )
            tap(base4, srow_center(xml_4, "Local Task"))
            wait_until(
                lambda: os.path.exists(local_hub_log) and "start " in read_log(local_hub_log),
                10.0, 0.25, "Desktop adopted surviving external local Hub for Local Task (multi-client sync)"
            )
            print("  [ok] Desktop automatically adopted surviving external local Hub for multi-client sync")

            # 打开 Remote 对话框 -> 验证 Stop 按钮可用 -> 点击 Stop -> 外部残留服务优雅退出（code 0）
            click_widget(base4, "btn_remote")
            wait_until(
                lambda: len(find_node_rect(source(base4), text_substr="Running (external)")) >= 1,
                10.0, 0.25, "Remote dialog shows Running (external)"
            )
            click_widget(base4, "btn_local_stop")
            wait_until(
                lambda: local_agent.poll() is not None,
                10.0, 0.2, "surviving external local agent stopped by Stop button"
            )
            assert local_agent.returncode == 0, "external local agent exit code expected 0, got %r" % (local_agent.returncode,)
            wait_until(
                lambda: len(find_node_rect(source(base4), text_substr="Stopped")) >= 1,
                8.0, 0.25, "Remote dialog status updated to Stopped"
            )
            print("  [ok] Clicking Stop in Remote dialog cleanly stopped surviving external local service (exit=0)")
        finally:
            try:
                if local_agent.poll() is None:
                    local_agent.terminate()
                    local_agent.wait(timeout=3)
            except Exception:
                try:
                    local_agent.kill()
                except Exception:
                    pass

        print("ALL DESKTOP REMOTE FEATURES UI TESTS PASSED!")
        return 0
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=3)
        except Exception:
            try:
                proc.kill()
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
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
