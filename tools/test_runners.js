#!/usr/bin/env node
// M2 多后端 Runner 集成测试（零 npm 依赖）。
// 验证 Pi / Codex / Antigravity / Hermes 四种 Runner 均可在同一 SessionRoom 中：
//   正常广播事件、被多端订阅、被订阅端捕获 agent_settled、落盘 .jsonl 且 agent_kind 可识别。
const assert = require("assert");
const crypto = require("crypto");
const fs = require("fs");
const net = require("net");
const os = require("os");
const path = require("path");
const { spawn } = require("child_process");

const ROOT = path.resolve(__dirname, "..");
const AGENT_JS = path.join(ROOT, "res", "assets", "default", "raw", "agent", "pigui-agent.js");
const FAKEPI_JS = path.join(ROOT, "tools", "fakepi_hub.js");
const FAKE_CODEX_JS = path.join(ROOT, "tools", "fake_codex.js");
const FAKE_AGY_JS = path.join(ROOT, "tools", "fake_agy.js");
const FAKE_HERMES_JS = path.join(ROOT, "tools", "fake_hermes_acp.js");
const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

function getFreePort() {
  return new Promise((resolve, reject) => {
    const s = net.createServer();
    s.listen(0, "127.0.0.1", () => {
      const p = s.address().port;
      s.close(() => resolve(p));
    });
    s.on("error", reject);
  });
}

function wsEncodeClientFrame(opcode, payloadBuf) {
  const payload = Buffer.isBuffer(payloadBuf) ? payloadBuf : Buffer.from(payloadBuf || "");
  const len = payload.length;
  let hdr;
  if (len < 126) hdr = Buffer.from([0x80 | (opcode & 0x0f), 0x80 | len]);
  else if (len < 65536) {
    hdr = Buffer.alloc(4);
    hdr[0] = 0x80 | (opcode & 0x0f);
    hdr[1] = 0x80 | 126;
    hdr.writeUInt16BE(len, 2);
  } else {
    hdr = Buffer.alloc(10);
    hdr[0] = 0x80 | (opcode & 0x0f);
    hdr[1] = 0x80 | 127;
    hdr.writeBigUInt64BE(BigInt(len), 2);
  }
  const mask = crypto.randomBytes(4);
  const out = Buffer.allocUnsafe(len);
  for (let i = 0; i < len; i++) out[i] = payload[i] ^ mask[i & 3];
  return Buffer.concat([hdr, mask, out]);
}
function secureMaster(token) {
  return crypto.createHmac("sha256", "piGui-agent-v2").update(String(token || ""), "utf8").digest();
}
function secureHmacHex(m, l, c, s) {
  return crypto.createHmac("sha256", m).update(`${l}|${c}|${s}`, "utf8").digest("hex");
}
function secureKey(m, l, c, s) {
  return crypto.createHmac("sha256", m).update(`${l}|${c}|${s}`, "utf8").digest();
}
function secureNonce(seq) {
  const b = Buffer.alloc(12);
  b.writeUInt32BE(0, 0);
  b.writeBigUInt64BE(BigInt(seq), 4);
  return b;
}

