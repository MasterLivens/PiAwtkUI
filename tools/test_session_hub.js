#!/usr/bin/env node
// Node 侧 Session Hub + WebSocket + PIGUI2 加密集成测试（零 npm 依赖）。
// 验证：
//   1. 拒绝原始 TCP 明文、普通 HTTP、未 mask WS 帧、错误 token、握手后明文帧；
//   2. 短连接 action（ping / list_sessions / list_dirs / mkdir / delete_session / undelete_session）；
//   3. 分片 WS 帧重组与 ping/pong；
//   4. 同 session 两客户端订阅共享唯一 pi 进程，prompt 合成 user message 且去重；
//   5. response 定向单播回发起方（含无 id 与同名 id 冲突隔离），广播事件全端同序；
//   6. 断线不杀 pi、带 fromSeq 重连补发、环形缓冲淘汰触发 needResync 并重拉历史、空闲超时回收。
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

function wsEncodeClientFrame(opcode, payloadBuf, fin = true, masked = true) {
  const payload = Buffer.isBuffer(payloadBuf) ? payloadBuf : Buffer.from(payloadBuf || "");
  const len = payload.length;
  const b0 = (fin ? 0x80 : 0) | (opcode & 0x0f);
  const mbit = masked ? 0x80 : 0;
  let hdr;
  if (len < 126) {
    hdr = Buffer.from([b0, mbit | len]);
  } else if (len < 65536) {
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
      if (this.frameWaiters.length) {
        this.frameWaiters.shift().resolve({ opcode, payload });
      } else {
        this.frames.push({ opcode, payload });
      }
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
      if (this.jsonWaiters.length) {
        this.jsonWaiters.shift().resolve(obj);
      } else {
        this.jsonLines.push(obj);
      }
    }
  }

  nextFrame(timeoutMs = 3000) {
    if (this.frames.length) return Promise.resolve(this.frames.shift());
    if (this.closed) return Promise.reject(new Error("closed"));
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("frame timeout")), timeoutMs);
      this.frameWaiters.push({
        resolve: (v) => {
          clearTimeout(t);
          resolve(v);
        },
        reject: (e) => {
          clearTimeout(t);
          reject(e);
        },
      });
    });
  }

  nextJson(timeoutMs = 3000) {
    if (this.jsonLines.length) return Promise.resolve(this.jsonLines.shift());
    if (this.closed) return Promise.reject(new Error("closed"));
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("json timeout")), timeoutMs);
      this.jsonWaiters.push({
        resolve: (v) => {
          clearTimeout(t);
          resolve(v);
        },
        reject: (e) => {
          clearTimeout(t);
          reject(e);
        },
      });
    });
  }

  waitClose(timeoutMs = 3000) {
    if (this.closed) return Promise.resolve();
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error("close timeout")), timeoutMs);
      this.closeWaiters.push(() => {
        clearTimeout(t);
        resolve();
      });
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

  sendJson(obj, fragmentParts = 1) {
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
    const full = Buffer.concat([hdr, ct, tag]);
    if (fragmentParts <= 1) {
      this.sendRawFrame(0x2, full, true, true);
      return;
    }
    const step = Math.max(1, Math.floor(full.length / fragmentParts));
    let off = 0;
    let first = true;
    while (off < full.length) {
      const end = first && off + step < full.length ? off + step : Math.min(full.length, off + step);
      const isLast = end >= full.length;
      this.sendRawFrame(first ? 0x2 : 0x0, full.subarray(off, end), isLast, true);
      first = false;
      off = end;
    }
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
    proc.stderr.on("data", (d) => {
      out += d.toString("utf8");
    });
    proc.on("exit", (code) => {
      clearTimeout(timer);
      reject(new Error("agent exited early code=" + code + " out=" + out));
    });
  });
}

