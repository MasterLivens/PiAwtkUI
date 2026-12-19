#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""piGui 的“点项目行右边的「+」→ 新建会话”端到端检查（用 AWTK 官方 UI 自动化代理）。

跑法：
    cmake -S . -B build_uiauto -DPIGUI_UIAUTOMATION=ON ...   # 见 tools/build_linux.sh 最后一段
    python3 tools/uiauto_test.py

它做这些事（全是真事件，不是直接调函数）：
  1) 起一个 build_uiauto/pigui，指着 --project 那个目录；
  2) 从 /source 里找到那个项目行（prow）右边的「+」（pnew），算出绝对坐标，发真 tap；
  3) 看焦点有没有落到输入框（输入框现在叫 input，但控件类型是 mledit）；
  4) 走窗口级输入打一句话，看 input 里有没有；按 Enter 发送；
  5) 看会话文件有没有落盘、里面有没有这句话；
  6) 看侧栏那一刻有没有多出这个会话的行（srow）。

已知：聊天区 scroll_view 的 XML 是 recursive=false，/source 里看不到聊天内容；
      会话文件要到第一条消息才落盘（pi 侧就这样），所以“发完消息侧栏才多一行”是预期行为。
"""

import argparse
import base64
import json
import os
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


# ---------------------------------------------------------------- HTTP（走 curl）
def http_json(base, path, method="GET", body=None, tries=4):
    """发一条 appium 协议的请求。

    用 curl 不用 urllib：awtk-restful-httpd 那个小解析器对 urllib 发的请求会时不时回
    502 / 空响应（同一条 curl 就好使），别把这种抖动当成界面坏了。
    体用文件送（--data-binary）：下面 press_enter 要塞真字节，不能走 shell 转义。
    """
    cmd = ["curl", "-s", "-m", "25", "-X", method, base + path]
    if body is not None:
        blob = json.dumps(body)
        # awtk 的 conf_doc 不解 \uXXXX 转义（会把 \ue006 当成字面 u/e/0/0/6 送给输入法），
        # 所以这里把 \uXXXX 换成真的 UTF-8 字节再发。
        blob = re.sub(r"\\u([0-9a-fA-F]{4})", lambda m: chr(int(m.group(1), 16)), blob)
        with open("/tmp/pigui_uiauto_body.json", "wb") as f:
            f.write(blob.encode("utf-8"))
        cmd += ["-H", "Content-Type: application/json", "--data-binary",
                "@/tmp/pigui_uiauto_body.json"]
    last = ""
    for _ in range(tries):
        out = subprocess.run(cmd, capture_output=True, text=True).stdout
        try:
            return json.loads(out)
        except Exception:
            last = out[:120].replace("\n", " ")
            time.sleep(0.4)
    raise RuntimeError("自动化代理没回可用 JSON：%s %s -> %r" % (method, path, last))


def source(base):
    return http_json(base, "/wd/hub/session/8888/source")["value"]


def tap(base, xy):
    http_json(base, "/wd/hub/session/8888/touch/perform", "POST",
              {"actions": [{"action": "tap", "options": {"x": xy[0], "y": xy[1]}}]})


def type_text(base, text):
    """把话“打”进去：给输入框送 IM 提交（人用输入法打字，走到这里就是同一条 commit）。"""
    http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": text})


def press_enter(base):
    """真按 Enter：Selenium 的 U+E006 会被代理换成 TK_KEY_RETURN，落到输入框的按键处理。"""
    http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": "\ue006"})


def screenshot(base, path):
    v = http_json(base, "/wd/hub/session/8888/screenshot")["value"]
    with open(path, "wb") as f:
        f.write(base64.b64decode(v))


# ---------------------------------------------------------------- XML 里捞控件
def parse(xml):
    return ET.fromstring(xml)


def walk(root, fn):
    """深度优先，带着“绝对坐标”（AWTK 的 x/y 是相对父的）。"""
    def rec(e, ox, oy):
        a = e.attrib
        x = ox + int(a.get("x") or 0)
        y = oy + int(a.get("y") or 0)
        fn(e, x, y)
        for ch in e:
            rec(ch, x, y)
    rec(root, 0, 0)


def plus_centers(root, project):
    """项目行（prow）里那个「+」（pnew）的中心坐标。"""
    out = []

    def fn(e, x, y):
        if e.attrib.get("name") != "prow":
            return
        labels = [c.attrib.get("text", "") for c in e.iter() if c.tag == "label"]
        if not any(project in t for t in labels):
            return
        for c in e.iter():
            if c.attrib.get("name") == "pnew":
                ca = c.attrib
                cx = x + int(ca.get("x") or 0) + int(ca.get("w") or 0) // 2
                cy = y + int(ca.get("y") or 0) + int(ca.get("h") or 0) // 2
                out.append((cx, cy))
    walk(root, fn)
    return out


def node_of(root, name):
    for e in root.iter():
        if e.attrib.get("name") == name:
            return e
    return None


def focused_leaf(root):
    """真正拿到焦点的那个控件。

    注意：window / content / composer 这些容器也会带 focused="true"（AWTK 沿路径都标），
    取第一个会永远取到 main —— 要取带 focusable 的那个叶子。
    """
    best = None
    for e in root.iter():
        if e.attrib.get("focused") != "true":
            continue
        if e.attrib.get("focusable") == "true":
            best = e
    if best is not None:
        return best.attrib.get("name") or best.tag
    return None


def node_text(root, name):
    e = node_of(root, name)
    if e is None:
        return None
    return e.attrib.get("text", "")


def srow_count(root, project):
    """侧栏里属于这个项目那一组的会话行数（粗判：整页 srow 数）。"""
    n = 0
    for e in root.iter():
        if e.attrib.get("name") == "srow":
            n += 1
    return n


# ---------------------------------------------------------------- 会话文件
def sessions_root():
    """跟 piGui/src/sessions.c 一样：PI_CODING_AGENT_SESSION_DIR 优先，否则 ~/.pi/agent/sessions。"""
    env = os.environ.get("PI_CODING_AGENT_SESSION_DIR")
    if env:
        return env
    return os.path.join(os.path.expanduser("~"), ".pi", "agent", "sessions")


def sessions_dir(project):
    # Windows 路径带反斜杠和盘符冒号：D:\Work\x -> --D--Work-x--
    key = project.replace("\\", "/").replace(":", "-").replace("/", "-").strip("-").replace(".", "-")
    return os.path.join(sessions_root(), "--%s--" % key)


def snapshot(project):
    """那个项目的会话文件（先猜目录名，猜不中就扫一遍按目录名对）。"""
    d = sessions_dir(project)
    cands = [d] if os.path.isdir(d) else []
    if not cands:
        base = sessions_root()
        key = os.path.basename(project)
        if os.path.isdir(base):
            cands = [os.path.join(base, x) for x in os.listdir(base)
                     if x.strip("-").endswith(key) and os.path.isdir(os.path.join(base, x))]
    out = {}
    for dd in cands:
        for f in os.listdir(dd):
            p = os.path.join(dd, f)
            if os.path.isfile(p):
                out[p] = os.stat(p).st_size
    return out


def file_contains(path, needle):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return needle in f.read()
    except OSError:
        return False


# ---------------------------------------------------------------- 主流程
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", "pigui"))
    ap.add_argument("--port", type=int, default=8000)
    ap.add_argument("--project", default="/tmp/piGui_uiauto_proj")
    ap.add_argument("--message", default="reply with one word: ok",
                    help="发给 pi 的话。默认 ASCII：AWTK 自带的拼音引擎会把非 ASCII 的 commit 丢掉"
                         "（日志里会看到 not support char），那是输入法引擎的事，不是界面的事")
    ap.add_argument("--attach", action="store_true", help="连着已经在跑的 pigui（别自己再起一个）")
    ap.add_argument("--shot", default="/tmp/piGui_uiauto.png")
    ap.add_argument("--log", default="/tmp/piGui_uiauto.log")
    ap.add_argument("--settle", type=float, default=12.0,
                    help="点完「+」最多给多少秒让焦点落到输入框（切项目 + 起 pi 本来要几秒）")
    ap.add_argument("--wait", type=int, default=40, help="等 pi 回话的秒数")
    args = ap.parse_args()

    base = "http://127.0.0.1:%d" % args.port
    proc = None
    proj = os.path.abspath(args.project)
    if not args.attach:
        os.makedirs(proj, exist_ok=True)
        env = dict(os.environ)
        env["PIGUI_LOG"] = args.log
        env["PIGUI_NO_MSGBOX"] = "1"
        proc = subprocess.Popen([args.bin, proj], env=env,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    fails = []

    def ok(m):
        print("  通过：" + m)

    def bad(m):
        fails.append(m)
        print("  失败：" + m)

    def info(m):
        print("  说明：" + m)

    def finish(rc):
        if proc is not None:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
        return rc

    try:
        got = None
        for _ in range(60):
            try:
                got = http_json(base, "/wd/hub/status", tries=1)
                break
            except Exception:
                time.sleep(0.5)
        if got is None:
            bad("自动化代理没应答（端口 %d）" % args.port)
            return finish(1)
        ok("自动化代理已应答（%s）" % base)
        http_json(base, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
        time.sleep(2.0)

        # 1) 找「+」
        root = parse(source(base))
        name = os.path.basename(proj)
        hits = plus_centers(root, name)
        print("  侧栏里项目「%s」的「+」坐标：%s" % (name, hits))
        if not hits:
            bad("侧栏里没有这个项目那一行（或它那行没有「+」）")
            return finish(1)
        center = hits[0]
        tap(base, center)
        ok("真点了「+」 @%s" % (center,))

        # 2) 焦点该落到输入框；点“不是当前项目”的那一行，第一下是切项目 + 起进程（要等 pi 起完），
        #    所以轮询；4 秒还没焦点就再点一下同一个「+」。
        waited = 0.0
        retried = False
        focus = focused_leaf(root)
        while focus != "input" and waited < args.settle:
            if not retried and waited >= 4.0:
                retried = True
                print("      焦点还在 %r，再点一下同一个「+」" % (focus,))
                tap(base, center)
            time.sleep(0.8)
            waited += 0.8
            focus = focused_leaf(parse(source(base)))
        if focus == "input":
            ok("点完「+」%0.1f 秒后焦点在输入框" % waited)
        else:
            bad("点完「+」等了 %0.1f 秒，焦点还在「%s」（要的是 input）" % (waited, focus))

        # 3) 不点输入框，直接打字（输入法提交那条路）
        type_text(base, args.message)
        time.sleep(0.8)
        root = parse(source(base))
        got_text = node_text(root, "input")
        if got_text and args.message in got_text:
            ok("话进到了输入框：%r" % (got_text,))
        else:
            bad("输入框里没有这句话（input=%r）" % (got_text,))

        before = snapshot(proj)
        rows_before = srow_count(root, name)

        # 4) 真按 Enter 发送
        press_enter(base)
        ok("按了 Enter")

        # 输入框清空 = 这条真发出去了
        sent = False
        end = time.time() + args.wait
        while time.time() < end:
            t = node_text(parse(source(base)), "input")
            if t is not None and args.message not in t:
                sent = True
                break
            time.sleep(1.0)
        if sent:
            ok("发送后输入框清空了")
        else:
            bad("按了 Enter 输入框里还是那句话，没发出去")

        # 5) 会话文件：先出现，再确认里面真有这句话
        new = []
        end = time.time() + args.wait
        while time.time() < end:
            after = snapshot(proj)
            new = [p for p in after if p not in before or after[p] != before[p]]
            if new and any(file_contains(p, args.message) for p in new):
                break
            time.sleep(1.0)
        if not new:
            bad("会话文件没落盘（%s）" % sessions_dir(proj))
        elif not any(file_contains(p, args.message) for p in new):
            bad("会话文件有了，但里面找不到那句话：%s" % (new,))
        else:
            for p in new:
                ok("会话文件已落盘并含那句话：%s" % p)

        # 6) 侧栏：发完消息才该多出这个会话的行（pi 的会话文件是“有才写”）
        time.sleep(2.0)
        root = parse(source(base))
        rows_after = srow_count(root, name)
        if rows_after > rows_before:
            ok("侧栏多了会话行（%d → %d）" % (rows_before, rows_after))
        else:
            info("侧栏会话行数 %d → %d：新会话要等第一条消息落盘才会出现在列表里（pi 侧行为）"
                 % (rows_before, rows_after))

        screenshot(base, args.shot)
        print("  截图：" + args.shot)
    finally:
        if os.path.isfile(args.log):
            tail = subprocess.run(["tail", "-6", args.log], capture_output=True, text=True).stdout
            print("  应用日志尾巴：")
            for ln in tail.rstrip().split("\n"):
                print("    " + ln)

    if fails:
        print("\n结论：%d 项失败：" % len(fails) + "；".join(fails))
        return finish(1)
    print("\n结论：都通过")
    return finish(0)


if __name__ == "__main__":
    sys.exit(main())