class TestWsClient {
  constructor(port, token) {
    this.port = port;
    this.token = token;
    this.socket = null;
    this.rawBuf = Buffer.alloc(0);
    this.frameWaiters = [];
    this.frames = [];
    this.jsonLines = [];
    this.jsonWaiters = [];
    this.plainBuf = "";
    this.closed = false;
    this.closeWaiters = [];
    this.sendKey = null;
    this.recvKey = null;
    this.sendSeq = 0;
    this.recvSeq = 0;
    this.established = false;
  }
  connectWs() {
    return new Promise((resolve, reject) => {
      const sock = net.createConnection({ host: "127.0.0.1", port: this.port });
      this.socket = sock;
      const key = crypto.randomBytes(16).toString("base64");
      const expectAccept = crypto.createHash("sha1").update(key + WS_GUID).digest("base64");
      let upgraded = false;
      let hdrBuf = Buffer.alloc(0);
      sock.on("connect", () => {
        sock.write(
          `GET / HTTP/1.1\r\nHost: 127.0.0.1:${this.port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n` +
            `Sec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`
        );
      });
      sock.on("data", (chunk) => {
        if (!upgraded) {
          hdrBuf = Buffer.concat([hdrBuf, chunk]);
          const idx = hdrBuf.indexOf("\r\n\r\n");
          if (idx < 0) return;
          const headStr = hdrBuf.subarray(0, idx).toString("utf8");
          const rest = hdrBuf.subarray(idx + 4);
          if (!headStr.startsWith("HTTP/1.1 101")) return reject(new Error("Upgrade failed: " + headStr));
          const m = /sec-websocket-accept:\s*([^\r\n]+)/i.exec(headStr);
          if (!m || m[1].trim() !== expectAccept) return reject(new Error("Bad Sec-WebSocket-Accept"));
          upgraded = true;
          this.rawBuf = rest;
          this._parseFrames();
          resolve();
          return;
        }
        this.rawBuf = Buffer.concat([this.rawBuf, chunk]);
        this._parseFrames();
      });
      sock.on("error", (err) => {
        if (!upgraded) reject(err);
        this._markClosed();
      });
      sock.on("close", () => this._markClosed());
    });
  }
  _markClosed() {
    if (this.closed) return;
    this.closed = true;
    while (this.closeWaiters.length) this.closeWaiters.shift()();
    while (this.frameWaiters.length) this.frameWaiters.shift().reject(new Error("closed"));
    while (this.jsonWaiters.length) this.jsonWaiters.shift().reject(new Error("closed"));
  }
  _parseFrames() {
    while (this.rawBuf.length >= 2) {
      const b0 = this.rawBuf[0];
      const b1 = this.rawBuf[1];
      const opcode = b0 & 0x0f;
      assert.strictEqual((b1 & 0x80) !== 0, false, "server frames must not be masked");
      let off = 2;
      let plen = b1 & 0x7f;
      if (plen === 126) {
        if (this.rawBuf.length < 4) return;
        plen = this.rawBuf.readUInt16BE(2);
        off = 4;
      } else if (plen === 127) {
        if (this.rawBuf.length < 10) return;
        plen = Number(this.rawBuf.readBigUInt64BE(2));
        off = 10;
      }
      if (this.rawBuf.length < off + plen) return;
      const payload = Buffer.from(this.rawBuf.subarray(off, off + plen));
      this.rawBuf = this.rawBuf.subarray(off + plen);
      if (opcode === 0x9) {
        this.socket.write(wsEncodeClientFrame(0xA, payload));
        continue;
      }
      if (opcode === 0x8) {
        this._markClosed();
        continue;
      }
      if (this.established && opcode === 0x2) {
        this._handleEncrypted(payload);
        continue;
      }
      if (this.frameWaiters.length) this.frameWaiters.shift().resolve({ opcode, payload });
      else this.frames.push({ opcode, payload });
    }
  }
  _handleEncrypted(msg) {
    const clen = msg.readUInt32BE(0);
    const hdr = msg.subarray(0, 4);
    const body = msg.subarray(4);
    const decipher = crypto.createDecipheriv("aes-256-gcm", this.recvKey, secureNonce(this.recvSeq++), { authTagLength: 16 });
    decipher.setAAD(hdr);
    decipher.setAuthTag(body.subarray(clen - 16));
    const plain = Buffer.concat([decipher.update(body.subarray(0, clen - 16)), decipher.final()]);
    this.plainBuf += plain.toString("utf8");
    let idx;
    while ((idx = this.plainBuf.indexOf("\n")) >= 0) {
      const line = this.plainBuf.slice(0, idx).trim();
      this.plainBuf = this.plainBuf.slice(idx + 1);
      if (!line) continue;
      const obj = JSON.parse(line);
      if (this.jsonWaiters.length) this.jsonWaiters.shift().resolve(obj);
      else this.jsonLines.push(obj);
    }
  }
  nextFrame(timeoutMs = 3000) {
    if (this.frames.length) return Promise.resolve(this.frames.shift());
    if (this.closed) return Promise.reject(new Error("closed"));
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("frame timeout")), timeoutMs);
      this.frameWaiters.push({ resolve: (v) => { clearTimeout(t); resolve(v); }, reject: (e) => { clearTimeout(t); reject(e); } });
    });
  }
  nextJson(timeoutMs = 3000) {
    if (this.jsonLines.length) return Promise.resolve(this.jsonLines.shift());
    if (this.closed) return Promise.reject(new Error("closed"));
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("json timeout")), timeoutMs);
      this.jsonWaiters.push({ resolve: (v) => { clearTimeout(t); resolve(v); }, reject: (e) => { clearTimeout(t); reject(e); } });
    });
  }
  waitClose(timeoutMs = 3000) {
    if (this.closed) return Promise.resolve();
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("close timeout")), timeoutMs);
      this.closeWaiters.push(() => { clearTimeout(t); resolve(); });
    });
  }
  sendRawFrame(opcode, payload) {
    this.socket.write(wsEncodeClientFrame(opcode, payload));
  }
  async handshake() {
    await this.connectWs();
    const cnonce = crypto.randomBytes(16).toString("hex");
    const master = secureMaster(this.token);
    this.sendRawFrame(0x1, Buffer.from(`PIGUI2 ${cnonce}`, "utf8"));
    const f = await this.nextFrame();
    const resp = f.payload.toString("utf8").trim();
    const m = /^PIGUI2-OK ([0-9a-f]{32}) ([0-9a-f]{64})$/.exec(resp);
    if (!m) throw new Error("Handshake failed: " + resp);
    const snonce = m[1];
    this.sendRawFrame(0x1, Buffer.from(`PIGUI2-AUTH ${secureHmacHex(master, "piGui-v2-client", cnonce, snonce)}`, "utf8"));
    this.sendKey = secureKey(master, "piGui-v2-c", cnonce, snonce);
    this.recvKey = secureKey(master, "piGui-v2-s", cnonce, snonce);
    this.sendSeq = 0;
    this.recvSeq = 0;
    this.established = true;
  }
  sendJson(obj) {
    const plain = Buffer.from(JSON.stringify(obj) + "\n", "utf8");
    const clen = plain.length + 16;
    const hdr = Buffer.alloc(4);
    hdr.writeUInt32BE(clen, 0);
    const cipher = crypto.createCipheriv("aes-256-gcm", this.sendKey, secureNonce(this.sendSeq++), { authTagLength: 16 });
    cipher.setAAD(hdr);
    const ct = Buffer.concat([cipher.update(plain), cipher.final()]);
    const tag = cipher.getAuthTag();
    this.sendRawFrame(0x2, Buffer.concat([hdr, ct, tag]));
  }
  close() {
    try {
      this.socket.write(wsEncodeClientFrame(0x8, Buffer.alloc(0)));
      this.socket.end();
    } catch (e) { /* ignore */ }
  }
}

