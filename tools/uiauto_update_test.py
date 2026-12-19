#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""关于页升级入口 UI 自动化测试。

用本地 file:// 假 GitHub Release 数据（含当前平台假升级包）验证：
  1) 关于页新布局出现「版本与更新」卡片和「升级」按钮；
  2) 点击升级：后台检查 -> 下载 -> 解压准备，界面显示新版本并变为「重启并升级」；
  3) 关闭再打开关于页，已准备好的状态仍保留；
  4) 再次启动（假版本比当前旧）：提示已是最新版本，按钮变为「重新检查」。
不会真正点击「重启并升级」，避免替换测试用可执行文件。
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile
import xml.etree.ElementTree as ET
from pathlib import Path

from uiauto_switch_test import http_json, source, tap, wait_until, walk

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IS_WIN = os.name == "nt"


def node_center(xml_text, name):
    root = ET.fromstring(xml_text)
    found = []

    def fn(e, x, y):
        if e.attrib.get("name") != name:
            return
        w = int(e.attrib.get("w") or 0)
        h = int(e.attrib.get("h") or 0)
        found.append((x + w // 2, y + h // 2))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def make_fake_release(wd, version):
    if IS_WIN:
        asset_name = "piGui-%s-win-x64.zip" % version
        root_name = "piGui-%s-win-x64" % version
        exe_name = "pigui.exe"
    elif sys.platform == "darwin":
        asset_name = "piGui-%s-macos-arm64.tar.gz" % version
        root_name = "piGui-%s-macos-arm64" % version
        exe_name = "pigui"
    else:
        asset_name = "piGui-%s-linux-x64.tar.gz" % version
        root_name = "piGui-%s-linux-x64" % version
        exe_name = "pigui"
    payload = os.path.join(wd, "payload", root_name)
    os.makedirs(os.path.join(payload, "res"), exist_ok=True)
    with open(os.path.join(payload, exe_name), "wb") as f:
        f.write(b"fake-update-payload")
    with open(os.path.join(payload, "res", "marker.txt"), "w", encoding="utf-8") as f:
        f.write("updated")
    archive = os.path.join(wd, asset_name)
    if IS_WIN:
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as z:
            for base, _dirs, files in os.walk(os.path.join(wd, "payload")):
                for name in files:
                    full = os.path.join(base, name)
                    rel = os.path.relpath(full, os.path.join(wd, "payload"))
                    z.write(full, rel)
    else:
        with tarfile.open(archive, "w:gz") as t:
            t.add(os.path.join(wd, "payload", root_name), arcname=root_name)
    release = {
        "tag_name": "v%s" % version,
        "assets": [
            {
                "name": asset_name,
                "browser_download_url": Path(archive).resolve().as_uri(),
                "size": os.path.getsize(archive),
            }
        ],
    }
    release_path = os.path.join(wd, "release-%s.json" % version)
    with open(release_path, "w", encoding="utf-8") as f:
        json.dump(release, f)
    return Path(release_path).resolve().as_uri()


def elem_text(base, name):
    return str(http_json(base, "/wd/hub/session/8888/element/%s/text" % name).get("value", ""))


def run_app(args, env, base):
    app = subprocess.Popen([args.bin], env=env,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    wait_until(lambda: _probe(base), 15.0, 0.4, "自动化代理应答")
    http_json(base, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
    time.sleep(0.8)
    return app


def stop_app(app):
    try:
        app.terminate()
        app.wait(timeout=5)
    except Exception:
        try:
            app.kill()
        except Exception:
            pass


def _probe(base):
    try:
        http_json(base, "/wd/hub/status", tries=1)
        return True
    except Exception:
        return False


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if IS_WIN else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8006)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    if not os.path.isfile(args.bin):
        print("找不到可执行文件：%s" % args.bin)
        return 1
    wd = tempfile.mkdtemp(prefix="pigui_update_")
    log = os.path.join(wd, "pigui.log")
    appdata = os.path.join(wd, "appdata")
    base = "http://127.0.0.1:%d" % args.port
    fails = []

    def ok(m):
        print("  通过：" + m)

    def bad(m):
        fails.append(m)
        print("  失败：" + m)

    env = dict(os.environ)
    env.pop("PI_SESSION_FILE", None)
    if IS_WIN:
        env["LOCALAPPDATA"] = appdata
        state_dir = os.path.join(appdata, "piGui")
    else:
        env["XDG_DATA_HOME"] = appdata
        state_dir = os.path.join(appdata, "piGui")
    env["PIGUI_LOG"] = log
    env["PIGUI_NO_MSGBOX"] = "1"
    env["PIGUI_UIAUTO_PORT"] = str(args.port)
    env["PIGUI_REMOTE_HOSTS"] = os.path.join(wd, "hosts.json")
    env["PIGUI_API"] = ""
    env["PIGUI_LANG"] = "zh"

    app = None
    try:
        # 1) 有更新：检查 -> 下载 -> 准备就绪
        env["PIGUI_UPDATE_API_URL"] = make_fake_release(wd, "9.9.9")
        app = run_app(args, env, base)
        tap(base, wait_until(lambda: node_center(source(base), "btn_about"),
                             5.0, 0.25, "关于按钮"))
        wait_until(lambda: node_center(source(base), "btn_upgrade"),
                   5.0, 0.25, "关于页升级卡片")
        if "版本与更新" in source(base) or "Version & updates" in source(base):
            ok("关于页显示「版本与更新」卡片和升级按钮")
        else:
            bad("关于页没有显示新的版本与更新卡片")
        tap(base, node_center(source(base), "btn_upgrade"))
        wait_until(lambda: ("重启并升级" in elem_text(base, "btn_upgrade") or
                            "Restart & upgrade" in elem_text(base, "btn_upgrade")),
                   25.0, 0.3, "升级包准备完成并出现重启按钮")
        status = elem_text(base, "lb_update_status")
        if "9.9.9" in status:
            ok("点击升级后检查/下载/解压成功，状态显示新版本 v9.9.9")
        else:
            bad("升级准备完成但状态没有显示 9.9.9：%r" % (status,))
        if os.path.exists(os.path.join(state_dir, "updates", "staging")):
            ok("升级包已下载并解压到状态目录 updates/staging")
        else:
            bad("没有找到下载并解压的升级包目录")
        # 关闭再打开，状态保持 ready
        tap(base, node_center(source(base), "btn_ok"))
        wait_until(lambda: node_center(source(base), "btn_about"),
                   5.0, 0.25, "关闭关于框")
        tap(base, node_center(source(base), "btn_about"))
        wait_until(lambda: ("重启并升级" in elem_text(base, "btn_upgrade") or
                            "Restart & upgrade" in elem_text(base, "btn_upgrade")),
                   5.0, 0.3, "重新打开关于页保持升级就绪状态")
        ok("重新打开关于页仍显示「重启并升级」")
        tap(base, node_center(source(base), "btn_ok"))
        stop_app(app)
        app = None

        # 2) 已是最新：假 release 版本比当前低/相同
        env["PIGUI_UPDATE_API_URL"] = make_fake_release(wd, "0.0.1")
        app = run_app(args, env, base)
        tap(base, wait_until(lambda: node_center(source(base), "btn_about"),
                             5.0, 0.25, "关于按钮"))
        wait_until(lambda: node_center(source(base), "btn_upgrade"),
                   5.0, 0.25, "关于页升级卡片")
        tap(base, node_center(source(base), "btn_upgrade"))
        wait_until(lambda: ("重新检查" in elem_text(base, "btn_upgrade") or
                            "Check again" in elem_text(base, "btn_upgrade")),
                   15.0, 0.3, "已是最新版本状态")
        status = elem_text(base, "lb_update_status")
        if ("最新" in status) or ("up to date" in status.lower()):
            ok("旧版本不会下载，提示已是最新版本")
        else:
            bad("已是最新状态文案不符合预期：%r" % (status,))
        stop_app(app)
        app = None

        # 3) 获取版本失败：显示错误并保留重试，进程不能崩溃
        env["PIGUI_UPDATE_API_URL"] = Path(os.path.join(wd, "missing-release.json")).resolve().as_uri()
        app = run_app(args, env, base)
        tap(base, wait_until(lambda: node_center(source(base), "btn_about"),
                             5.0, 0.25, "关于按钮"))
        wait_until(lambda: node_center(source(base), "btn_upgrade"),
                   5.0, 0.25, "关于页升级卡片")
        tap(base, node_center(source(base), "btn_upgrade"))
        wait_until(lambda: ("重试" in elem_text(base, "btn_upgrade") or
                            "Retry" in elem_text(base, "btn_upgrade")),
                   15.0, 0.3, "获取版本失败后的重试按钮")
        status = elem_text(base, "lb_update_status")
        if app.poll() is None and (("失败" in status) or ("failed" in status.lower())):
            ok("获取新版本失败时只显示错误并保留重试，程序不会崩溃退出")
        else:
            bad("获取新版本失败处理异常：poll=%r status=%r" % (app.poll(), status))
    except AssertionError as e:
        bad(str(e))
    except Exception as e:
        bad("异常：%s" % e)
    finally:
        if app is not None:
            stop_app(app)
        if fails:
            print("--- pigui.log ---")
            try:
                with open(log, encoding="utf-8", errors="replace") as f:
                    print(f.read()[-2000:])
            except Exception:
                pass
        shutil.rmtree(wd, ignore_errors=True)

    if fails:
        print("\n结论：%d 项失败：%s" % (len(fails), "；".join(fails)))
        return 1
    print("\n结论：关于页升级 UI 自动化测试全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
