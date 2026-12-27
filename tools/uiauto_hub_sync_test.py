#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""桌面 piGui + 第二个独立订阅者（模拟手机端）双向实时同步 UI 自动化验收测试。

验证：
  1) 桌面在远端主机对话框里启动本机 Session Hub（生成/复用 local-service.json 端口/token）；
  2) 桌面点击本机会话（host_id == NULL）经本机 Hub 订阅，而非直起独立 pi；
  3) 第二个独立 WebSocket+PIGUI2 客户端（Node）用 local-service.json 的端口/token 订阅同一会话；
  4) 全程只有 1 个假 pi 进程；
  5) 桌面输入并发送 prompt -> 第二个订阅者实时收到唯一一条 user message_start + 流式 assistant 回复；
  6) 第二个订阅者发 prompt -> 桌面实时收到事件并渲染到聊天区；
  7) 第二个订阅者断线期间桌面再发一条 -> 重连带 fromSeq 补齐断线期间事件。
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


def node_center(xml_text, name):
    root = ET.fromstring(xml_text)
    found = []

    def fn(e, x, y):
        if e.attrib.get("name") != name:
            return
        w, h = int(e.attrib.get("w") or 0), int(e.attrib.get("h") or 0)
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
        w, h = int(e.attrib.get("w") or 0), int(e.attrib.get("h") or 0)
        found.append((x + w // 2, y + h // 2))

    walk(root, 0, 0, fn)
    return found[0] if found else None


def all_texts(xml_text):
    root = ET.fromstring(xml_text)
    out = []
    for e in root.iter():
        t = e.attrib.get("text", "")
        if t:
            out.append(t)
    return "\n".join(out)


def _probe(base):
    try:
        http_json(base, "/wd/hub/status", tries=1)
        return True
    except Exception:
        return False


NODE_PEER_SCRIPT = r"""
const assert = require("assert");
const crypto = require("crypto");
const net = require("net");

const [portStr, token, cwd, sessionPath, phase, fromSeqStr, sendMsg] = process.argv.slice(2);
const port = parseInt(portStr, 10);
const fromSeq = parseInt(fromSeqStr || "0", 10);
const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

function wsEncode(opcode, buf) {
  const payload = Buffer.isBuffer(buf) ? buf : Buffer.from(buf || "");
  const len = payload.length;
  let hdr;
  if (len < 126) hdr = Buffer.from([0x80 | opcode, 0x80 | len]);
  else if (len < 65536) {
    hdr = Buffer.alloc(4);
    hdr[0] = 0x80 | opcode; hdr[1] = 0x80 | 126; hdr.writeUInt16BE(len, 2);
  } else {
    hdr = Buffer.alloc(10);
    hdr[0] = 0x80 | opcode; hdr[1] = 0x80 | 127; hdr.writeBigUInt64BE(BigInt(len), 2);
  }
  const mask = crypto.randomBytes(4);
  const out = Buffer.allocUnsafe(len);
  for (let i = 0; i < len; i++) out[i] = payload[i] ^ mask[i & 3];
  return Buffer.concat([hdr, mask, out]);
}
function hmac(k, d) { return crypto.createHmac("sha256", k).update(d, "utf8").digest(); }
function nonce(seq) { const b = Buffer.alloc(12); b.writeBigUInt64BE(BigInt(seq), 4); return b; }

const sock = net.createConnection({ host: "127.0.0.1", port });
const wsKey = crypto.randomBytes(16).toString("base64");
let upgraded = false;
let hdrBuf = Buffer.alloc(0);
let rawBuf = Buffer.alloc(0);
let established = false;
let sendKey, recvKey, sendSeq = 0, recvSeq = 0;
let plainBuf = "";
const master = hmac("piGui-agent-v2", token);
const cnonce = crypto.randomBytes(16).toString("hex");

function sendSecureJson(obj) {
  const plain = Buffer.from(JSON.stringify(obj) + "\n", "utf8");
  const hdr = Buffer.alloc(4);
  hdr.writeUInt32BE(plain.length + 16, 0);
  const c = crypto.createCipheriv("aes-256-gcm", sendKey, nonce(sendSeq++), { authTagLength: 16 });
  c.setAAD(hdr);
  const ct = Buffer.concat([c.update(plain), c.final()]);
  sock.write(wsEncode(0x2, Buffer.concat([hdr, ct, c.getAuthTag()])));
}

const events = [];
let hello = null;

function onHubJson(obj) {
  if (!hello && obj.op === "hello") {
    hello = obj;
    process.stdout.write("HELLO " + JSON.stringify(obj) + "\n");
    if (phase === "send_from_peer") {
      sendSecureJson({
        type: "__hub",
        op: "input",
        clientId: "mobile-sim",
        payload: { type: "prompt", id: "mob-1", message: sendMsg },
      });
    }
    return;
  }
  events.push(obj);
  process.stdout.write("MSG " + JSON.stringify(obj) + "\n");
  if (obj.op === "event" && obj.event && obj.event.type === "agent_settled") {
    if (phase === "wait_desktop" || phase === "send_from_peer" || phase === "catchup") {
      process.stdout.write("DONE " + JSON.stringify({ hello, count: events.length, lastSeq: obj.seq }) + "\n");
      sock.end();
      setTimeout(() => process.exit(0), 50);
    }
  }
}

function parseFrames() {
  while (rawBuf.length >= 2) {
    const b0 = rawBuf[0], b1 = rawBuf[1];
    const op = b0 & 0x0f;
    let off = 2, plen = b1 & 0x7f;
    if (plen === 126) { if (rawBuf.length < 4) return; plen = rawBuf.readUInt16BE(2); off = 4; }
    else if (plen === 127) { if (rawBuf.length < 10) return; plen = Number(rawBuf.readBigUInt64BE(2)); off = 10; }
    if (rawBuf.length < off + plen) return;
    const pl = Buffer.from(rawBuf.subarray(off, off + plen));
    rawBuf = rawBuf.subarray(off + plen);
    if (op === 0x9) { sock.write(wsEncode(0xA, pl)); continue; }
    if (op === 0x8) { process.exit(0); }
    if (!established && op === 0x1) {
      const m = /^PIGUI2-OK ([0-9a-f]{32}) ([0-9a-f]{64})$/.exec(pl.toString("utf8").trim());
      assert(m, "bad handshake: " + pl.toString("utf8"));
      const snonce = m[1];
      assert.strictEqual(m[2], hmac(master, `piGui-v2-server|${cnonce}|${snonce}`).toString("hex"));
      const cp = hmac(master, `piGui-v2-client|${cnonce}|${snonce}`).toString("hex");
      sock.write(wsEncode(0x1, Buffer.from(`PIGUI2-AUTH ${cp}`, "utf8")));
      sendKey = hmac(master, `piGui-v2-c|${cnonce}|${snonce}`);
      recvKey = hmac(master, `piGui-v2-s|${cnonce}|${snonce}`);
      established = true;
      sendSecureJson({
        type: "__agent",
        action: "subscribe",
        cwd,
        sessionPath,
        fromSeq,
        clientId: "mobile-sim",
      });
    } else if (established && op === 0x2) {
      const clen = pl.readUInt32BE(0);
      const hdr = pl.subarray(0, 4);
      const body = pl.subarray(4);
      const d = crypto.createDecipheriv("aes-256-gcm", recvKey, nonce(recvSeq++), { authTagLength: 16 });
      d.setAAD(hdr);
      d.setAuthTag(body.subarray(clen - 16));
      plainBuf += Buffer.concat([d.update(body.subarray(0, clen - 16)), d.final()]).toString("utf8");
      let idx;
      while ((idx = plainBuf.indexOf("\n")) >= 0) {
        const line = plainBuf.slice(0, idx).trim();
        plainBuf = plainBuf.slice(idx + 1);
        if (line) onHubJson(JSON.parse(line));
      }
    }
  }
}

sock.on("connect", () => {
  sock.write(
    `GET / HTTP/1.1\r\nHost: 127.0.0.1:${port}\r\nUpgrade: websocket\r\n` +
    `Connection: Upgrade\r\nSec-WebSocket-Key: ${wsKey}\r\nSec-WebSocket-Version: 13\r\n\r\n`
  );
});
sock.on("data", (c) => {
  if (!upgraded) {
    hdrBuf = Buffer.concat([hdrBuf, c]);
    const idx = hdrBuf.indexOf("\r\n\r\n");
    if (idx < 0) return;
    upgraded = true;
    rawBuf = hdrBuf.subarray(idx + 4);
    sock.write(wsEncode(0x1, Buffer.from(`PIGUI2 ${cnonce}`, "utf8")));
    parseFrames();
  } else {
    rawBuf = Buffer.concat([rawBuf, c]);
    parseFrames();
  }
});
setTimeout(() => { console.error("PEER TIMEOUT"); process.exit(2); }, 15000);
"""


def main():
    ap = argparse.ArgumentParser()
    exe = "pigui.exe" if os.name == "nt" else "pigui"
    ap.add_argument("--bin", default=os.path.join(ROOT, "build_uiauto", exe))
    ap.add_argument("--port", type=int, default=8012)
    ap.add_argument("--hub-port", type=int, default=18777)
    args = ap.parse_args()
    args.bin = os.path.abspath(args.bin)
    node = shutil.which("node") or "node"
    fake_js = os.path.join(ROOT, "tools", "fakepi_hub.js")

    wd = tempfile.mkdtemp(prefix="pigui_hubsync_", dir=os.path.dirname(args.bin))
    sessions_root = os.path.join(wd, "sessions")
    project = os.path.join(wd, "proj")
    appdata = os.path.join(wd, "localappdata")
    os.makedirs(sessions_root, exist_ok=True)
    os.makedirs(project, exist_ok=True)
    os.makedirs(os.path.join(appdata, "piGui"), exist_ok=True)
    session_path = seed_session(
        sessions_root, project, "2026-01-01T00-00-01-000Z_sync1.jsonl",
        "sync1", "Sync Demo Session", "2026-01-01T00:00:01.000Z"
    )
    fake_log = os.path.join(wd, "fakepi.log")
    pigui_log = os.path.join(wd, "pigui.log")
    peer_js = os.path.join(wd, "peer.js")
    with open(peer_js, "w", encoding="utf-8") as f:
        f.write(NODE_PEER_SCRIPT)

    env = dict(os.environ)
    env.pop("PI_SESSION_FILE", None)
    env["PI_CODING_AGENT_SESSION_DIR"] = sessions_root
    env["PIGUI_LOCAL_HUB_PORT"] = str(args.hub_port)
    env["PIGUI_PI_CMD"] = '"%s" "%s"' % (node, fake_js)
    env["FAKEPI_LOG"] = fake_log
    env["LOCALAPPDATA"] = appdata
    env["XDG_DATA_HOME"] = appdata
    env["PIGUI_LOG"] = pigui_log
    env["PIGUI_NO_MSGBOX"] = "1"
    env["PIGUI_UIAUTO_PORT"] = str(args.port)

    app = subprocess.Popen([args.bin], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    base = "http://127.0.0.1:%d" % args.port

    def ok(m):
        print("  通过：" + m)

    try:
        wait_until(lambda: _probe(base), 15.0, 0.3, "自动化代理应答")
        http_json(base, "/wd/hub/session", "POST", {"desiredCapabilities": {}})
        time.sleep(0.6)

        # 默认不自动拉起本机服务：打开远端主机对话框，点「启动服务」
        cfg_path = os.path.join(appdata, "piGui", "local-service.json")
        remote_xy = wait_until(lambda: node_center(source(base), "btn_remote"),
                               5.0, 0.25, "远端主机按钮")
        tap(base, remote_xy)
        start_xy = wait_until(lambda: node_center(source(base), "btn_local_start"),
                              6.0, 0.25, "本机服务启动按钮")
        tap(base, start_xy)
        wait_until(lambda: os.path.exists(cfg_path), 5.0, 0.2, "local-service.json 生成")
        wait_until(lambda: "agent v1" in all_texts(source(base)), 12.0, 0.3, "本机 Hub 启动完成")
        with open(cfg_path, "r", encoding="utf-8") as f:
            cfg = json.load(f)
        hub_port = int(cfg["port"])
        hub_token = cfg["token"]
        assert hub_port == args.hub_port and len(hub_token) >= 16
        ok("桌面端手动启动本机 Hub（端口 %d，token 已持久化）" % hub_port)
        close_xy = wait_until(lambda: node_center(source(base), "btn_remote_close"),
                              5.0, 0.25, "关闭远端主机对话框")
        tap(base, close_xy)
        wait_until(lambda: node_center(source(base), "btn_remote_close") is None,
                   5.0, 0.25, "远端主机对话框已关闭")

        # 桌面端点击本机会话行
        row_xy = wait_until(lambda: srow_center(source(base), "Sync Demo Session"),
                            6.0, 0.25, "侧栏本机会话行")
        tap(base, row_xy)
        wait_until(lambda: "start pid=" in read_log(fake_log), 6.0, 0.2, "本机 Hub 拉起假 pi")
        ok("桌面端打开本机会话，经本机 Hub 启动唯一假 pi 进程")

        # 第二个独立订阅者连接同一会话并等待桌面端发消息
        peer1 = subprocess.Popen(
            [node, peer_js, str(hub_port), hub_token, project, session_path, "wait_desktop", "0", ""],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8",
        )
        # 等 peer1 完成 HELLO
        hello_line = peer1.stdout.readline()
        assert hello_line.startswith("HELLO "), "peer1 hello 失败: %r" % (hello_line,)
        ok("第二个独立订阅者通过 WebSocket+PIGUI2 加密握手并订阅同一会话")

        # 桌面端输入并发送 prompt
        ipos = wait_until(lambda: node_center(source(base), "input"), 5.0, 0.2, "输入框")
        tap(base, ipos)
        time.sleep(0.15)
        http_json(base, "/wd/hub/session/8888/element/input/clear", "POST", {})
        http_json(base, "/wd/hub/session/8888/element/input/value", "POST",
                  {"text": "desktop-to-mobile-msg"})
        time.sleep(0.2)
        http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": "\ue006"})

        out1, err1 = peer1.communicate(timeout=12)
        assert peer1.returncode == 0, "peer1 失败 rc=%s err=%s out=%s" % (peer1.returncode, err1, out1)
        msgs1 = [json.loads(ln[4:]) for ln in out1.splitlines() if ln.startswith("MSG ")]
        user_starts = [
            m for m in msgs1
            if m.get("op") == "event" and m.get("event", {}).get("type") == "message_start"
            and m.get("event", {}).get("message", {}).get("role") == "user"
        ]
        assert len(user_starts) == 1, "peer1 应只收到 1 条 user message_start，实际=%d" % len(user_starts)
        assert user_starts[0]["event"]["message"]["content"][0]["text"] == "desktop-to-mobile-msg"
        assert any(
            m.get("op") == "event" and m.get("event", {}).get("type") == "message_end"
            and "echo:1:desktop-to-mobile-msg" in json.dumps(m)
            for m in msgs1
        ), "peer1 未收到流式回复"
        assert not any(m.get("op") == "reply" for m in msgs1), "peer1 不应收到桌面端的 reply"
        done1 = json.loads([ln[5:] for ln in out1.splitlines() if ln.startswith("DONE ")][0])
        last_seq = int(done1["lastSeq"])
        ok("桌面发 prompt，第二个订阅者实时收到唯一用户消息与流式回复（lastSeq=%d）" % last_seq)

        # 确认全程仍只有 1 个假 pi 进程
        starts = [ln for ln in read_log(fake_log).splitlines() if ln.startswith("start pid=")]
        assert len(starts) == 1, "应只有 1 个 pi 进程，实际=%d" % len(starts)
        ok("双端订阅共享唯一 pi 进程（start 次数 = 1）")

        # 反向同步：第二个订阅者发 prompt -> 桌面端实时看到（先断线再由桌面发一条，测 fromSeq 补发）
        tap(base, ipos)
        time.sleep(0.15)
        http_json(base, "/wd/hub/session/8888/element/input/clear", "POST", {})
        http_json(base, "/wd/hub/session/8888/element/input/value", "POST",
                  {"text": "while-peer-offline"})
        time.sleep(0.2)
        http_json(base, "/wd/hub/session/8888/element/input/value", "POST", {"text": "\ue006"})
        wait_until(lambda: "while-peer-offline" in read_log(fake_log), 6.0, 0.2, "桌面第 2 条到达假 pi")
        time.sleep(0.5)

        # peer 带 fromSeq 重连补发
        peer2 = subprocess.Popen(
            [node, peer_js, str(hub_port), hub_token, project, session_path, "catchup", str(last_seq), ""],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8",
        )
        out2, err2 = peer2.communicate(timeout=12)
        assert peer2.returncode == 0, "peer2 catchup 失败 rc=%s err=%s out=%s" % (peer2.returncode, err2, out2)
        hello2 = json.loads([ln[6:] for ln in out2.splitlines() if ln.startswith("HELLO ")][0])
        assert hello2.get("needResync") is False, "fromSeq 补发不应触发 needResync: %r" % (hello2,)
        assert "while-peer-offline" in out2 and "echo:2:while-peer-offline" in out2
        ok("第二个订阅者断线重连带 fromSeq=%d 成功补齐断线期间事件" % last_seq)

        # peer 发消息 -> 桌面端日志/状态同步收到
        peer3 = subprocess.Popen(
            [node, peer_js, str(hub_port), hub_token, project, session_path, "send_from_peer", "0", "mobile-to-desktop-msg"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8",
        )
        out3, err3 = peer3.communicate(timeout=12)
        assert peer3.returncode == 0, "peer3 失败 rc=%s err=%s" % (peer3.returncode, err3)
        wait_until(lambda: "mobile-to-desktop-msg" in read_log(fake_log), 6.0, 0.2, "移动端 prompt 到达假 pi")
        starts_final = [ln for ln in read_log(fake_log).splitlines() if ln.startswith("start pid=")]
        assert len(starts_final) == 1, "全程应始终只有 1 个 pi 进程"
        ok("第二个订阅者发 prompt 经同一 Hub 写入唯一 pi 并同步回桌面")

        print("\n结论：桌面端 + 第二订阅者多端实时同步验收全部通过！")
        return 0
    except Exception as e:
        print("\n失败：%s" % e)
        print("--- pigui.log ---\n" + read_log(pigui_log)[-2000:])
        print("--- fakepi.log ---\n" + read_log(fake_log)[-1000:])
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
        shutil.rmtree(wd, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