function startAgent(port, token, envExtra) {
  return new Promise((resolve, reject) => {
    const env = Object.assign({}, process.env, envExtra);
    const proc = spawn(process.execPath, [AGENT_JS, "--port", String(port), "--token", token, "--bind", "127.0.0.1", "--no-mdns"], {
      env,
      stdio: ["ignore", "pipe", "pipe"],
    });
    let out = "";
    const timer = setTimeout(() => reject(new Error("agent start timeout: " + out)), 6000);
    proc.stdout.on("data", (d) => {
      out += d.toString("utf8");
      if (out.includes("listening on ws://")) { clearTimeout(timer); resolve(proc); }
    });
    proc.stderr.on("data", (d) => (out += d.toString("utf8")));
    proc.on("exit", (code) => { clearTimeout(timer); reject(new Error("agent exited early code=" + code + " out=" + out)); });
  });
}

function extractText(content) {
  if (typeof content === "string") return content;
  if (Array.isArray(content)) return content.filter((x) => x && x.type === "text").map((x) => x.text).join("");
  return "";
}

async function collectUntil(client, predicate, timeoutMs = 8000) {
  const out = [];
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    const left = Math.max(50, deadline - Date.now());
    const msg = await client.nextJson(left);
    out.push(msg);
    if (predicate(msg, out)) return out;
  }
  throw new Error("collectUntil timeout; got " + out.length + " msgs");
}

function sleep(ms) { return new Promise((r) => setTimeout(r, ms)); }

