#!/usr/bin/env node
// Group MVP-0 集成测试（零 npm 依赖）：群数据读写、@mention 接力、多跳、代码块防误触、
// pause/resume/dissolve、预算门禁、持久化重启恢复、最小鉴权。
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
function sleep(ms) { return new Promise((r) => setTimeout(r, ms)); }
function wsEncodeClientFrame(opcode, payloadBuf) {
  const payload = Buffer.isBuffer(payloadBuf) ? payloadBuf : Buffer.from(payloadBuf || "");
  const len = payload.length;
  let hdr;
  if (len < 126) hdr = Buffer.from([0x80 | (opcode & 0x0f), 0x80 | len]);
  else if (len < 65536) { hdr = Buffer.alloc(4); hdr[0] = 0x80 | (opcode & 0x0f); hdr[1] = 0x80 | 126; hdr.writeUInt16BE(len, 2); }
  else { hdr = Buffer.alloc(10); hdr[0] = 0x80 | (opcode & 0x0f); hdr[1] = 0x80 | 127; hdr.writeBigUInt64BE(BigInt(len), 2); }
  const mask = crypto.randomBytes(4);
  const out = Buffer.allocUnsafe(len);
  for (let i = 0; i < len; i++) out[i] = payload[i] ^ mask[i & 3];
  return Buffer.concat([hdr, mask, out]);
}
function secureMaster(t) { return crypto.createHmac("sha256", "piGui-agent-v2").update(String(t || ""), "utf8").digest(); }
function secureHmacHex(m, l, c, s) { return crypto.createHmac("sha256", m).update(`${l}|${c}|${s}`, "utf8").digest("hex"); }
function secureKey(m, l, c, s) { return crypto.createHmac("sha256", m).update(`${l}|${c}|${s}`, "utf8").digest(); }
function secureNonce(seq) { const b = Buffer.alloc(12); b.writeUInt32BE(0, 0); b.writeBigUInt64BE(BigInt(seq), 4); return b; }

class TestWsClient {
  constructor(port, token) {
    this.port = port; this.token = token; this.socket = null; this.rawBuf = Buffer.alloc(0);
    this.frames = []; this.frameWaiters = []; this.jsonLines = []; this.jsonWaiters = [];
    this.plainBuf = ""; this.closed = false; this.closeWaiters = [];
    this.sendKey = null; this.recvKey = null; this.sendSeq = 0; this.recvSeq = 0; this.established = false;
  }
  connectWs() {
    return new Promise((resolve, reject) => {
      const sock = net.createConnection({ host: "127.0.0.1", port: this.port });
      this.socket = sock;
      const key = crypto.randomBytes(16).toString("base64");
      const expectAccept = crypto.createHash("sha1").update(key + WS_GUID).digest("base64");
      let upgraded = false; let hdrBuf = Buffer.alloc(0);
      sock.on("connect", () => sock.write(`GET / HTTP/1.1\r\nHost: 127.0.0.1:${this.port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`));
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
          upgraded = true; this.rawBuf = rest; this._parseFrames(); resolve(); return;
        }
        this.rawBuf = Buffer.concat([this.rawBuf, chunk]); this._parseFrames();
      });
      sock.on("error", (err) => { if (!upgraded) reject(err); this._markClosed(); });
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
      const b0 = this.rawBuf[0], b1 = this.rawBuf[1];
      const opcode = b0 & 0x0f; let off = 2; let plen = b1 & 0x7f;
      if (plen === 126) { if (this.rawBuf.length < 4) return; plen = this.rawBuf.readUInt16BE(2); off = 4; }
      else if (plen === 127) { if (this.rawBuf.length < 10) return; plen = Number(this.rawBuf.readBigUInt64BE(2)); off = 10; }
      if (this.rawBuf.length < off + plen) return;
      const payload = Buffer.from(this.rawBuf.subarray(off, off + plen));
      this.rawBuf = this.rawBuf.subarray(off + plen);
      if (opcode === 0x9) { this.socket.write(wsEncodeClientFrame(0xA, payload)); continue; }
      if (opcode === 0x8) { this._markClosed(); continue; }
      if (this.established && opcode === 0x2) { this._handleEncrypted(payload); continue; }
      if (this.frameWaiters.length) this.frameWaiters.shift().resolve({ opcode, payload });
      else this.frames.push({ opcode, payload });
    }
  }
  _handleEncrypted(msg) {
    const clen = msg.readUInt32BE(0); const hdr = msg.subarray(0, 4); const body = msg.subarray(4);
    const d = crypto.createDecipheriv("aes-256-gcm", this.recvKey, secureNonce(this.recvSeq++), { authTagLength: 16 });
    d.setAAD(hdr); d.setAuthTag(body.subarray(clen - 16));
    const plain = Buffer.concat([d.update(body.subarray(0, clen - 16)), d.final()]);
    this.plainBuf += plain.toString("utf8");
    let idx;
    while ((idx = this.plainBuf.indexOf("\n")) >= 0) {
      const line = this.plainBuf.slice(0, idx).trim(); this.plainBuf = this.plainBuf.slice(idx + 1);
      if (!line) continue;
      const obj = JSON.parse(line);
      if (this.jsonWaiters.length) this.jsonWaiters.shift().resolve(obj); else this.jsonLines.push(obj);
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
  sendRawFrame(opcode, payload) { this.socket.write(wsEncodeClientFrame(opcode, payload)); }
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
    this.sendSeq = 0; this.recvSeq = 0; this.established = true;
  }
  sendJson(obj) {
    const plain = Buffer.from(JSON.stringify(obj) + "\n", "utf8");
    const clen = plain.length + 16;
    const hdr = Buffer.alloc(4); hdr.writeUInt32BE(clen, 0);
    const c = crypto.createCipheriv("aes-256-gcm", this.sendKey, secureNonce(this.sendSeq++), { authTagLength: 16 });
    c.setAAD(hdr);
    const ct = Buffer.concat([c.update(plain), c.final()]);
    this.sendRawFrame(0x2, Buffer.concat([hdr, ct, c.getAuthTag()]));
  }
  close() { try { this.socket.write(wsEncodeClientFrame(0x8, Buffer.alloc(0))); this.socket.end(); } catch (e) { /* ignore */ } }
}

