#!/usr/bin/env node
// MCP 桥接服务集成测试（零 npm 依赖）。
// 验证 tools/pigui-mcp.js 的 8 个 MCP 工具与 pigui-agent.js Hub 的端到端联动：
//   1. MCP initialize / tools/list / list_agents（含 local-service.json 自动发现）；
//   2. dispatch_task 派发 → 另一订阅端实时收到事件 → wait_turn 回收结果 → send_message 多轮；
//   3. read_session / interrupt_session / depth 递归防死循环拦截；
//   4. hostId 派发经本机 Hub 1 跳中继到远端 Hub；
//   5. review 派发签发 workspace → rt_ls / rt_read 只读回源 → 工作区外/敏感文件授权 → commit 不匹配拦截。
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
const MCP_JS = path.join(ROOT, "tools", "pigui-mcp.js");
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

function wsEncodeClientFrame(opcode, payloadBuf, fin = true, masked = true) {
  const payload = Buffer.isBuffer(payloadBuf) ? payloadBuf : Buffer.from(payloadBuf || "");
  const len = payload.length;
  const b0 = (fin ? 0x80 : 0) | (opcode & 0x0f);
  const mbit = masked ? 0x80 : 0;
  let hdr;
  if (len < 126) hdr = Buffer.from([b0, mbit | len]);
  else if (len < 65536) {
    hdr = Buffer.alloc(4);
    hdr[0] = b0;
    hdr[1] = mbit | 126;
    hdr.writeUInt16BE(len, 2);
  } else {
    hdr = Buffer.alloc(10);
    hdr[0] = b0;
    hdr[1] = mbit | 127;
    hdr.writeBigUInt64BE(BigInt(len), 2);
  }
  if (!masked) return Buffer.concat([hdr, payload]);
  const mask = crypto.randomBytes(4);
  const out = Buffer.allocUnsafe(len);
  for (let i = 0; i < len; i++) out[i] = payload[i] ^ mask[i & 3];
  return Buffer.concat([hdr, mask, out]);
}