async function runOne(port, token, wd, kind, projDir, sFolder, expectPrefix, envLogs) {
  const sessionPath = path.join(sFolder, kind + ".jsonl");
  if (kind === "pi") {
    fs.writeFileSync(sessionPath, JSON.stringify({ type: "session", version: 3, id: "pi-s", cwd: projDir, agentKind: "pi" }) + "\n");
  }
  const c = new TestWsClient(port, token);
  await c.handshake();
  c.sendJson({
    type: "__agent",
    action: "subscribe",
    cwd: projDir,
    sessionPath,
    fromSeq: 0,
    clientId: "runner-" + kind,
    agentKind: kind,
    mode: "review",
  });
  const hello = await c.nextJson();
  assert.strictEqual(hello.op, "hello", kind + ": expected hello");
  assert.strictEqual(hello.ok, true, kind + ": subscribe failed: " + JSON.stringify(hello));
  assert.strictEqual(hello.agentKind, kind, kind + ": hello agentKind mismatch");

  // 第二个订阅端（验证多端订阅同一房间）
  const c2 = new TestWsClient(port, token);
  await c2.handshake();
  c2.sendJson({
    type: "__agent",
    action: "subscribe",
    cwd: projDir,
    sessionPath,
    fromSeq: 0,
    clientId: "runner2-" + kind,
  });
  const hello2 = await c2.nextJson();
  assert.strictEqual(hello2.ok, true, kind + ": second subscriber hello failed");

  const prompt = "hello-" + kind;
  c.sendJson({
    type: "__hub",
    op: "input",
    clientId: "runner-" + kind,
    payload: { type: "prompt", id: "p-" + kind, message: prompt },
  });

  const msgs = await collectUntil(c, (m) => m.op === "event" && m.event && (m.event.type === "agent_settled" || m.event.type === "agent_end"));
  const events = msgs.filter((m) => m.op === "event" && m.event).map((m) => m.event);
  assert.ok(events.some((e) => e.type === "agent_start"), kind + ": missing agent_start");
  const replyText = events
    .filter((e) => e.type === "message_end" && e.message && e.message.role === "assistant")
    .map((e) => extractText(e.message.content))
    .join("");
  assert.ok(
    replyText.startsWith(expectPrefix) && replyText.includes(prompt),
    kind + ": reply mismatch, got " + JSON.stringify(replyText)
  );
  assert.ok(events.some((e) => e.type === "tool_execution_start"), kind + ": missing tool_execution_start");

  // 第二订阅端也应收到 agent_settled
  await collectUntil(c2, (m) => m.op === "event" && m.event && (m.event.type === "agent_settled" || m.event.type === "agent_end"));

  // 检查 .jsonl 落盘
  const deadline = Date.now() + 3000;
  while (!fs.existsSync(sessionPath) && Date.now() < deadline) await sleep(30);
  assert.ok(fs.existsSync(sessionPath), kind + ": session jsonl not created");
  if (kind !== "pi") {
    const raw = fs.readFileSync(sessionPath, "utf8");
    const lines = raw.split("\n").filter(Boolean).map((l) => JSON.parse(l));
    const header = lines.find((r) => r.type === "session");
    assert.ok(header && header.agentKind === kind, kind + ": jsonl header agentKind missing/mismatch: " + JSON.stringify(header));
    const msgsRec = lines.filter((r) => r.type === "message");
    assert.ok(msgsRec.some((r) => r.message.role === "user"), kind + ": user message not persisted");
    assert.ok(msgsRec.some((r) => r.message.role === "assistant"), kind + ": assistant message not persisted");
  }

  c.close();
  c2.close();
  await c.waitClose(2000);
  await c2.waitClose(2000);
  console.log("  [ok] " + kind + " runner: stream + multi-subscriber + jsonl persistence");
  return sessionPath;
}