async function collectUntil(client, predicate, timeoutMs = 4000) {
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

async function main() {
  const wd = fs.mkdtempSync(path.join(os.tmpdir(), "pigui_hub_test_"));
  const token = "hubtesttoken0123456789abcdef";
  const sessionsDir = path.join(wd, "sessions");
  const projDir = path.join(wd, "proj");
  const trashDir = path.join(wd, "trash");
  const sFolder = path.join(sessionsDir, "proj");
  fs.mkdirSync(sFolder, { recursive: true });
  fs.mkdirSync(projDir, { recursive: true });
  const sessionPath = path.join(sFolder, "s1.jsonl");
  fs.writeFileSync(
    sessionPath,
    JSON.stringify({ type: "session", version: 3, id: "s1", cwd: projDir }) +
      "\n" +
      JSON.stringify({
        type: "message",
        id: "m1",
        parentId: null,
        message: { role: "user", content: [{ type: "text", text: "Initial title" }] },
      }) +
      "\n"
  );
  const fakeLog = path.join(wd, "fakepi.log");
  const agentLog = path.join(wd, "agent.log");

  const port = await getFreePort();
  const agent = await startAgent(port, token, {
    PIGUI_AGENT_SESSION_DIR: sessionsDir,
    PIGUI_AGENT_HOME: wd,
    PIGUI_AGENT_TRASH_DIR: trashDir,
    PIGUI_AGENT_LOG: agentLog,
    PIGUI_AGENT_NO_WEB: "1",
    PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
    FAKEPI_LOG: fakeLog,
    PIGUI_AGENT_IDLE_MS: "400",
  });

  try {
    // 1. 原始 TCP 明文必须被拒绝
    await new Promise((resolve, reject) => {
      const s = net.createConnection({ host: "127.0.0.1", port });
      let data = "";
      s.on("connect", () => s.write(`{"type":"__agent","action":"ping","token":"${token}"}\n`));
      s.on("data", (c) => (data += c.toString("utf8")));
      s.on("close", () => {
        try {
          assert.ok(!data.includes('"ok":true'), "raw TCP must be rejected");
          resolve();
        } catch (e) {
          reject(e);
        }
      });
      s.on("error", () => resolve());
    });
    console.log("  [ok] raw TCP plaintext rejected");

    // 2. 普通 HTTP 请求返回 426
    await new Promise((resolve, reject) => {
      const s = net.createConnection({ host: "127.0.0.1", port });
      let data = "";
      s.on("connect", () => s.write("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"));
      s.on("data", (c) => (data += c.toString("utf8")));
      s.on("close", () => {
        try {
          assert.ok(data.startsWith("HTTP/1.1 426"), "HTTP GET should return 426, got: " + data);
          resolve();
        } catch (e) {
          reject(e);
        }
      });
    });
    console.log("  [ok] plain HTTP GET rejected with 426");

    // 3. 未 mask 的 WS 客户端帧被拒绝
    {
      const badMask = new TestWsClient(port, token);
      await badMask.connectWs();
      badMask.sendRawFrame(0x1, Buffer.from("PIGUI2 00112233445566778899aabbccddeeff"), true, false);
      await badMask.waitClose(2000);
      console.log("  [ok] unmasked client WS frame rejected");
    }

    // 4. 错误 token 认证失败
    {
      const wrong = new TestWsClient(port, "wrong-token");
      await wrong.connectWs();
      const cnonce = crypto.randomBytes(16).toString("hex");
      wrong.sendRawFrame(0x1, Buffer.from(`PIGUI2 ${cnonce}`));
      const f1 = await wrong.nextFrame();
      assert.strictEqual(f1.opcode, 0x1);
      // 服务端返回的 proof 与客户端用错误 token 算出的不符，且发假 auth 也会被拒绝
      wrong.sendRawFrame(0x1, Buffer.from("PIGUI2-AUTH " + "0".repeat(64)));
      const f2 = await wrong.nextFrame();
      assert.ok(f2.payload.toString("utf8").includes("PIGUI2-ERR unauthorized"));
      await wrong.waitClose(2000);
      console.log("  [ok] wrong token rejected with PIGUI2-ERR unauthorized");
    }

    // 5. 握手后发送明文 text 帧被拒绝
    {
      const pt = new TestWsClient(port, token);
      await pt.handshake();
      pt.sendRawFrame(0x1, Buffer.from('{"type":"__agent","action":"ping"}\n'));
      await pt.waitClose(2000);
      console.log("  [ok] plaintext WS text frame after handshake rejected");
    }

    // 6. 短连接 action + WS ping/pong + 分片帧
    {
      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendRawFrame(0x9, Buffer.from("hi-ping"));
      const pong = await c.nextFrame();
      assert.strictEqual(pong.opcode, 0xA);
      assert.strictEqual(pong.payload.toString("utf8"), "hi-ping");
      // 分 3 片发送 ping 请求
      c.sendJson({ type: "__agent", action: "ping" }, 3);
      const r = await c.nextJson();
      assert.strictEqual(r.ok, true);
      assert.strictEqual(r.version, 1);
      assert.strictEqual(r.protocol, 2);
      await c.waitClose(2000);
      console.log("  [ok] ping + WS ping/pong + fragmented client binary frame");
    }
    {
      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendJson({ type: "__agent", action: "list_sessions" });
      const r = await c.nextJson();
      assert.strictEqual(r.ok, true);
      assert.strictEqual(r.projects.length, 1);
      assert.strictEqual(r.projects[0].sessions[0].title, "Initial title");
      await c.waitClose(2000);
      console.log("  [ok] list_sessions over encrypted WS");
    }
    {
      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendJson({ type: "__agent", action: "mkdir", path: projDir, name: "sub1" });
      const r = await c.nextJson();
      assert.strictEqual(r.ok, true);
      assert.ok(fs.existsSync(path.join(projDir, "sub1")));
      await c.waitClose(2000);

      const c2 = new TestWsClient(port, token);
      await c2.handshake();
      c2.sendJson({ type: "__agent", action: "list_dirs", path: projDir });
      const r2 = await c2.nextJson();
      assert.strictEqual(r2.ok, true);
      assert.ok(r2.dirs.some((d) => d.name === "sub1"));
      await c2.waitClose(2000);
      console.log("  [ok] mkdir + list_dirs over encrypted WS");
    }

    // 7. 两端订阅同一 session：单 pi 进程 + 用户消息合成与去重 + 流式同步 + 响应隔离
    const clientA = new TestWsClient(port, token);
    const clientB = new TestWsClient(port, token);
    await clientA.handshake();
    await clientB.handshake();

    // Windows 下测试路径分隔符差异归一化
    const altSessionPath = sessionPath.replace(/\\/g, "/");
    clientA.sendJson({
      type: "__agent",
      action: "subscribe",
      cwd: projDir,
      sessionPath,
      fromSeq: 0,
      clientId: "desktop-A",
    });
    const helloA = await clientA.nextJson();
    assert.strictEqual(helloA.type, "__hub");
    assert.strictEqual(helloA.op, "hello");
    assert.strictEqual(helloA.ok, true);
    assert.strictEqual(helloA.seq, 0);
    assert.strictEqual(helloA.needResync, false);

    clientB.sendJson({
      type: "__agent",
      action: "subscribe",
      cwd: projDir,
      sessionPath: altSessionPath,
      fromSeq: 0,
      clientId: "mobile-B",
    });
    const helloB = await clientB.nextJson();
    assert.strictEqual(helloB.op, "hello");
    assert.strictEqual(helloB.ok, true);

    // 等待假 pi 写出 start 日志，验证只启动了 1 个假 pi 进程
    {
      const deadline = Date.now() + 3000;
      while (!fs.existsSync(fakeLog) && Date.now() < deadline) await sleep(30);
    }
    const starts = fs.readFileSync(fakeLog, "utf8").split("\n").filter((l) => l.startsWith("start "));
    assert.strictEqual(starts.length, 1, "expected 1 pi process, got: " + starts.length);
    console.log("  [ok] two subscribers share single pi process");

    // A 发 prompt，A 与 B 都实时看到完全一致的事件流，且 user message_start 只出现 1 次
    clientA.sendJson({
      type: "__hub",
      op: "input",
      clientId: "desktop-A",
      payload: { type: "prompt", id: "prompt-1", message: "hello both sides" },
    });

    const msgsA = await collectUntil(
      clientA,
      (m) => m.op === "event" && m.event && m.event.type === "agent_settled"
    );
    const msgsB = await collectUntil(
      clientB,
      (m) => m.op === "event" && m.event && m.event.type === "agent_settled"
    );

    const repliesA = msgsA.filter((m) => m.op === "reply");
    const repliesB = msgsB.filter((m) => m.op === "reply");
    assert.strictEqual(repliesA.length, 1, "clientA should get prompt reply");
    assert.strictEqual(repliesA[0].requestId, "prompt-1");
    assert.strictEqual(repliesA[0].payload.id, "prompt-1");
    assert.strictEqual(repliesB.length, 0, "clientB must NOT receive clientA's reply");

    const evsA = msgsA.filter((m) => m.op === "event");
    const evsB = msgsB.filter((m) => m.op === "event");
    assert.strictEqual(evsA.length, evsB.length, "both clients must receive exact same events");
    for (let i = 0; i < evsA.length; i++) {
      assert.strictEqual(evsA[i].seq, evsB[i].seq);
      assert.strictEqual(evsA[i].event.type, evsB[i].event.type);
    }
    const userStartsA = evsA.filter(
      (m) => m.event.type === "message_start" && m.event.message && m.event.message.role === "user"
    );
    assert.strictEqual(userStartsA.length, 1, "user message_start must be deduplicated to 1");
    assert.strictEqual(userStartsA[0].event.message.content[0].text, "hello both sides");
    // 合成的 user message 应该排在最前面
    assert.strictEqual(evsA[0].event.type, "message_start");
    console.log(`  [ok] prompt synced to both clients (${evsA.length} identical events, user msg deduplicated)`);

    // 请求 ID 冲突隔离 + 无 ID 请求单播验证
    clientA.sendJson({
      type: "__hub",
      op: "input",
      clientId: "desktop-A",
      payload: { type: "echo_id", id: "dup-1", tag: "from-A" },
    });
    clientB.sendJson({
      type: "__hub",
      op: "input",
      clientId: "mobile-B",
      payload: { type: "echo_id", id: "dup-1", tag: "from-B" },
    });
    clientA.sendJson({
      type: "__hub",
      op: "input",
      clientId: "desktop-A",
      payload: { type: "get_state" },
    });
    const rA1 = await clientA.nextJson();
    const rA2 = await clientA.nextJson();
    const rB1 = await clientB.nextJson();
    assert.strictEqual(rA1.op, "reply");
    assert.strictEqual(rA1.payload.id, "dup-1");
    assert.strictEqual(rA1.payload.data.tag, "from-A");
    assert.strictEqual(rA2.op, "reply");
    assert.strictEqual(rA2.payload.command, "get_state");
    assert.strictEqual("id" in rA2.payload, false, "id-less request reply should not invent id");
    assert.strictEqual(rB1.op, "reply");
    assert.strictEqual(rB1.payload.id, "dup-1");
    assert.strictEqual(rB1.payload.data.tag, "from-B");
    console.log("  [ok] colliding request IDs and id-less requests routed cleanly to caller only");

    // 8. 断线重连带 fromSeq 补发
    const lastSeqB = evsB[evsB.length - 1].seq;
    clientB.close();
    await clientB.waitClose(2000);

    // B 断开期间 A 再发一轮 prompt
    clientA.sendJson({
      type: "__hub",
      op: "input",
      clientId: "desktop-A",
      payload: { type: "prompt", id: "prompt-2", message: "while B was offline" },
    });
    const round2A = await collectUntil(
      clientA,
      (m) => m.op === "event" && m.event && m.event.type === "agent_settled"
    );
    const round2Evs = round2A.filter((m) => m.op === "event");
    const latestSeq = round2Evs[round2Evs.length - 1].seq;

    const clientB2 = new TestWsClient(port, token);
    await clientB2.handshake();
    clientB2.sendJson({
      type: "__agent",
      action: "subscribe",
      cwd: projDir,
      sessionPath,
      fromSeq: lastSeqB,
      clientId: "mobile-B",
    });
    const helloB2 = await clientB2.nextJson();
    assert.strictEqual(helloB2.op, "hello");
    assert.strictEqual(helloB2.ok, true);
    assert.strictEqual(helloB2.needResync, false);
    assert.strictEqual(helloB2.seq, latestSeq);

    const replayed = [];
    for (let i = 0; i < round2Evs.length; i++) {
      replayed.push(await clientB2.nextJson());
    }
    assert.strictEqual(replayed[0].seq, lastSeqB + 1);
    assert.strictEqual(replayed[replayed.length - 1].seq, latestSeq);
    assert.strictEqual(replayed[0].event.message.content[0].text, "while B was offline");
    console.log(`  [ok] reconnect with fromSeq=${lastSeqB} replayed ${replayed.length} missed events`);

    // 仍只有 1 个 pi 进程
    const starts2 = fs.readFileSync(fakeLog, "utf8").split("\n").filter((l) => l.startsWith("start "));
    assert.strictEqual(starts2.length, 1);

    // 断开所有订阅者 -> 空闲超时后回收 pi 进程
    clientA.close();
    clientB2.close();
    await clientA.waitClose(2000);
    await clientB2.waitClose(2000);
    {
      const deadline = Date.now() + 3000;
      while (Date.now() < deadline) {
        const txt = fs.readFileSync(fakeLog, "utf8");
        if (txt.includes("stdin_close") || txt.includes("sigterm")) break;
        await sleep(50);
      }
    }
    const logAfterIdle = fs.readFileSync(fakeLog, "utf8");
    assert.ok(
      logAfterIdle.includes("stdin_close") || logAfterIdle.includes("sigterm"),
      "pi should be recycled after idle timeout, log:\n" + logAfterIdle
    );
    console.log("  [ok] pi recycled after all subscribers disconnected + idle timeout");

    // 9. 环形缓冲淘汰 -> needResync=true + get_entries 恢复
    const portSmall = await getFreePort();
    const agentSmall = await startAgent(portSmall, token, {
      PIGUI_AGENT_SESSION_DIR: sessionsDir,
      PIGUI_AGENT_HOME: wd,
      PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
      PIGUI_HUB_RING_MAX: "4",
      PIGUI_AGENT_IDLE_MS: "1000",
    });
    try {
      const c1 = new TestWsClient(portSmall, token);
      await c1.handshake();
      c1.sendJson({
        type: "__agent",
        action: "subscribe",
        cwd: projDir,
        sessionPath,
        fromSeq: 0,
        clientId: "c1",
      });
      await c1.nextJson(); // hello
      c1.sendJson({
        type: "__hub",
        op: "input",
        clientId: "c1",
        payload: { type: "prompt", id: "p1", message: "fill ring" },
      });
      await collectUntil(c1, (m) => m.op === "event" && m.event && m.event.type === "agent_settled");

      const c2 = new TestWsClient(portSmall, token);
      await c2.handshake();
      c2.sendJson({
        type: "__agent",
        action: "subscribe",
        cwd: projDir,
        sessionPath,
        fromSeq: 1,
        clientId: "c2",
      });
      const h2 = await c2.nextJson();
      assert.strictEqual(h2.op, "hello");
      assert.strictEqual(h2.needResync, true, "small ring overflow must set needResync=true");
      c2.sendJson({
        type: "__hub",
        op: "input",
        clientId: "c2",
        payload: { type: "get_entries", id: "ge-1" },
      });
      const ge = await c2.nextJson();
      assert.strictEqual(ge.op, "reply");
      assert.strictEqual(ge.requestId, "ge-1");
      assert.strictEqual(ge.payload.data.entries.length, 2);
      c1.close();
      c2.close();
      console.log("  [ok] ring overflow triggers needResync=true and client recovers via get_entries");
    } finally {
      agentSmall.kill();
    }

    // 10. delete_session & undelete_session
    {
      const cd = new TestWsClient(port, token);
      await cd.handshake();
      cd.sendJson({ type: "__agent", action: "delete_session", path: sessionPath });
      const rd = await cd.nextJson();
      assert.strictEqual(rd.ok, true);
      assert.ok(!fs.existsSync(sessionPath));
      await cd.waitClose(2000);

      const cu = new TestWsClient(port, token);
      await cu.handshake();
      cu.sendJson({ type: "__agent", action: "undelete_session", from: rd.path, to: sessionPath });
      const ru = await cu.nextJson();
      assert.strictEqual(ru.ok, true);
      assert.ok(fs.existsSync(sessionPath));
      await cu.waitClose(2000);
      console.log("  [ok] delete_session + undelete_session over encrypted WS");
    }

    // 11. read_image（加密拉取图片 + 拒绝非图片文件）
    {
      const pngBytes = Buffer.from(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC",
        "base64"
      );
      const imgPath = path.join(projDir, "sample.png");
      const txtPath = path.join(projDir, "secret.txt");
      fs.writeFileSync(imgPath, pngBytes);
      fs.writeFileSync(txtPath, "not an image");

      const ci = new TestWsClient(port, token);
      await ci.handshake();
      ci.sendJson({ type: "__agent", action: "read_image", path: imgPath, cwd: projDir });
      const ri = await ci.nextJson();
      assert.strictEqual(ri.ok, true);
      assert.strictEqual(ri.mimeType, "image/png");
      assert.strictEqual(Buffer.from(ri.data, "base64").equals(pngBytes), true);
      await ci.waitClose(2000);

      const cb = new TestWsClient(port, token);
      await cb.handshake();
      cb.sendJson({ type: "__agent", action: "read_image", path: txtPath, cwd: projDir });
      const rb = await cb.nextJson();
      assert.strictEqual(rb.ok, false);
      await cb.waitClose(2000);
      console.log("  [ok] read_image serves valid PNG over encrypted WS and blocks non-image files");
    }

    console.log("\nAll Node Session Hub tests PASSED.");
  } finally {
    try {
      agent.kill();
    } catch (e) {
      /* ignore */
    }
    fs.rmSync(wd, { recursive: true, force: true });
  }
}

main().catch((err) => {
  console.error("TEST FAILED:", err);
  process.exit(1);
});