function secureMaster(token) {
  return crypto.createHmac("sha256", "piGui-agent-v2").update(String(token || ""), "utf8").digest();
}
function secureHmacHex(master, label, cnonce, snonce) {
  return crypto.createHmac("sha256", master).update(`${label}|${cnonce}|${snonce}`, "utf8").digest("hex");
}
function secureKey(master, label, cnonce, snonce) {
  return crypto.createHmac("sha256", master).update(`${label}|${cnonce}|${snonce}`, "utf8").digest();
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
    this.frames = [];
    this.frameWaiters = [];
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
          `GET / HTTP/1.1\r\nHost: 127.0.0.1:${this.port}\r\nUpgrade: websocket\r\n` +
            `Connection: Upgrade\r\nSec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`
        );
      });
      sock.on("data", (chunk) => {
        if (!upgraded) {
          hdrBuf = Buffer.concat([hdrBuf, chunk]);
          const idx = hdrBuf.indexOf("\r\n\r\n");
          if (idx < 0) return;
          const headStr = hdrBuf.subarray(0, idx).toString("utf8");
          const rest = hdrBuf.subarray(idx + 4);
          if (!headStr.startsWith("HTTP/1.1 101")) {
            reject(new Error("Upgrade failed: " + headStr));
            return;
          }
          const m = /sec-websocket-accept:\s*([^\r\n]+)/i.exec(headStr);
          if (!m || m[1].trim() !== expectAccept) {
            reject(new Error("Bad Sec-WebSocket-Accept"));
            return;
          }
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
      const masked = (b1 & 0x80) !== 0;
      assert.strictEqual(masked, false, "server frames must not be masked");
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
    assert.strictEqual(msg.length, 4 + clen);
    const hdr = msg.subarray(0, 4);
    const body = msg.subarray(4);
    const decipher = crypto.createDecipheriv("aes-256-gcm", this.recvKey, secureNonce(this.recvSeq++), {
      authTagLength: 16,
    });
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
      this.frameWaiters.push({
        resolve: (v) => { clearTimeout(t); resolve(v); },
        reject: (e) => { clearTimeout(t); reject(e); },
      });
    });
  }

  nextJson(timeoutMs = 3000) {
    if (this.jsonLines.length) return Promise.resolve(this.jsonLines.shift());
    if (this.closed) return Promise.reject(new Error("closed"));
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("json timeout")), timeoutMs);
      this.jsonWaiters.push({
        resolve: (v) => { clearTimeout(t); resolve(v); },
        reject: (e) => { clearTimeout(t); reject(e); },
      });
    });
  }

  waitClose(timeoutMs = 3000) {
    if (this.closed) return Promise.resolve();
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("close timeout")), timeoutMs);
      this.closeWaiters.push(() => { clearTimeout(t); resolve(); });
    });
  }

  sendRawFrame(opcode, payload, fin = true, masked = true) {
    this.socket.write(wsEncodeClientFrame(opcode, payload, fin, masked));
  }

  async handshake() {
    await this.connectWs();
    const cnonce = crypto.randomBytes(16).toString("hex");
    const master = secureMaster(this.token);
    this.sendRawFrame(0x1, Buffer.from(`PIGUI2 ${cnonce}`, "utf8"));
    const f = await this.nextFrame();
    assert.strictEqual(f.opcode, 0x1);
    const resp = f.payload.toString("utf8").trim();
    const m = /^PIGUI2-OK ([0-9a-f]{32}) ([0-9a-f]{64})$/.exec(resp);
    if (!m) throw new Error("Handshake failed: " + resp);
    const snonce = m[1];
    const expectedServer = secureHmacHex(master, "piGui-v2-server", cnonce, snonce);
    assert.strictEqual(m[2], expectedServer, "server proof mismatch");
    const clientProof = secureHmacHex(master, "piGui-v2-client", cnonce, snonce);
    this.sendRawFrame(0x1, Buffer.from(`PIGUI2-AUTH ${clientProof}`, "utf8"));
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
    const cipher = crypto.createCipheriv("aes-256-gcm", this.sendKey, secureNonce(this.sendSeq++), {
      authTagLength: 16,
    });
    cipher.setAAD(hdr);
    const ct = Buffer.concat([cipher.update(plain), cipher.final()]);
    const tag = cipher.getAuthTag();
    this.sendRawFrame(0x2, Buffer.concat([hdr, ct, tag]));
  }

  close() {
    try {
      this.socket.write(wsEncodeClientFrame(0x8, Buffer.alloc(0)));
      this.socket.end();
    } catch (e) {
      /* ignore */
    }
  }
}

function startAgent(port, token, envExtra) {
  return new Promise((resolve, reject) => {
    const env = Object.assign({}, process.env, envExtra);
    const proc = spawn(
      process.execPath,
      [AGENT_JS, "--port", String(port), "--token", token, "--bind", "127.0.0.1", "--no-mdns"],
      { env, stdio: ["ignore", "pipe", "pipe"] }
    );
    let out = "";
    const timer = setTimeout(() => reject(new Error("agent start timeout: " + out)), 6000);
    proc.stdout.on("data", (d) => {
      out += d.toString("utf8");
      if (out.includes("listening on ws://")) {
        clearTimeout(timer);
        resolve(proc);
      }
    });
    proc.stderr.on("data", (d) => (out += d.toString("utf8")));
    proc.on("exit", (code) => {
      clearTimeout(timer);
      reject(new Error("agent exited early code=" + code + " out=" + out));
    });
  });
}

