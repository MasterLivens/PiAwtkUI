#!/usr/bin/env node
// M3 异构多 Agent 代码评审闭环端到端测试（零 npm 依赖，使用假 CLI 桩）。
// 覆盖：并发派发异构评审（Codex + Hermes）→ 结构化 Findings 回收 → 追问修复复审至 APPROVE →
//       跨机远端评审（rt 回源）→ piGui 侧实时可见评审会话（agent_kind）。
const assert = require("assert");
const crypto = require("crypto");
const fs = require("fs");
const net = require("net");
const os = require("os");
const path = require("path");
const { spawn, spawnSync } = require("child_process");

const ROOT = path.resolve(__dirname, "..");
const AGENT_JS = path.join(ROOT, "res", "assets", "default", "raw", "agent", "pigui-agent.js");
const FAKEPI_JS = path.join(ROOT, "tools", "fakepi_hub.js");
const FAKE_CODEX_JS = path.join(ROOT, "tools", "fake_codex.js");
const FAKE_AGY_JS = path.join(ROOT, "tools", "fake_agy.js");
const FAKE_HERMES_JS = path.join(ROOT, "tools", "fake_hermes_acp.js");
const MCP_JS = path.join(ROOT, "tools", "pigui-mcp.js");
const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

function getFreePort() {
  return new Promise((resolve, reject) => {
    const s = net.createServer();
    s.listen(0, "127.0.0.1", () => { const p = s.address().port; s.close(() => resolve(p)); });
    s.on("error", reject);
  });
}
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
          if (!m || m[1].trim() !== expectAccept) return reject(new Error("Bad accept"));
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
  close() { try { this.socket.write(wsEncodeClientFrame(0x8, Buffer.alloc(0))); this.socket.end(); } catch (e) {} }
}

class McpClient {
  constructor(args, env) {
    this.proc = spawn(process.execPath, [MCP_JS, ...args], { env: Object.assign({}, process.env, env), stdio: ["pipe", "pipe", "pipe"] });
    this.buf = ""; this.waiters = []; this.idSeq = 0;
    this.proc.stdout.setEncoding("utf8");
    this.proc.stdout.on("data", (d) => { this.buf += d; this._parse(); });
  }
  _parse() {
    let idx;
    while ((idx = this.buf.indexOf("\n")) >= 0) {
      const line = this.buf.slice(0, idx).trim(); this.buf = this.buf.slice(idx + 1);
      if (!line) continue;
      let msg; try { msg = JSON.parse(line); } catch (e) { continue; }
      const i = this.waiters.findIndex((w) => w.id === msg.id);
      if (i >= 0) { const w = this.waiters.splice(i, 1)[0]; clearTimeout(w.timer); w.resolve(msg); }
    }
  }
  request(method, params, timeoutMs = 20000) {
    const id = ++this.idSeq;
    const obj = { jsonrpc: "2.0", id, method };
    if (params !== undefined) obj.params = params;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => { const i = this.waiters.findIndex((w) => w.id === id); if (i >= 0) this.waiters.splice(i, 1); reject(new Error("mcp timeout: " + method)); }, timeoutMs);
      this.waiters.push({ id, resolve, reject, timer });
      this.proc.stdin.write(JSON.stringify(obj) + "\n");
    });
  }
  async call(name, args, timeoutMs = 20000) {
    const resp = await this.request("tools/call", { name, arguments: args || {} }, timeoutMs);
    const text = resp.result && resp.result.content && resp.result.content[0] && resp.result.content[0].text;
    let parsed = null; try { parsed = text ? JSON.parse(text) : null; } catch (e) {}
    return { raw: resp, parsed, isError: !!(resp.result && resp.result.isError) };
  }
  close() { try { this.proc.stdin.end(); } catch (e) {} }
}

function startAgent(port, token, envExtra) {
  return new Promise((resolve, reject) => {
    const env = Object.assign({}, process.env, envExtra);
    const proc = spawn(process.execPath, [AGENT_JS, "--port", String(port), "--token", token, "--bind", "127.0.0.1", "--no-mdns"], { env, stdio: ["ignore", "pipe", "pipe"] });
    let out = "";
    const timer = setTimeout(() => reject(new Error("agent timeout: " + out)), 6000);
    proc.stdout.on("data", (d) => { out += d.toString("utf8"); if (out.includes("listening on ws://")) { clearTimeout(timer); resolve(proc); } });
    proc.stderr.on("data", (d) => (out += d.toString("utf8")));
    proc.on("exit", (code) => { clearTimeout(timer); reject(new Error("agent exited " + code + " " + out)); });
  });
}