async function main() {
  const wd = fs.mkdtempSync(path.join(os.tmpdir(), "pigui_runners_test_"));
  const token = "runnerstoken0123456789abcdef";
  const sessionsDir = path.join(wd, "sessions");
  const projDir = path.join(wd, "proj");
  const sFolder = path.join(sessionsDir, "proj");
  fs.mkdirSync(sFolder, { recursive: true });
  fs.mkdirSync(projDir, { recursive: true });
  const logCodex = path.join(wd, "codex.log");
  const logAgy = path.join(wd, "agy.log");
  const logHermes = path.join(wd, "hermes.log");
  const logPi = path.join(wd, "pi.log");

  const port = await getFreePort();
  const agent = await startAgent(port, token, {
    PIGUI_AGENT_SESSION_DIR: sessionsDir,
    PIGUI_AGENT_HOME: wd,
    PIGUI_AGENT_NO_WEB: "1",
    PIGUI_AGENT_IDLE_MS: "600",
    PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
    FAKEPI_LOG: logPi,
    PIGUI_CODEX_CMD: `"${process.execPath}" "${FAKE_CODEX_JS}"`,
    FAKECODEX_LOG: logCodex,
    FAKECODEX_DELAY_MS: "80",
    PIGUI_AGY_CMD: `"${process.execPath}" "${FAKE_AGY_JS}"`,
    FAKEAGY_LOG: logAgy,
    PIGUI_HERMES_CMD: `"${process.execPath}" "${FAKE_HERMES_JS}"`,
    FAKEHERMES_LOG: logHermes,
  });

  try {
    // 1. 四种 Runner 各自跑通一轮
    await runOne(port, token, wd, "pi", projDir, sFolder, "echo:1:", {});
    const codexSession = await runOne(port, token, wd, "codex", projDir, sFolder, "codex:", {});
    await runOne(port, token, wd, "antigravity", projDir, sFolder, "agy:", {});
    await runOne(port, token, wd, "hermes", projDir, sFolder, "hermes:", {});

    // review 只读强制：Hermes 权限请求在 review 下必须被拒绝；Antigravity 使用 --mode plan/--sandbox
    {
      const hl = fs.readFileSync(logHermes, "utf8");
      assert.ok(hl.includes("perm_response") && hl.includes("reject_once"),
        "hermes review permission must be rejected (reject_once):\n" + hl);
      const al = fs.readFileSync(logAgy, "utf8");
      assert.ok(al.includes("--mode") && al.includes("plan") && al.includes("--sandbox"), "antigravity review must use plan mode/sandbox:\n" + al);
      console.log("  [ok] review read-only enforcement (hermes deny permission, antigravity plan/sandbox)");
    }

    // 2. Codex review 模式必须带 read-only 沙箱
    const codexLog = fs.readFileSync(logCodex, "utf8");
    assert.ok(codexLog.includes("--sandbox") && codexLog.includes("read-only"), "codex review must use read-only sandbox:\n" + codexLog);
    console.log("  [ok] codex review mode enforces --sandbox read-only");

    // 3. Codex 多轮：thread_id resume
    {
      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendJson({
        type: "__agent",
        action: "subscribe",
        cwd: projDir,
        sessionPath: codexSession,
        fromSeq: 0,
        clientId: "codex-multi",
        agentKind: "codex",
      });
      const hello = await c.nextJson();
      assert.strictEqual(hello.ok, true);
      c.sendJson({
        type: "__hub",
        op: "input",
        clientId: "codex-multi",
        payload: { type: "prompt", id: "c1", message: "first" },
      });
      c.sendJson({
        type: "__hub",
        op: "input",
        clientId: "codex-multi",
        payload: { type: "prompt", id: "c2", message: "second" },
      });
      const qmsgs = await collectUntil(
        c,
        (m, out) =>
          out.filter((x) => x.op === "event" && x.event && x.event.type === "agent_settled").length >= 2,
        12000
      );
      const texts = qmsgs
        .filter((x) => x.op === "event" && x.event && x.event.type === "message_end" && x.event.message && x.event.message.role === "assistant")
        .map((x) => extractText(x.event.message.content))
        .join("|");
      assert.ok(texts.includes("first") && texts.includes("second"), "queued turn must not be dropped: " + texts);
      c.close();
      await c.waitClose(2000);
      const cl = fs.readFileSync(logCodex, "utf8");
      assert.ok(cl.includes("resume=true"), "codex second turn should resume thread:\n" + cl);
      console.log("  [ok] codex multi-turn resumes via thread_id + queued prompt not dropped");
    }

    // 4. list_sessions 应识别非 Pi 会话的 agent_kind
    {
      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendJson({ type: "__agent", action: "list_sessions" });
      const r = await c.nextJson();
      assert.strictEqual(r.ok, true);
      const all = [];
      for (const p of r.projects) for (const s of p.sessions) all.push(s);
      const codexEntry = all.find((s) => s.path === codexSession);
      assert.ok(codexEntry, "codex session missing in list_sessions");
      assert.strictEqual(codexEntry.agent_kind, "codex", "list_sessions must expose agent_kind");
      await c.waitClose(2000);
      console.log("  [ok] list_sessions exposes agent_kind for non-Pi sessions");
    }

    console.log("\nAll Runner tests PASSED.");
  } finally {
    try { agent.kill(); } catch (e) { /* ignore */ }
    try { fs.rmSync(wd, { recursive: true, force: true }); } catch (e) { /* ignore */ }
  }
}

main().catch((err) => {
  console.error("TEST FAILED:", err);
  process.exit(1);
});