async function collectUntil(client, predicate, timeoutMs = 5000) {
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

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

/* ==================== MCP stdio 客户端 ==================== */

class McpClient {
  constructor(args, env) {
    this.proc = spawn(process.execPath, [MCP_JS, ...args], {
      env: Object.assign({}, process.env, env),
      stdio: ["pipe", "pipe", "pipe"],
    });
    this.buf = "";
    this.waiters = [];
    this.idSeq = 0;
    this.proc.stdout.setEncoding("utf8");
    this.proc.stdout.on("data", (d) => {
      this.buf += d;
      this._parse();
    });
    this.proc.stderr.on("data", (d) => {
      if (process.env.MCP_TEST_DEBUG) process.stderr.write("[mcp-stderr] " + d);
    });
  }

  _parse() {
    let idx;
    while ((idx = this.buf.indexOf("\n")) >= 0) {
      const line = this.buf.slice(0, idx).trim();
      this.buf = this.buf.slice(idx + 1);
      if (!line) continue;
      let msg;
      try {
        msg = JSON.parse(line);
      } catch (e) {
        continue;
      }
      const i = this.waiters.findIndex((w) => w.id === msg.id);
      if (i >= 0) {
        const w = this.waiters.splice(i, 1)[0];
        clearTimeout(w.timer);
        w.resolve(msg);
      }
    }
  }

  request(method, params, timeoutMs = 20000) {
    const id = ++this.idSeq;
    const obj = { jsonrpc: "2.0", id, method };
    if (params !== undefined) obj.params = params;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        const i = this.waiters.findIndex((w) => w.id === id);
        if (i >= 0) this.waiters.splice(i, 1);
        reject(new Error("mcp request timeout: " + method));
      }, timeoutMs);
      this.waiters.push({ id, resolve, reject, timer });
      this.proc.stdin.write(JSON.stringify(obj) + "\n");
    });
  }

  async call(name, args, timeoutMs = 20000) {
    const resp = await this.request("tools/call", { name, arguments: args || {} }, timeoutMs);
    const text = resp.result && resp.result.content && resp.result.content[0] && resp.result.content[0].text;
    let parsed = null;
    try {
      parsed = text ? JSON.parse(text) : null;
    } catch (e) {
      /* ignore */
    }
    return { raw: resp, parsed, isError: !!(resp.result && resp.result.isError) };
  }

  close() {
    try {
      this.proc.stdin.end();
    } catch (e) {
      /* ignore */
    }
  }
}