async function main() {
  const wd = fs.mkdtempSync(path.join(os.tmpdir(), "pigui_review_loop_"));
  const token = "reviewlooptoken0123456789abcd";
  const sessionsDir = path.join(wd, "sessions");
  const projDir = path.join(wd, "proj");
  const sFolder = path.join(sessionsDir, "proj");
  fs.mkdirSync(sFolder, { recursive: true });
  fs.mkdirSync(projDir, { recursive: true });

  // 源仓库（编写方）
  const runGit = (cwd, args) => {
    const r = spawnSync("git", args, { cwd, encoding: "utf8", windowsHide: true });
    if (r.status !== 0) throw new Error("git " + args.join(" ") + " failed: " + (r.stderr || ""));
    return String(r.stdout || "").trim();
  };
  runGit(projDir, ["init", "-q"]);
  runGit(projDir, ["config", "user.email", "t@e.com"]);
  runGit(projDir, ["config", "user.name", "T"]);
  fs.writeFileSync(path.join(projDir, "main.c"), "int main(){return 0;}\n");
  runGit(projDir, ["add", "-A"]);
  runGit(projDir, ["commit", "-q", "-m", "c1"]);

  // 远端主机 B
  const wdB = path.join(wd, "host_b");
  const sessionsDirB = path.join(wdB, "sessions");
  const projDirB = path.join(wdB, "proj_b");
  const sFolderB = path.join(sessionsDirB, "proj_b");
  fs.mkdirSync(sFolderB, { recursive: true });
  fs.mkdirSync(projDirB, { recursive: true });
  const tokenB = "remotebtoken9876543210fedcba";
  const codexBase = path.join(wdB, "codex_base");
  fs.mkdirSync(codexBase, { recursive: true });
  fs.writeFileSync(path.join(codexBase, "auth.json"), JSON.stringify({ token: "dummy-auth" }), "utf8");
  fs.writeFileSync(path.join(codexBase, "config.toml"), "# USER_CFG_MARKER\nmodel = \"test-model\"\n", "utf8");
  const portB = await getFreePort();
  const agentB = await startAgent(portB, tokenB, {
    CODEX_HOME: codexBase,
    PIGUI_AGENT_SESSION_DIR: sessionsDirB, PIGUI_AGENT_HOME: wdB, PIGUI_AGENT_NO_WEB: "1",
    PIGUI_AGENT_IDLE_MS: "800",
    PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
    PIGUI_CODEX_CMD: `"${process.execPath}" "${FAKE_CODEX_JS}"`,
    FAKECODEX_LOG: path.join(wdB, "codex_b.log"),
    PIGUI_AGY_CMD: `"${process.execPath}" "${FAKE_AGY_JS}"`,
    PIGUI_HERMES_CMD: `"${process.execPath}" "${FAKE_HERMES_JS}"`,
  });
  const hostsPath = path.join(wd, "hosts.json");
  fs.writeFileSync(hostsPath, JSON.stringify([{ name: "remote-b", host: "127.0.0.1", port: portB, token: tokenB }], null, 2));

  const port = await getFreePort();
  const agent = await startAgent(port, token, {
    PIGUI_AGENT_SESSION_DIR: sessionsDir, PIGUI_AGENT_HOME: wd, PIGUI_AGENT_NO_WEB: "1",
    PIGUI_REMOTE_HOSTS: hostsPath, PIGUI_AGENT_RELAY_LIST_TIMEOUT_MS: "1200", PIGUI_AGENT_IDLE_MS: "800",
    PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
    PIGUI_CODEX_CMD: `"${process.execPath}" "${FAKE_CODEX_JS}"`,
    PIGUI_AGY_CMD: `"${process.execPath}" "${FAKE_AGY_JS}"`,
    PIGUI_HERMES_CMD: `"${process.execPath}" "${FAKE_HERMES_JS}"`,
  });

  const lsBase = path.join(wd, "localappdata");
  fs.mkdirSync(path.join(lsBase, "piGui"), { recursive: true });
  fs.writeFileSync(path.join(lsBase, "piGui", "local-service.json"), JSON.stringify({ port, token }));

  const mcp = new McpClient([], { LOCALAPPDATA: lsBase, PIGUI_RT_HUB_HOST: "127.0.0.1" });

  try {
    const reviewPrompt = "REVIEW_VERDICT_MODE 目标：评审 main.c 的改动，输出统一评审契约。";

    // 1. 编写方发现评审者
    const agents = await mcp.call("list_agents", { includeRemote: true });
    assert.strictEqual(agents.parsed.ok, true);
    const localKinds = agents.parsed.runners.filter((r) => r.available).map((r) => r.kind);
    assert.ok(localKinds.includes("codex") && localKinds.includes("hermes"), "codex/hermes must be available: " + localKinds.join(","));
    console.log("  [ok] writer discovers heterogeneous reviewers via list_agents");

    // 2. 并发派发异构只读评审（本机 Codex + 本机 Hermes）
    const codexSession = path.join(sFolder, "review_codex.jsonl");
    const hermesSession = path.join(sFolder, "review_hermes.jsonl");
    const [dCodex, dHermes] = await Promise.all([
      mcp.call("dispatch_task", { agentKind: "codex", cwd: projDir, sessionPath: codexSession, prompt: reviewPrompt, mode: "review", caller: "pi@local" }),
      mcp.call("dispatch_task", { agentKind: "hermes", cwd: projDir, sessionPath: hermesSession, prompt: reviewPrompt, mode: "review", caller: "pi@local" }),
    ]);
    assert.strictEqual(dCodex.parsed.ok, true, "codex dispatch failed: " + dCodex.raw.result.content[0].text);
    assert.strictEqual(dHermes.parsed.ok, true, "hermes dispatch failed: " + dHermes.raw.result.content[0].text);
    console.log("  [ok] concurrent heterogeneous review dispatch (codex + hermes)");

    // 3. 回收结构化意见（应 REQUEST_CHANGES + P1/P2 Findings）
    const [wCodex, wHermes] = await Promise.all([
      mcp.call("wait_turn", { sessionPath: codexSession, timeoutMs: 10000 }),
      mcp.call("wait_turn", { sessionPath: hermesSession, timeoutMs: 10000 }),
    ]);
    assert.strictEqual(wCodex.parsed.status, "done");
    assert.ok(wCodex.parsed.replyText.includes("## Review Verdict: REQUEST_CHANGES"));
    assert.ok(wCodex.parsed.replyText.includes("**[P1]**"));
    assert.strictEqual(wHermes.parsed.status, "done");
    assert.ok(wHermes.parsed.replyText.includes("## Review Verdict: REQUEST_CHANGES"));
    assert.ok(wHermes.parsed.replyText.includes("**[P2]**"));
    console.log("  [ok] collect structured findings from both reviewers");

    // 4. 修复后 send_message 复审至 APPROVE（多轮闭环）
    const sent = await mcp.call("send_message", { sessionPath: codexSession, message: "REVIEW_VERDICT_MODE FIXED — 已增加边界检查，请复审。" });
    assert.strictEqual(sent.parsed.ok, true);
    const wCodex2 = await mcp.call("wait_turn", { sessionPath: codexSession, timeoutMs: 10000 });
    assert.strictEqual(wCodex2.parsed.status, "done");
    assert.ok(wCodex2.parsed.replyText.includes("## Review Verdict: APPROVE"), "expected APPROVE after fix: " + wCodex2.parsed.replyText);
    console.log("  [ok] fix -> re-review loop reaches APPROVE");

    // 5. piGui 侧实时可见评审会话（list_sessions 暴露 agent_kind）
    {
      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendJson({ type: "__agent", action: "list_sessions", includeRemote: true });
      const r = await c.nextJson(5000);
      assert.strictEqual(r.ok, true);
      const all = [];
      for (const p of r.projects) for (const s of p.sessions) all.push(s);
      const cs = all.find((s) => s.path === codexSession);
      const hs = all.find((s) => s.path === hermesSession);
      assert.ok(cs && cs.agent_kind === "codex", "codex review session must be visible with agent_kind");
      assert.ok(hs && hs.agent_kind === "hermes", "hermes review session must be visible with agent_kind");
      await c.waitClose(2000);
      console.log("  [ok] review sessions visible to piGui with agent_kind");
    }

    // 6. 跨机远端评审（remote-b，rt 回源）：派发签发 workspace，turn 正常完成，rt_ls 可读
    const remoteSession = path.join(sFolderB, "remote_review.jsonl");
    const nonexistentRemoteCwd = path.join(wdB, "remote_only_work");
    const dRemote = await mcp.call("dispatch_task", {
      hostId: "remote-b", agentKind: "antigravity", cwd: projDir,
      remoteCwd: nonexistentRemoteCwd, sessionPath: remoteSession,
      prompt: reviewPrompt + " READ_RT_FILE:main.c", mode: "review", repoAccess: "rt", caller: "pi@local",
    });
    assert.strictEqual(dRemote.parsed.ok, true, "remote review dispatch failed: " + dRemote.raw.result.content[0].text);
    assert.ok(dRemote.parsed.workspace && dRemote.parsed.workspace.workspaceId, "remote review must sign workspace");
    const wsId = dRemote.parsed.workspace.workspaceId;
    const wRemote = await mcp.call("wait_turn", { hostId: "remote-b", sessionPath: remoteSession, timeoutMs: 10000 });
    assert.strictEqual(wRemote.parsed.status, "done");
    assert.ok(wRemote.parsed.replyText.includes("## Review Verdict: REQUEST_CHANGES"));
    assert.ok(
      wRemote.parsed.replyText.includes("RT_CONTENT:int main(){return 0;}"),
      "remote runner must read source file via rt bridge, got: " + wRemote.parsed.replyText
    );
    const rls = await mcp.call("rt_ls", { workspaceId: wsId, path: "" });
    assert.strictEqual(rls.parsed.ok, true);
    assert.ok(rls.parsed.entries.some((e) => e.path === "main.c"));
    console.log("  [ok] remote cross-host review via rt backsource (workspace + rt_ls)");

    // 远端 Codex review：通过临时 CODEX_HOME 注入受限 pigui-rt MCP，并真实读取源文件
    {
      const remoteCodexSession = path.join(sFolderB, "remote_codex_review.jsonl");
      const dC = await mcp.call("dispatch_task", {
        hostId: "remote-b", agentKind: "codex", cwd: projDir,
        remoteCwd: nonexistentRemoteCwd, sessionPath: remoteCodexSession,
        prompt: reviewPrompt + " READ_RT_FILE:main.c", mode: "review", repoAccess: "rt", caller: "pi@local",
      });
      assert.strictEqual(dC.parsed.ok, true, "remote codex review dispatch failed: " + dC.raw.result.content[0].text);
      const wC = await mcp.call("wait_turn", { hostId: "remote-b", sessionPath: remoteCodexSession, timeoutMs: 15000 });
      assert.strictEqual(wC.parsed.status, "done");
      assert.ok(
        wC.parsed.replyText.includes("RT_CONTENT:int main(){return 0;}"),
        "remote codex must read source via rt bridge, got: " + wC.parsed.replyText
      );
      const clog = fs.readFileSync(path.join(wdB, "codex_b.log"), "utf8");
      assert.ok(clog.includes("codx_mcp=true"), "codex must receive injected CODEX_HOME mcp config:\n" + clog);
      assert.ok(clog.includes("codx_auth=true"), "codex temp home must preserve auth.json:\n" + clog);
      assert.ok(clog.includes("codx_prev=true"), "codex temp home must preserve existing config:\n" + clog);
      console.log("  [ok] remote Codex review gets injected CODEX_HOME pigui-rt MCP + reads source file");
    }

    console.log("\nAll M3 review-loop E2E tests PASSED.");
  } finally {
    mcp.close();
    try { agent.kill(); } catch (e) {}
    try { agentB.kill(); } catch (e) {}
    try { fs.rmSync(wd, { recursive: true, force: true }); } catch (e) {}
  }
}

main().catch((err) => { console.error("TEST FAILED:", err); process.exit(1); });