function startAgent(port, token, envExtra) {
  return new Promise((resolve, reject) => {
    const env = Object.assign({}, process.env, envExtra);
    const proc = spawn(process.execPath, [AGENT_JS, "--port", String(port), "--token", token, "--bind", "127.0.0.1", "--no-mdns"], {
      env, stdio: ["ignore", "pipe", "pipe"],
    });
    let out = "";
    const timer = setTimeout(() => reject(new Error("agent start timeout: " + out)), 8000);
    proc.stdout.on("data", (d) => {
      out += d.toString("utf8");
      if (out.includes("listening on ws://")) { clearTimeout(timer); resolve(proc); }
    });
    proc.stderr.on("data", (d) => { out += d.toString("utf8"); });
    proc.on("exit", (code) => { clearTimeout(timer); reject(new Error("agent exited early code=" + code + " out=" + out)); });
  });
}
async function stopAgent(proc) {
  if (!proc || proc.exitCode !== null) return;
  await new Promise((resolve) => {
    const t = setTimeout(() => { try { proc.kill("SIGKILL"); } catch (e) {} resolve(); }, 2500);
    proc.once("exit", () => { clearTimeout(t); resolve(); });
    try { proc.kill(); } catch (e) { clearTimeout(t); resolve(); }
  });
}
async function collectUntil(client, predicate, timeoutMs = 6000) {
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

async function main() {
  const wd = fs.mkdtempSync(path.join(os.tmpdir(), "pigui_group_min_"));
  const token = "grouptesttoken0123456789abcdef";
  const sessionsDir = path.join(wd, "sessions");
  const projDir = path.join(wd, "proj");
  const groupsDir = path.join(wd, "groups");
  fs.mkdirSync(path.join(sessionsDir, "proj"), { recursive: true });
  fs.mkdirSync(projDir, { recursive: true });
  const nonceFile = path.join(wd, "ui-nonce");
  const failCodexPath = path.join(wd, "fake_fail_codex.js");
  fs.writeFileSync(
    failCodexPath,
    "process.stdout.write(JSON.stringify({type:\"thread.started\",thread_id:\"tfail\"})+\"\\n\");\n" +
    "process.stdout.write(JSON.stringify({type:\"item.delta\",delta:\"PARTIAL_SHOULD_NOT_COMMIT\"})+\"\\n\");\n" +
    "process.exit(1);\n",
    "utf8"
  );
  const fakeLog = path.join(wd, "fakepi.log");
  const agentLog = path.join(wd, "agent.log");
  const port = await getFreePort();
  const agentEnv = {
    PIGUI_AGENT_SESSION_DIR: sessionsDir,
    PIGUI_AGENT_HOME: wd,
    PIGUI_AGENT_GROUPS_DIR: groupsDir,
    PIGUI_AGENT_NO_WEB: "1",
    PIGUI_AGENT_LOG: agentLog,
    PIGUI_AGENT_IDLE_MS: "300",
    PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
    FAKEPI_LOG: fakeLog,
    PIGUI_CODEX_CMD: `"${process.execPath}" "${failCodexPath}"`,
    PIGUI_AGY_CMD: `"C:/definitely/not/real/agy.exe"`,
    PIGUI_UI_NONCE_FILE: nonceFile,
  };
  let agent = await startAgent(port, token, agentEnv);
  let nonce = fs.readFileSync(nonceFile, "utf8").trim();
  assert.ok(nonce.length >= 16, "ui nonce file should be written");

  async function ownerReq(req) {
    const c = new TestWsClient(port, token);
    await c.handshake();
    c.sendJson(Object.assign({ type: "__agent", authToken: nonce }, req));
    const r = await c.nextJson(5000);
    await c.waitClose(2000).catch(() => {});
    return r;
  }
  async function ownerClient() {
    const c = new TestWsClient(port, token);
    await c.handshake();
    return c;
  }
  async function ownerReqWith(c, req) {
    c.sendJson(Object.assign({ type: "__agent", authToken: nonce }, req));
    let r = null;
    const msgs = [];
    const deadline = Date.now() + 5000;
    while (Date.now() < deadline) {
      const m = await c.nextJson(Math.max(50, deadline - Date.now()));
      msgs.push(m);
      if (m.type === "__group_response") { r = m; break; }
    }
    return { r, msgs };
  }
  async function history(groupId, afterGseq = 0) {
    const c = new TestWsClient(port, token);
    await c.handshake();
    c.sendJson({ type: "__agent", action: "group_history", groupId, afterGseq, authToken: nonce });
    const r = await c.nextJson(5000);
    await c.waitClose(2000).catch(() => {});
    return r;
  }

  try {
    // ---------- 1. group_create + group_add_member + group_list + group_history ----------
    const g1r = await ownerReq({ action: "group_create", name: "g1", cwd: projDir });
    assert.strictEqual(g1r.type, "__group_response");
    assert.strictEqual(g1r.ok, true, "group_create failed: " + JSON.stringify(g1r));
    const g1 = g1r.group.groupId;
    assert.ok(g1.startsWith("grp_"));
    const amRev = await ownerReq({
      action: "group_add_member",
      groupId: g1,
      member: { handle: "rev", role: "reviewer", agentKind: "pi" },
    });
    assert.strictEqual(amRev.ok, true, JSON.stringify(amRev));
    assert.strictEqual(amRev.member.mode, "review", "reviewer must force review mode");
    assert.ok(fs.existsSync(amRev.member.sessionPath), "auto sessionPath must be created");
    const hdr = JSON.parse(fs.readFileSync(amRev.member.sessionPath, "utf8").split("\n")[0]);
    assert.strictEqual(hdr.type, "session");
    const amW = await ownerReq({
      action: "group_add_member",
      groupId: g1,
      member: { handle: "w1", role: "writer", agentKind: "pi", mode: "review" },
    });
    assert.strictEqual(amW.ok, true);
    assert.strictEqual(amW.member.mode, "edit", "writer must force edit mode");
    const gl1 = await ownerReq({ action: "group_list" });
    assert.strictEqual(gl1.ok, true);
    const sg1 = gl1.groups.find((g) => g.groupId === g1);
    assert.ok(sg1 && sg1.members.length === 2 && sg1.members.some((m) => m.handle === "rev"));
    await ownerReq({ action: "group_post", groupId: g1, text: "@nobody hello" });
    const gh1 = await history(g1, 0);
    assert.strictEqual(gh1.ok, true);
    assert.strictEqual(gh1.messages.length, 1);
    assert.strictEqual(gh1.messages[0].gseq, 1);
    assert.deepStrictEqual(gh1.messages[0].mentions, ["nobody"]);
    assert.strictEqual(gh1.messages[0].sender.type, "human");
    console.log("  [ok] 1. group_create/add_member/list/history basic read-write + role mode enforcement");

    // ---------- 2. @rev auto relay + subscribe realtime ----------
    const g2r = await ownerReq({
      action: "group_create", name: "g2", cwd: projDir,
      members: [{ handle: "rev", role: "reviewer", agentKind: "pi" }],
    });
    assert.strictEqual(g2r.ok, true);
    const g2 = g2r.group.groupId;
    const sub2 = await ownerClient();
    sub2.sendJson({ type: "__agent", action: "group_subscribe", authToken: nonce, groupId: g2, fromGseq: 0 });
    const hello2 = await sub2.nextJson(4000);
    assert.strictEqual(hello2.type, "__group");
    assert.strictEqual(hello2.op, "hello");
    assert.strictEqual(hello2.ok, true);
    assert.strictEqual(hello2.gseq, 0);
    const post2 = await ownerReq({ action: "group_post", groupId: g2, text: "@rev please reply" });
    assert.strictEqual(post2.ok, true);
    assert.strictEqual(post2.gseq, 1);
    assert.ok(post2.mentions.includes("rev"));
    const subMsgs2 = await collectUntil(
      sub2,
      (m) => m.type === "__group" && m.op === "message" && m.message.gseq >= 2,
      6000
    );
    const msgs2 = subMsgs2.filter((m) => m.type === "__group" && m.op === "message").map((m) => m.message);
    assert.strictEqual(msgs2[0].gseq, 1);
    assert.strictEqual(msgs2[1].gseq, 2);
    assert.strictEqual(msgs2[1].sender.type, "member");
    assert.strictEqual(msgs2[1].sender.handle, "rev");
    assert.strictEqual(msgs2[1].hop, 1);
    assert.strictEqual(msgs2[1].replyToGseq, 1);
    assert.ok(msgs2[1].text.includes("echo:1:"), "member reply should be captured from fakepi: " + msgs2[1].text);
    const h2 = await history(g2, 0);
    assert.strictEqual(h2.messages.length, 2);
    assert.strictEqual(h2.messages[1].gseq, 2);
    sub2.close();
    await sub2.waitClose(2000).catch(() => {});
    console.log("  [ok] 2. @rev wakes member; reply auto-posted to group; subscribe receives realtime + gseq increments");

    // ---------- 3. multi-hop relay + maxAutoHops stop ----------
    const g3r = await ownerReq({
      action: "group_create", name: "g3", cwd: projDir,
      policy: { maxAutoHops: 2, maxTotalTurns: 20 },
      members: [{ handle: "rev", role: "reviewer", agentKind: "pi" }],
    });
    assert.strictEqual(g3r.ok, true);
    const g3 = g3r.group.groupId;
    // 预置一条含 @other 的消息（此时还没有 other 成员，不触发派发）
    await ownerReq({ action: "group_post", groupId: g3, text: "note @other later" });
    await ownerReq({ action: "group_add_member", groupId: g3, member: { handle: "other", role: "reviewer", agentKind: "pi" } });
    const sub3 = await ownerClient();
    sub3.sendJson({ type: "__agent", action: "group_subscribe", authToken: nonce, groupId: g3, fromGseq: 1 });
    const hello3 = await sub3.nextJson(4000);
    assert.strictEqual(hello3.ok, true);
    assert.strictEqual(hello3.gseq, 1);
    const post3 = await ownerReq({ action: "group_post", groupId: g3, text: "@rev go" });
    assert.strictEqual(post3.ok, true);
    const subMsgs3 = await collectUntil(
      sub3,
      (m) => m.type === "__group" && m.op === "message" && m.message.gseq >= 4,
      8000
    );
    const ms3 = subMsgs3.filter((m) => m.type === "__group" && m.op === "message").map((m) => m.message);
    const m4 = ms3.find((m) => m.gseq === 4);
    assert.ok(m4, "second member reply should be gseq 4");
    assert.strictEqual(m4.sender.handle, "other");
    assert.strictEqual(m4.hop, 2);
    const m3 = ms3.find((m) => m.gseq === 3);
    assert.strictEqual(m3.sender.handle, "rev");
    assert.strictEqual(m3.hop, 1);
    await sleep(500);
    const h3 = await history(g3, 0);
    assert.strictEqual(h3.lastGseq, 4, "hop >= maxAutoHops must stop relay: " + JSON.stringify(h3.messages.map((m) => [m.gseq, m.hop, m.sender.handle])));
    sub3.close();
    await sub3.waitClose(2000).catch(() => {});
    console.log("  [ok] 3. multi-hop @mention relay (rev -> other) stops at maxAutoHops");

    // ---------- 4. code block mentions ignored ----------
    const g4r = await ownerReq({
      action: "group_create", name: "g4", cwd: projDir,
      members: [{ handle: "rev", role: "reviewer", agentKind: "pi" }],
    });
    const g4 = g4r.group.groupId;
    const post4 = await ownerReq({
      action: "group_post", groupId: g4,
      text: "```\n@rev in fence and @all\n```\ninline `@rev` `@all`",
    });
    assert.strictEqual(post4.ok, true);
    assert.deepStrictEqual(post4.mentions, [], "fence/inline mentions must be stripped");
    await sleep(400);
    const h4 = await history(g4, 0);
    assert.strictEqual(h4.messages.length, 1, "code-block @rev must not wake member");
    assert.strictEqual(h4.messages[0].gseq, 1);
    console.log("  [ok] 4. mentions inside fenced/inline code do not trigger wake-up");

    // ---------- 5. pause/resume/dissolve ----------
    const g5r = await ownerReq({
      action: "group_create", name: "g5", cwd: projDir,
      members: [{ handle: "rev", role: "reviewer", agentKind: "pi" }],
    });
    const g5 = g5r.group.groupId;
    const p5 = await ownerReq({ action: "group_control", groupId: g5, op: "pause" });
    assert.strictEqual(p5.ok, true);
    assert.strictEqual(p5.state, "paused");
    const post5a = await ownerReq({ action: "group_post", groupId: g5, text: "@rev while paused" });
    assert.strictEqual(post5a.ok, true);
    await sleep(350);
    let h5 = await history(g5, 0);
    assert.strictEqual(h5.messages.length, 1, "paused group must not dispatch");
    const r5 = await ownerReq({ action: "group_control", groupId: g5, op: "resume" });
    assert.strictEqual(r5.ok, true);
    assert.strictEqual(r5.state, "idle");
    await sleep(350);
    h5 = await history(g5, 0);
    assert.strictEqual(h5.messages.length, 1, "resume must not replay old paused message queue");
    await ownerReq({ action: "group_post", groupId: g5, text: "@rev after resume" });
    const deadline5 = Date.now() + 5000;
    while (Date.now() < deadline5) {
      h5 = await history(g5, 0);
      if (h5.messages.length >= 3) break;
      await sleep(80);
    }
    assert.ok(h5.messages.length >= 3, "resumed group should dispatch new messages");
    const d5 = await ownerReq({ action: "group_control", groupId: g5, op: "dissolve" });
    assert.strictEqual(d5.ok, true);
    assert.strictEqual(d5.state, "dissolved");
    const post5b = await ownerReq({ action: "group_post", groupId: g5, text: "@rev after dissolve" });
    assert.strictEqual(post5b.ok, false);
    assert.strictEqual(post5b.code, "GROUP_DISSOLVED");
    console.log("  [ok] 5. pause no dispatch / resume no replay / dissolve rejects new post");

    // ---------- 6. budget maxTotalTurns gate ----------
    const g6r = await ownerReq({
      action: "group_create", name: "g6", cwd: projDir,
      policy: { maxAutoHops: 2, maxTotalTurns: 1 },
      members: [{ handle: "rev", role: "reviewer", agentKind: "pi" }],
    });
    const g6 = g6r.group.groupId;
    const sub6 = await ownerClient();
    sub6.sendJson({ type: "__agent", action: "group_subscribe", authToken: nonce, groupId: g6, fromGseq: 0 });
    const h6 = await sub6.nextJson(4000);
    assert.strictEqual(h6.ok, true);
    await ownerReq({ action: "group_post", groupId: g6, text: "@rev budget test" });
    const ev6 = await collectUntil(
      sub6,
      (m) => m.type === "__group" && m.op === "gate" && m.gate && m.gate.gateType === "budget_exceeded",
      6000
    );
    assert.ok(ev6.length >= 1);
    const gl6 = await ownerReq({ action: "group_list" });
    const sg6 = gl6.groups.find((g) => g.groupId === g6);
    assert.strictEqual(sg6.state, "waiting_human");
    assert.strictEqual(sg6.pendingGate.gateType, "budget_exceeded");
    sub6.close();
    await sub6.waitClose(2000).catch(() => {});
    console.log("  [ok] 6. maxTotalTurns budget triggers waiting_human + budget_exceeded gate broadcast");

    // ---------- 7. persistence + corrupt tail + restart recovery ----------
    const g7r = await ownerReq({
      action: "group_create", name: "g7", cwd: projDir,
      members: [{ handle: "rev", role: "reviewer", agentKind: "pi" }],
    });
    const g7 = g7r.group.groupId;
    await ownerReq({ action: "group_post", groupId: g7, text: "@rev ask_question hang" });
    // 等群状态写入 running（fakepi 的 ask_question 会卡住本轮）
    const g7JsonPath = path.join(groupsDir, g7, "group.json");
    const deadline7 = Date.now() + 5000;
    let g7obj = null;
    while (Date.now() < deadline7) {
      try {
        g7obj = JSON.parse(fs.readFileSync(g7JsonPath, "utf8"));
        if (g7obj.state === "running") break;
      } catch (e) { /* ignore */ }
      await sleep(50);
    }
    assert.ok(g7obj && g7obj.state === "running", "group state should persist as running during active turn");
    await stopAgent(agent);
    // 把 saved lastGseq 改小，追加一条有效 gseq=5 与损坏尾行，验证 lastGseq 校准与坏行跳过
    g7obj.lastGseq = 0;
    fs.writeFileSync(g7JsonPath, JSON.stringify(g7obj, null, 2), "utf8");
    const msgsPath = path.join(groupsDir, g7, "messages.jsonl");
    const extraMsg = {
      gseq: 5, ts: Date.now(), sender: { type: "human", handle: "human" },
      text: "seeded after stop", mentions: [], hop: 0,
    };
    fs.appendFileSync(msgsPath, JSON.stringify(extraMsg) + "\n" + "{\"gseq\":6, broken-tail\n", "utf8");
    // 重启同端口/同 token/同目录
    agent = await startAgent(port, token, agentEnv);
    nonce = fs.readFileSync(nonceFile, "utf8").trim();
    const h7 = await history(g7, 0);
    assert.strictEqual(h7.ok, true, "group_history after restart failed: " + JSON.stringify(h7));
    assert.strictEqual(h7.messages.length, 2, "corrupt tail skipped, valid messages kept");
    assert.strictEqual(h7.messages[1].gseq, 5);
    assert.strictEqual(h7.lastGseq, 5, "lastGseq calibrated to max valid message");
    const gl7 = await ownerReq({ action: "group_list" });
    const sg7 = gl7.groups.find((g) => g.groupId === g7);
    assert.ok(sg7, "group missing after restart");
    assert.strictEqual(sg7.state, "waiting_human", "running -> waiting_human on restart");
    assert.strictEqual(sg7.pendingGate.gateType, "hub_restarted");
    const g7raw = fs.readFileSync(g7JsonPath, "utf8");
    assert.ok(g7raw.includes("hub_restarted"), "group.json must mark hub_restarted");
    assert.strictEqual(sg7.members[0].status, "idle");
    {
      const lines = fs.readFileSync(msgsPath, "utf8").split("\n").filter((l) => l.trim());
      assert.strictEqual(lines.length, 2, "messages.jsonl repaired to valid lines only");
      for (const l of lines) JSON.parse(l); // must all be valid JSON
    }
    console.log("  [ok] 7. persistence + corrupt tail skip + lastGseq calibration + running->waiting_human(hub_restarted)");

    // ---------- 8. minimal auth ----------
    // 非 owner（无 UI token）group_list 仅返回最小字段
    const plain = new TestWsClient(port, token);
    await plain.handshake();
    plain.sendJson({ type: "__agent", action: "group_list" });
    const glPlain = await plain.nextJson(4000);
    assert.strictEqual(glPlain.ok, true);
    assert.ok(glPlain.groups.length >= 1);
    for (const g of glPlain.groups) {
      const keys = Object.keys(g).sort();
      assert.deepStrictEqual(keys, ["groupId", "lastGseq", "name", "state"], "non-owner group_list minimal fields only: " + JSON.stringify(g));
    }
    await plain.waitClose(2000).catch(() => {});
    {
      const ph = new TestWsClient(port, token);
      await ph.handshake();
      ph.sendJson({ type: "__agent", action: "group_history", groupId: g1, afterGseq: 0 });
      const ghPlain = await ph.nextJson(4000);
      assert.strictEqual(ghPlain.type, "__group_response");
      assert.strictEqual(ghPlain.ok, false, "group_history without UI token must be forbidden");
      assert.strictEqual(ghPlain.code, "ERR_FORBIDDEN");
      await ph.waitClose(2000).catch(() => {});
    }

    for (const action of ["group_create", "group_add_member", "group_post", "group_control"]) {
      const bad = new TestWsClient(port, token);
      await bad.handshake();
      bad.sendJson({ type: "__agent", action, groupId: g1, name: "x", cwd: projDir, text: "x", op: "pause", member: { handle: "z" }, authToken: "wrong-token" });
      const r = await bad.nextJson(4000);
      assert.strictEqual(r.type, "__group_response");
      assert.strictEqual(r.ok, false, action + " with wrong UI token must fail");
      assert.strictEqual(r.code, "ERR_FORBIDDEN");
      await bad.waitClose(2000).catch(() => {});
    }
    {
      const badSub = new TestWsClient(port, token);
      await badSub.handshake();
      badSub.sendJson({ type: "__agent", action: "group_subscribe", groupId: g1, fromGseq: 0, uiNonce: "wrong" });
      const r = await badSub.nextJson(4000);
      assert.strictEqual(r.type, "__group");
      assert.strictEqual(r.op, "hello");
      assert.strictEqual(r.ok, false);
      assert.strictEqual(r.code, "ERR_FORBIDDEN");
      await badSub.waitClose(2000).catch(() => {});
    }
    // 兼容 uiNonce 字段授权
    {
      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendJson({ type: "__agent", action: "group_list", uiNonce: nonce });
      const r = await c.nextJson(4000);
      assert.strictEqual(r.ok, true);
      assert.ok(r.groups[0].members, "owner group_list returns full summary via uiNonce field");
      await c.waitClose(2000).catch(() => {});
    }
    console.log("  [ok] 8. auth: non-owner minimal list, write/subscribe require loopback UI token, uiNonce compat");


    // ---------- 9. dotted handle @a.b ----------
    {
      const g9r = await ownerReq({
        action: "group_create", name: "g9", cwd: projDir,
        members: [{ handle: "a.b", role: "reviewer", agentKind: "pi" }],
      });
      assert.strictEqual(g9r.ok, true, "dotted handle create failed: " + JSON.stringify(g9r));
      const g9 = g9r.group.groupId;
      const post9 = await ownerReq({ action: "group_post", groupId: g9, text: "@a.b hi" });
      assert.strictEqual(post9.ok, true);
      assert.ok(post9.mentions.includes("a.b"), "dotted handle must be parsed: " + JSON.stringify(post9.mentions));
      let h9 = null;
      const deadline9 = Date.now() + 6000;
      while (Date.now() < deadline9) {
        h9 = await history(g9, 0);
        if (h9.messages.length >= 2) break;
        await sleep(80);
      }
      assert.ok(h9 && h9.messages.length >= 2, "dotted handle member should reply");
      assert.strictEqual(h9.messages[1].sender.handle, "a.b");
      console.log("  [ok] 9. dotted handle @a.b mention triggers member");
    }

    // ---------- 10. same session cannot join two active groups ----------
    {
      const dupSession = amRev.member.sessionPath;
      const dup1 = await ownerReq({
        action: "group_create", name: "gdup1", cwd: projDir,
        members: [{ handle: "dup", role: "reviewer", agentKind: "pi", sessionPath: dupSession }],
      });
      assert.strictEqual(dup1.ok, false, "duplicate session across active groups must be rejected");
      assert.strictEqual(dup1.code, "SESSION_ALREADY_IN_GROUP");
      const g10r = await ownerReq({ action: "group_create", name: "g10", cwd: projDir });
      const g10 = g10r.group.groupId;
      const dup2 = await ownerReq({
        action: "group_add_member", groupId: g10,
        member: { handle: "dup2", role: "reviewer", agentKind: "pi", sessionPath: dupSession },
      });
      assert.strictEqual(dup2.ok, false);
      assert.strictEqual(dup2.code, "SESSION_ALREADY_IN_GROUP");
      const samePath = path.join(sessionsDir, "same-path.jsonl");
      const dup3 = await ownerReq({
        action: "group_create", name: "gdup3", cwd: projDir,
        members: [
          { handle: "s1", role: "reviewer", agentKind: "pi", sessionPath: samePath },
          { handle: "s2", role: "reviewer", agentKind: "pi", sessionPath: samePath },
        ],
      });
      assert.strictEqual(dup3.ok, false);
      assert.strictEqual(dup3.code, "SESSION_ALREADY_IN_GROUP");
      console.log("  [ok] 10. duplicate session rejected with SESSION_ALREADY_IN_GROUP");
    }

    // ---------- 11. abnormal member exit discards partial reply and continues queue ----------
    {
      const g11r = await ownerReq({
        action: "group_create", name: "g11", cwd: projDir,
        members: [
          { handle: "fail", role: "custom", agentKind: "codex" },
          { handle: "bad", role: "custom", agentKind: "antigravity" },
          { handle: "rev", role: "reviewer", agentKind: "pi" },
        ],
      });
      assert.strictEqual(g11r.ok, true, "g11 create failed: " + JSON.stringify(g11r));
      const g11 = g11r.group.groupId;
      const post11 = await ownerReq({ action: "group_post", groupId: g11, text: "@fail @bad @rev go" });
      assert.strictEqual(post11.ok, true);
      let h11 = null;
      const deadline11 = Date.now() + 8000;
      while (Date.now() < deadline11) {
        h11 = await history(g11, 0);
        if (h11.messages.some((m) => m.sender.type === "member")) break;
        await sleep(100);
      }
      assert.ok(h11 && h11.messages.length >= 2, "rev should still be processed after failed members");
      const memberMsgs11 = h11.messages.filter((m) => m.sender.type === "member");
      assert.strictEqual(memberMsgs11.length, 1, "only rev reply should be posted: " + JSON.stringify(memberMsgs11.map((m) => [m.sender.handle, m.text.slice(0, 40)])));
      assert.strictEqual(memberMsgs11[0].sender.handle, "rev");
      assert.ok(!JSON.stringify(h11.messages).includes("PARTIAL_SHOULD_NOT_COMMIT"), "partial reply from failed codex must be discarded");
      assert.ok(!JSON.stringify(h11.messages).includes("antigravity error"), "spawn error text must be discarded");
      await sleep(400);
      h11 = await history(g11, 0);
      assert.strictEqual(h11.messages.filter((m) => m.sender.type === "member").length, 1);
      const gl11 = await ownerReq({ action: "group_list" });
      const sg11 = gl11.groups.find((g) => g.groupId === g11);
      assert.strictEqual(sg11.state, "idle", "group must not stay running after failed turns");
      console.log("  [ok] 11. abort/failed/spawn-error turns discard partial replies and continue queue");
    }

    // ---------- 12. UTF-8 safe truncation + memory maxMessages trimming ----------
    {
      const g12r = await ownerReq({
        action: "group_create", name: "g12", cwd: projDir,
        policy: { maxMessages: 2, maxAutoHops: 2, maxTotalTurns: 20 },
      });
      assert.strictEqual(g12r.ok, true);
      const g12 = g12r.group.groupId;
      const longText = "中".repeat(50000); // 150KB UTF-8
      const lp = await ownerReq({ action: "group_post", groupId: g12, text: longText });
      assert.strictEqual(lp.ok, true);
      const h12a = await history(g12, 0);
      assert.strictEqual(h12a.messages.length, 1);
      const t12 = h12a.messages[0].text;
      assert.ok(Buffer.byteLength(t12, "utf8") <= 128 * 1024, "text must be capped at 128KB");
      assert.ok(!t12.includes("\uFFFD"), "truncation must not split UTF-8 char");
      assert.ok(t12.length > 0);
      for (let i = 0; i < 3; i++) {
        await ownerReq({ action: "group_post", groupId: g12, text: "msg" + i });
      }
      const h12b = await history(g12, 0);
      assert.strictEqual(h12b.lastGseq, 4);
      assert.strictEqual(h12b.messages.length, 2, "memory trimmed to maxMessages");
      assert.deepStrictEqual(h12b.messages.map((m) => m.gseq), [3, 4]);
      const file12 = fs.readFileSync(path.join(groupsDir, g12, "messages.jsonl"), "utf8").split("\n").filter((l) => l.trim());
      assert.strictEqual(file12.length, 4, "disk messages.jsonl retains all messages");
      for (const l of file12) JSON.parse(l);
      console.log("  [ok] 12. UTF-8 safe truncation + maxMessages memory trimming keeps lastGseq/disk correct");
    }

    console.log("\nAll Group MVP-0 tests PASSED.");
  } finally {
    try { await stopAgent(agent); } catch (e) { /* ignore */ }
    try { fs.rmSync(wd, { recursive: true, force: true }); } catch (e) { /* ignore */ }
  }
}

main().catch((err) => {
  console.error("TEST FAILED:", err);
  process.exit(1);
});