async function main() {
  const wd = fs.mkdtempSync(path.join(os.tmpdir(), "pigui_mcp_test_"));
  const token = "mcptesttoken0123456789abcdef";
  const sessionsDir = path.join(wd, "sessions");
  const projDir = path.join(wd, "proj");
  const sFolder = path.join(sessionsDir, "proj");
  fs.mkdirSync(sFolder, { recursive: true });
  fs.mkdirSync(projDir, { recursive: true });
  const sessionPath = path.join(sFolder, "s1.jsonl");
  fs.writeFileSync(
    sessionPath,
    JSON.stringify({ type: "session", version: 3, id: "s1", cwd: projDir }) + "\n"
  );

  // 远端主机 B
  const wdB = path.join(wd, "host_b");
  const sessionsDirB = path.join(wdB, "sessions");
  const projDirB = path.join(wdB, "proj_b");
  const sFolderB = path.join(sessionsDirB, "proj_b");
  fs.mkdirSync(sFolderB, { recursive: true });
  fs.mkdirSync(projDirB, { recursive: true });
  const sessionPathB = path.join(sFolderB, "b1.jsonl");
  fs.writeFileSync(
    sessionPathB,
    JSON.stringify({ type: "session", version: 3, id: "b1", cwd: projDirB }) + "\n"
  );
  const fakeLogB = path.join(wdB, "fakepi_b.log");

  const tokenB = "remotebtoken9876543210fedcba";
  const portB = await getFreePort();
  const agentB = await startAgent(portB, tokenB, {
    PIGUI_AGENT_SESSION_DIR: sessionsDirB,
    PIGUI_AGENT_HOME: wdB,
    PIGUI_AGENT_NO_WEB: "1",
    PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
    FAKEPI_LOG: fakeLogB,
    PIGUI_AGENT_IDLE_MS: "500",
  });

  const hostsPath = path.join(wd, "hosts.json");
  fs.writeFileSync(
    hostsPath,
    JSON.stringify([{ name: "remote-b", host: "127.0.0.1", port: portB, token: tokenB }], null, 2)
  );

  const port = await getFreePort();
  const fakeLog = path.join(wd, "fakepi.log");
  const agent = await startAgent(port, token, {
    PIGUI_AGENT_SESSION_DIR: sessionsDir,
    PIGUI_AGENT_HOME: wd,
    PIGUI_AGENT_NO_WEB: "1",
    PIGUI_REMOTE_HOSTS: hostsPath,
    PIGUI_AGENT_RELAY_LIST_TIMEOUT_MS: "1200",
    PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
    FAKEPI_LOG: fakeLog,
    FAKEPI_NATIVE_USER_FIRST: "1",
    PIGUI_UI_NONCE_FILE: path.join(wd, "ui-nonce"),
    PIGUI_AGENT_IDLE_MS: "500",
  });

  // 模拟本机 piGui 写入 local-service.json，MCP 不传 --port/--token 也应能自动发现
  const lsBase = path.join(wd, "localappdata");
  const lsDir = path.join(lsBase, "piGui");
  fs.mkdirSync(lsDir, { recursive: true });
  fs.writeFileSync(path.join(lsDir, "local-service.json"), JSON.stringify({ port, token }, null, 2));

  const mcp = new McpClient([], { LOCALAPPDATA: lsBase });

  try {
    // 1. initialize + tools/list + local-service.json 自动发现
    const init = await mcp.request("initialize", { protocolVersion: "2024-11-05", capabilities: {}, clientInfo: { name: "test", version: "1" } });
    assert.strictEqual(init.result.serverInfo.name, "pigui-mcp");
    const tl = await mcp.request("tools/list");
    const names = tl.result.tools.map((t) => t.name);
    for (const n of ["list_agents", "dispatch_task", "wait_turn", "send_message", "read_session", "interrupt_session", "rt_ls", "rt_read"]) {
      assert.ok(names.includes(n), "missing tool: " + n);
    }
    console.log("  [ok] MCP initialize + tools/list (8 tools) + local-service.json auto-discovery");

    const la = await mcp.call("list_agents", { includeRemote: true });
    assert.strictEqual(la.parsed.ok, true);
    assert.ok(Array.isArray(la.parsed.runners));
    assert.ok(la.parsed.hosts.some((h) => h.hostId === "remote-b" && h.online === true), "remote-b must be online in list_agents");
    console.log("  [ok] list_agents (local + remote aggregation)");

    // 2. dispatch_task → 另一订阅端实时收到事件 → wait_turn 回收
    const watcher = new TestWsClient(port, token);
    await watcher.handshake();
    watcher.sendJson({
      type: "__agent",
      action: "subscribe",
      cwd: projDir,
      sessionPath,
      fromSeq: 0,
      clientId: "mcp-watcher",
    });
    const hWatch = await watcher.nextJson();
    assert.strictEqual(hWatch.ok, true);

    const d1 = await mcp.call("dispatch_task", { cwd: projDir, sessionPath, prompt: "hello via mcp" });
    assert.strictEqual(d1.parsed.ok, true, "dispatch_task failed: " + d1.raw.result.content[0].text);
    assert.strictEqual(d1.parsed.sessionPath, sessionPath);
    assert.ok(d1.parsed.agentKind === "pi");

    const watchMsgs = await collectUntil(
      watcher,
      (m) => m.op === "event" && m.event && m.event.type === "agent_settled"
    );
    const userStarts = watchMsgs.filter(
      (m) => m.op === "event" && m.event.type === "message_start" && m.event.message && m.event.message.role === "user"
    );
    assert.ok(userStarts.length >= 1, "watcher must see the dispatched user message");
    assert.ok(
      userStarts[0].event.message.meta && userStarts[0].event.message.meta.caller === "mcp@local",
      "message_start must carry meta.caller: " + JSON.stringify(userStarts[0].event.message)
    );
    console.log("  [ok] message_start carries meta.caller (M4.4/P0-4)");

    console.log("  [ok] dispatch_task streams events to another subscriber");

    const w1 = await mcp.call("wait_turn", { sessionPath, timeoutMs: 8000 });
    assert.strictEqual(w1.parsed.status, "done");
    assert.strictEqual(w1.parsed.replyText, "echo:1:hello via mcp");
    assert.ok(w1.parsed.toolSummary && w1.parsed.toolSummary.includes("bash"));
    console.log("  [ok] wait_turn returns full turn result");

    // 3. send_message 多轮互动
    const s2 = await mcp.call("send_message", { sessionPath, message: "second turn" });
    assert.strictEqual(s2.parsed.ok, true);
    const w2 = await mcp.call("wait_turn", { sessionPath, timeoutMs: 8000 });
    assert.strictEqual(w2.parsed.status, "done");
    assert.strictEqual(w2.parsed.replyText, "echo:2:second turn");
    {
      const wSeq = await mcp.call("wait_turn", { sessionPath, fromSeq: w2.parsed.lastSeq, timeoutMs: 400 });
      assert.strictEqual(wSeq.parsed.status, "timeout", "fromSeq after last turn should time out");
      const rsIncr = await mcp.call("read_session", { sessionPath, fromSeq: w2.parsed.lastSeq, limit: 10 });
      assert.strictEqual(rsIncr.parsed.events.length, 0, "read_session fromSeq must return only newer events");
    }
    console.log("  [ok] send_message multi-turn interaction");

    // 人类客户端（无 origin）在同一复用 Hub 输入，不应被误标为外部 Agent
    {
      watcher.jsonLines.length = 0;
      watcher.sendJson({
        type: "__hub",
        op: "input",
        clientId: "mcp-watcher",
        payload: { type: "prompt", id: "human-1", message: "human direct msg" },
      });
      const hmsgs = await collectUntil(
        watcher,
        (m) => m.op === "event" && m.event && m.event.type === "agent_settled"
      );
      const hu = hmsgs.find(
        (m) => m.op === "event" && m.event && m.event.type === "message_start" && m.event.message && m.event.message.role === "user" && JSON.stringify(m.event.message.content).includes("human direct msg")
      );
      assert.ok(hu, "human user message_start missing");
      assert.ok(
        !hu.event.message.meta || !hu.event.message.meta.caller,
        "human message must not carry external caller: " + JSON.stringify(hu.event.message)
      );
      console.log("  [ok] human input in reused hub is not mislabeled as external caller");
    }

    // 4. read_session + interrupt_session
    const rs = await mcp.call("read_session", { sessionPath });
    assert.strictEqual(rs.parsed.running, false);
    assert.ok(rs.parsed.seq > 0);
    console.log("  [ok] read_session reports progress/seq");

    // 5. depth 递归防死循环拦截（默认 MAX_DISPATCH_DEPTH=1）
    const dDeep = await mcp.call("dispatch_task", { cwd: projDir, sessionPath: path.join(sFolder, "deep.jsonl"), prompt: "x", depth: 2 });
    assert.strictEqual(dDeep.isError, true, "depth>=MAX must be rejected");
    assert.ok(String(dDeep.raw.result.content[0].text).includes("depth limit"), "depth limit message expected");
    console.log("  [ok] dispatch depth recursion guard");

    // 被委派子 Agent 的 MCP（PIGUI_DISPATCH_DEPTH=1）即使自报 depth=0 也必须被拦截
    {
      const mcp2 = new McpClient([], {
        LOCALAPPDATA: lsBase,
        PIGUI_RT_HUB_HOST: "127.0.0.1",
        PIGUI_DISPATCH_DEPTH: "1",
      });
      try {
        const d0 = await mcp2.call("dispatch_task", {
          cwd: projDir,
          sessionPath: path.join(sFolder, "deep2.jsonl"),
          prompt: "x",
          depth: 0,
        });
        assert.strictEqual(d0.isError, true, "delegated agent cannot lower depth below env+1");
        assert.ok(String(d0.raw.result.content[0].text).includes("depth limit"));
      } finally {
        mcp2.close();
      }
      console.log("  [ok] PIGUI_DISPATCH_DEPTH floor enforced for delegated MCP");
    }

    const intr = await mcp.call("interrupt_session", { sessionPath });
    assert.strictEqual(intr.parsed.ok, true);
    console.log("  [ok] interrupt_session stops the session");

    // autoSession：未传 sessionPath 时由目标 Hub 在自己 sessionsRoot 下生成会话文件
    {
      const dAuto = await mcp.call("dispatch_task", { cwd: projDir, prompt: "auto session turn" });
      assert.strictEqual(dAuto.parsed.ok, true, "auto dispatch failed: " + dAuto.raw.result.content[0].text);
      assert.ok(
        dAuto.parsed.sessionPath && path.resolve(dAuto.parsed.sessionPath).startsWith(path.resolve(sessionsDir)),
        "auto session must live under target sessionsRoot, got: " + dAuto.parsed.sessionPath
      );
      assert.ok(fs.existsSync(dAuto.parsed.sessionPath), "auto session file must exist");
      const wAuto = await mcp.call("wait_turn", { sessionPath: dAuto.parsed.sessionPath, timeoutMs: 8000 });
      assert.strictEqual(wAuto.parsed.status, "done");
      console.log("  [ok] dispatch without sessionPath generates session under target sessionsRoot");
    }

    // 6. hostId 派发经 1 跳中继到远端 Hub
    const dRelay = await mcp.call("dispatch_task", {
      hostId: "remote-b",
      cwd: projDirB,
      sessionPath: sessionPathB,
      prompt: "hello remote",
    });
    assert.strictEqual(dRelay.parsed.ok, true, "relay dispatch failed: " + dRelay.raw.result.content[0].text);
    assert.strictEqual(dRelay.parsed.hostId, "remote-b");
    const wRelay = await mcp.call("wait_turn", { hostId: "remote-b", sessionPath: sessionPathB, timeoutMs: 8000 });
    assert.strictEqual(wRelay.parsed.status, "done");
    assert.strictEqual(wRelay.parsed.replyText, "echo:1:hello remote");
    {
      const deadline = Date.now() + 3000;
      while (!fs.existsSync(fakeLogB) && Date.now() < deadline) await sleep(30);
    }
    assert.ok(fs.readFileSync(fakeLogB, "utf8").includes("start "), "remote hub fakepi must have started");
    console.log("  [ok] hostId dispatch via 1-hop relay to remote hub");

    // 7. review 派发签发 workspace → rt_ls/rt_read 只读回源 + 敏感文件授权 + commit 不匹配拦截
    const wsRepo = path.join(wd, "ws_repo");
    fs.mkdirSync(wsRepo, { recursive: true });
    const runGit = (args) => {
      const r = spawnSync("git", args, { cwd: wsRepo, encoding: "utf8", windowsHide: true });
      if (r.status !== 0) throw new Error("git " + args.join(" ") + " failed: " + (r.stderr || ""));
      return String(r.stdout || "").trim();
    };
    runGit(["init", "-q"]);
    runGit(["config", "user.email", "t@e.com"]);
    runGit(["config", "user.name", "T"]);
    fs.writeFileSync(path.join(wsRepo, "main.c"), "int main(){return 0;}\nline2\nline3\n");
    fs.writeFileSync(path.join(wsRepo, "README.md"), "# ws\n");
    fs.writeFileSync(path.join(wsRepo, ".env"), "SECRET=1\n");
    runGit(["add", "-A"]);
    runGit(["commit", "-q", "-m", "c1"]);

    const dReview = await mcp.call("dispatch_task", {
      hostId: "remote-b",
      cwd: wsRepo,
      sessionPath: path.join(sFolderB, "review.jsonl"),
      prompt: "review this",
      mode: "review",
      repoAccess: "rt",
    });
    assert.strictEqual(dReview.parsed.ok, true, "review dispatch failed: " + dReview.raw.result.content[0].text);
    assert.ok(dReview.parsed.workspace && dReview.parsed.workspace.workspaceId, "review dispatch must return workspace");
    const wsId = dReview.parsed.workspace.workspaceId;
    console.log("  [ok] review dispatch signs a read-only workspace");

    const rl = await mcp.call("rt_ls", { workspaceId: wsId, path: "", depth: 2 });
    assert.strictEqual(rl.parsed.ok, true, "rt_ls failed: " + rl.raw.result.content[0].text);
    assert.ok(rl.parsed.entries.some((e) => e.path === "main.c" && e.type === "file"));
    assert.ok(rl.parsed.entries.some((e) => e.path === "README.md"));

    const rr = await mcp.call("rt_read", { workspaceId: wsId, path: "main.c", offset: 1, limit: 1 });
    assert.strictEqual(rr.parsed.ok, true, "rt_read failed: " + rr.raw.result.content[0].text);
    assert.strictEqual(rr.parsed.content, "int main(){return 0;}");
    console.log("  [ok] rt_ls/rt_read read-only backsource");

    // 敏感文件 .env 需要授权
    const rEnv = await mcp.call("rt_read", { workspaceId: wsId, path: ".env" });
    assert.strictEqual(rEnv.parsed.ok, false);
    assert.strictEqual(rEnv.parsed.code, "NEED_USER_APPROVAL");
    assert.ok(rEnv.parsed.approvalId, "approvalId missing");
    console.log("  [ok] sensitive file rt_read requires approval");

    // 用户授权（直接向本机 Hub approval_respond）
    const approver = new TestWsClient(port, token);
    await approver.handshake();
    const nonce = fs.readFileSync(path.join(wd, "ui-nonce"), "utf8").trim();
    approver.sendJson({ type: "__agent", action: "approval_respond", approvalId: rEnv.parsed.approvalId, allow: true, uiNonce: nonce });
    const rApproved = await approver.nextJson();
    assert.strictEqual(rApproved.ok, true);
    await approver.waitClose(2000);

    const rEnvOk = await mcp.call("rt_read", { workspaceId: wsId, path: ".env", approvalId: rEnv.parsed.approvalId });
    assert.strictEqual(rEnvOk.parsed.ok, true, "approved read must succeed: " + rEnvOk.raw.result.content[0].text);
    assert.strictEqual(rEnvOk.parsed.content, "SECRET=1");
    console.log("  [ok] approved sensitive-file rt_read succeeds (single-use approval)");

    // commit 变化 → 旧 workspace 失效
    fs.writeFileSync(path.join(wsRepo, "main.c"), "int main(){return 1;}\n");
    runGit(["add", "-A"]);
    runGit(["commit", "-q", "-m", "c2"]);
    const rStale = await mcp.call("rt_read", { workspaceId: wsId, path: "main.c" });
    assert.strictEqual(rStale.parsed.ok, false);
    assert.strictEqual(rStale.parsed.code, "COMMIT_MISMATCH");
    console.log("  [ok] commit change invalidates workspace (COMMIT_MISMATCH)");

    console.log("\nAll MCP Hub integration tests PASSED.");
  } finally {
    mcp.close();
    try { agent.kill(); } catch (e) { /* ignore */ }
    try { agentB.kill(); } catch (e) { /* ignore */ }
    try { fs.rmSync(wd, { recursive: true, force: true }); } catch (e) { /* ignore */ }
  }
}

main().catch((err) => {
  console.error("TEST FAILED:", err);
  process.exit(1);
});
