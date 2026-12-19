#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""输入框 @ 文件补全的 UI 自动化测试（AWTK appium 协议 + tools/fakepi_switch.js）。

覆盖：
  1) 输入 @ 弹出项目顶层文件/目录（目录带 /）；
  2) 继续输入过滤（@src/ap -> src/app.c），Enter 选中插入 "@src/app.c "；
  3) Tab 也能确认补全（@README -> @README.md ）；
  4) 目录补全后弹层继续保留并可补全子文件（@src/ -> 再输 ap）；
  5) 带空格路径自动用 @"..." 包起来（@"my docs/ -> @"my docs/a b.md" ）。
"""
import argparse
import os
import shutil
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

from uiauto_switch_test import App, http_json, source, tap, wait_until, walk

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

KEY_TAB = "\ue004"
KEY_RETURN = "\ue006"
KEY_DOWN = "\ue015"


def touch(path, text="x"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def node_center(xml_text, name):
    root = ET.fromstring(xml_text)
    found = []

    def fn(e, x, y):
        if e.attrib.get("name") == name:
            w = int(e.attrib.get("w") or 0)
            h = int(e.attrib.get("h") or 0)
            found.append((x + w // 2, y + h // 2))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def popup_items(xml_text):
    root = ET.fromstring(xml_text)
    popup = None
    for e in root.iter():
        if e.attrib.get("name") == "mention_popup":
            popup = e
            break
    if popup is None or popup.attrib.get("visible") == "false":
        return []
    return [
        c.attrib.get("text", "")
        for c in popup.iter()
        if c.attrib.get("name") == "mitem"
    ]


def mitem_center(xml_text, want):
    root = ET.fromstring(xml_text)
    found = []

    def fn(e, x, y):
        if e.attrib.get("name") == "mitem" and e.attrib.get("text", "") == want:
            w = int(e.attrib.get("w") or 0)
            h = int(e.attrib.get("h") or 0)
            found.append((x + w // 2, y + h // 2))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def input_text(base):
    return http_json(base, "/wd/hub/session/8888/element/input/text")["value"]


def type_text(base, text):
    return http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": text})


def clear_input(base):
    return http_json(base, "/wd/hub/session/8888/element/input/clear", "POST", {})


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8002)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1

    workdir = tempfile.mkdtemp(prefix="pigui_mention_")
    sessions_root = os.path.join(workdir, "sessions")
    project = os.path.join(workdir, "proj")
    os.makedirs(sessions_root, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    fake_log = os.path.join(workdir, "fakepi.log")
    touch(os.path.join(project, "README.md"), "# readme")
    touch(os.path.join(project, "src", "app.c"), "int main(){}")
    touch(os.path.join(project, "src", "main.c"), "int main(){}")
    touch(os.path.join(project, "src", "util", "foo.c"), "void foo(){}")
    touch(os.path.join(project, "docs", "guide.md"), "# guide")
    touch(os.path.join(project, "my docs", "a b.md"), "hello")

    app = App(args, workdir, sessions_root, project, fake_log)
    fails = []

    def ok(m):
        print("  通过：" + m)

    def bad(m):
        fails.append(m)
        print("  失败：" + m)

    try:
        app.wait_ready()
        src = source(app.base)
        pos = node_center(src, "input")
        if pos is None:
            bad("没找到输入框")
            return 1
        tap(app.base, pos)
        time.sleep(0.3)
        clear_input(app.base)
        time.sleep(0.2)

        # 1) 输入 @ 弹出顶层目录
        type_text(app.base, "@")
        items = wait_until(lambda: popup_items(source(app.base)), 6.0, 0.25, "@ 弹层")
        print("  顶层候选：%r" % (items[:8],))
        if any(x in items for x in ("src/", "docs/")):
            ok("@ 弹出项目顶层目录")
        else:
            bad("@ 弹层里没有顶层目录：%r" % (items,))
        if any(x.startswith("src/") and x != "src/" for x in items):
            bad("空查询不应列出嵌套文件：%r" % (items,))

        # 2) 过滤并 Enter 选中
        type_text(app.base, "src/ap")
        wait_until(lambda: any(x == "src/app.c" for x in popup_items(source(app.base))),
                   5.0, 0.25, "过滤到 src/app.c")
        ok("继续输入 @src/ap 过滤到 src/app.c")
        # 先按一下 Down 再按 Enter，验证上下键不会崩溃/仍能选中唯一项
        type_text(app.base, KEY_DOWN)
        type_text(app.base, KEY_RETURN)
        wait_until(lambda: input_text(app.base) == "@src/app.c ",
                   5.0, 0.25, "Enter 插入 @src/app.c")
        ok("Enter 选中后插入 @src/app.c ")

        # 3) Tab 确认
        clear_input(app.base)
        time.sleep(0.2)
        type_text(app.base, "@README")
        wait_until(lambda: any(x == "README.md" for x in popup_items(source(app.base))),
                   5.0, 0.25, "过滤到 README.md")
        type_text(app.base, KEY_TAB)
        wait_until(lambda: input_text(app.base) == "@README.md ",
                   5.0, 0.25, "Tab 插入 @README.md")
        ok("Tab 选中后插入 @README.md ")

        # 4) 目录补全后继续补全子文件
        clear_input(app.base)
        time.sleep(0.2)
        type_text(app.base, "@sr")
        wait_until(lambda: any(x == "src/" for x in popup_items(source(app.base))),
                   5.0, 0.25, "过滤到 src 目录")
        type_text(app.base, KEY_RETURN)
        wait_until(lambda: input_text(app.base) == "@src/",
                   5.0, 0.25, "选中目录插入 @src/")
        wait_until(lambda: any(x == "src/app.c" for x in popup_items(source(app.base))),
                   5.0, 0.25, "目录补全后继续列出子文件")
        type_text(app.base, "ap")
        wait_until(lambda: any(x == "src/app.c" for x in popup_items(source(app.base))),
                   5.0, 0.25, "继续过滤 src/app.c")
        type_text(app.base, KEY_RETURN)
        wait_until(lambda: input_text(app.base) == "@src/app.c ",
                   5.0, 0.25, "子文件插入 @src/app.c")
        ok("目录补全后保留弹层并可继续补全子文件")

        # 5) 带空格路径用引号
        clear_input(app.base)
        time.sleep(0.2)
        type_text(app.base, '@"my docs/')
        wait_until(lambda: any(x == "my docs/a b.md" for x in popup_items(source(app.base))),
                   5.0, 0.25, "引号路径过滤到 my docs/a b.md")
        type_text(app.base, KEY_RETURN)
        wait_until(lambda: input_text(app.base) == '@"my docs/a b.md" ',
                   5.0, 0.25, "带空格路径插入引号形式")
        ok('带空格路径插入 @"my docs/a b.md" ')

        # 6) 鼠标点候选行也能选中
        clear_input(app.base)
        time.sleep(0.2)
        type_text(app.base, "@")
        wait_until(lambda: any(x == "docs/" for x in popup_items(source(app.base))),
                   5.0, 0.25, "等待 docs/ 候选")
        pos = wait_until(lambda: mitem_center(source(app.base), "docs/"),
                         5.0, 0.25, "docs/ 候选坐标")
        tap(app.base, pos)
        wait_until(lambda: input_text(app.base) == "@docs/",
                   5.0, 0.25, "点击候选插入 @docs/")
        wait_until(lambda: any(x == "docs/guide.md" for x in popup_items(source(app.base))),
                   5.0, 0.25, "点击目录后继续列出子文件")
        ok("鼠标点击候选行也能插入目录并继续补全")
    except AssertionError as e:
        bad(str(e))
    except Exception as e:
        bad("异常：%s" % e)
    finally:
        app.close()
        shutil.rmtree(workdir, ignore_errors=True)

    if fails:
        print("\n结论：%d 项失败：%s" % (len(fails), "；".join(fails)))
        return 1
    print("\n结论：@ 文件补全 UI 自动化全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
