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
const { spawn, spawnSync } = require("child_process");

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

  async handshake(scopedWorkspaceId) {
    await this.connectWs();
    const cnonce = crypto.randomBytes(16).toString("hex");
    const master = secureMaster(this.token);
    const helloLine = scopedWorkspaceId
      ? `PIGUI2-RT ${scopedWorkspaceId} ${cnonce}`
      : `PIGUI2 ${cnonce}`;
    this.sendRawFrame(0x1, Buffer.from(helloLine, "utf8"));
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
    // 0. 空 token 必须拒绝启动
    await new Promise((resolve, reject) => {
      const env = Object.assign({}, process.env);
      delete env.PIGUI_AGENT_TOKEN;
      const p = spawn(
        process.execPath,
        [AGENT_JS, "--port", String(port + 1), "--bind", "127.0.0.1", "--no-mdns"],
        { env, stdio: ["ignore", "pipe", "pipe"] }
      );
      let errOut = "";
      p.stderr.on("data", (d) => (errOut += d.toString("utf8")));
      p.on("exit", (code) => {
        try {
          assert.notStrictEqual(code, 0, "empty token must fail startup");
          assert.ok(errOut.includes("--token"), "expected token error message, got: " + errOut);
          resolve();
        } catch (e) {
          reject(e);
        }
      });
    });
    console.log("  [ok] empty token rejected at agent startup");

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

    // 6b. M0：Runner 能力探测（ping.runners）+ list_agents + 房间状态追踪（agentKind/running/lastTurnEndSeq）+ 未知后端快速失败
    {
      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendJson({ type: "__agent", action: "ping" });
      const r = await c.nextJson();
      assert.strictEqual(r.ok, true);
      assert.ok(Array.isArray(r.runners), "ping must return runners array");
      const kinds = r.runners.map((x) => x.kind);
      assert.ok(kinds.includes("pi") && kinds.includes("codex") && kinds.includes("antigravity") && kinds.includes("hermes"));
      const piRun = r.runners.find((x) => x.kind === "pi");
      assert.strictEqual(piRun.available, true, "pi runner must be available (PIGUI_PI_CMD set)");
      assert.ok(Array.isArray(piRun.modes) && piRun.modes.includes("review") && piRun.modes.includes("edit"));
      await c.waitClose(2000);
      console.log("  [ok] ping exposes runners capability probe");

      const cA = new TestWsClient(port, token);
      await cA.handshake();
      cA.sendJson({ type: "__agent", action: "list_agents" });
      const rA = await cA.nextJson();
      assert.strictEqual(rA.ok, true);
      assert.strictEqual(rA.hostId, "");
      assert.ok(Array.isArray(rA.runners) && Array.isArray(rA.hubs));
      await cA.waitClose(2000);
      console.log("  [ok] list_agents returns local runners + hubs");

      // 未实现的 codex 后端必须快速失败而不是静默降级为 pi
      const cBad = new TestWsClient(port, token);
      await cBad.handshake();
      cBad.sendJson({
        type: "__agent",
        action: "subscribe",
        cwd: projDir,
        sessionPath: path.join(sFolder, "s_codex.jsonl"),
        fromSeq: 0,
        clientId: "codex-probe",
        agentKind: "codex",
      });
      const rBad = await cBad.nextJson();
      assert.strictEqual(rBad.op, "hello");
      assert.strictEqual(rBad.ok, false);
      assert.ok(String(rBad.error).includes("runner not available"), "expected runner-not-available: " + rBad.error);
      await cBad.waitClose(2000);
      console.log("  [ok] ping runners + list_agents local + unknown agentKind fails fast");
    }

    // 6c. M0：房间状态追踪（agentKind/mode/origin 透传 + running/lastTurnEndSeq）+ origin depth 归一化（独立 agent 隔离 fakepi 日志）
    {
      const wdM0 = path.join(wd, "host_m0");
      const sessionsDirM0 = path.join(wdM0, "sessions");
      const projDirM0 = path.join(wdM0, "proj_m0");
      const sFolderM0 = path.join(sessionsDirM0, "proj_m0");
      fs.mkdirSync(sFolderM0, { recursive: true });
      fs.mkdirSync(projDirM0, { recursive: true });
      const sAgents = path.join(sFolderM0, "s_agents.jsonl");
      fs.writeFileSync(
        sAgents,
        JSON.stringify({ type: "session", version: 3, id: "s-agents", cwd: projDirM0 }) + "\n"
      );
      const fakeLogM0 = path.join(wdM0, "fakepi_m0.log");
      const portM0 = await getFreePort();
      const agentM0 = await startAgent(portM0, token, {
        PIGUI_AGENT_SESSION_DIR: sessionsDirM0,
        PIGUI_AGENT_HOME: wdM0,
        PIGUI_AGENT_NO_WEB: "1",
        PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
        FAKEPI_LOG: fakeLogM0,
        PIGUI_AGENT_IDLE_MS: "400",
      });
      try {
        const cSub = new TestWsClient(portM0, token);
        await cSub.handshake();
        cSub.sendJson({
          type: "__agent",
          action: "subscribe",
          cwd: projDirM0,
          sessionPath: sAgents,
          fromSeq: 0,
          clientId: "m0-state",
          agentKind: "pi",
          mode: "review",
          model: "test-model-x",
          thinkingLevel: "high",
          origin: { clientKind: "mcp", caller: "codex@local", depth: "1.9" },
        });
        const hSub = await cSub.nextJson();
        assert.strictEqual(hSub.ok, true);
        assert.strictEqual(hSub.agentKind, "pi");
        assert.strictEqual(hSub.mode, "review");
        assert.strictEqual(hSub.model, "test-model-x");
        assert.strictEqual(hSub.thinkingLevel, "high");
        assert.strictEqual(hSub.running, false);
        assert.strictEqual(hSub.lastTurnEndSeq, 0);
        assert.ok(hSub.origin && hSub.origin.clientKind === "mcp" && hSub.origin.caller === "codex@local");
        assert.strictEqual(hSub.origin.depth, 1, "depth must be floored to integer");

        // depth 超过 MAX_DISPATCH_DEPTH（默认 1）必须被 Hub 拒绝
        {
          const cDeep = new TestWsClient(portM0, token);
          await cDeep.handshake();
          cDeep.sendJson({
            type: "__agent",
            action: "subscribe",
            cwd: projDirM0,
            sessionPath: path.join(sFolderM0, "s_deep.jsonl"),
            fromSeq: 0,
            clientId: "m0-deep",
            agentKind: "pi",
            origin: { clientKind: "mcp", caller: "deep@local", depth: 2 },
          });
          const hDeep = await cDeep.nextJson();
          assert.strictEqual(hDeep.op, "hello");
          assert.strictEqual(hDeep.ok, false, "depth>MAX must be rejected");
          assert.strictEqual(hDeep.code, "DEPTH_EXCEEDED");
          await cDeep.waitClose(2000);
        }

        // 无效 delegateToken 必须被拒绍
        {
          const cTok = new TestWsClient(portM0, token);
          await cTok.handshake();
          cTok.sendJson({
            type: "__agent",
            action: "subscribe",
            cwd: projDirM0,
            sessionPath: path.join(sFolderM0, "s_badtok.jsonl"),
            fromSeq: 0,
            clientId: "m0-badtok",
            agentKind: "pi",
            origin: { clientKind: "mcp", caller: "bad@local", depth: 0, delegateToken: "dlg_bogus_token" },
          });
          const hTok = await cTok.nextJson();
          assert.strictEqual(hTok.op, "hello");
          assert.strictEqual(hTok.ok, false);
          assert.strictEqual(hTok.code, "INVALID_DELEGATE_TOKEN");
          await cTok.waitClose(2000);
          console.log("  [ok] invalid delegateToken rejected with INVALID_DELEGATE_TOKEN");
        }

        cSub.sendJson({
          type: "__hub",
          op: "input",
          clientId: "m0-state",
          payload: { type: "prompt", id: "m0-p1", message: "turn for state tracking" },
        });
        await collectUntil(cSub, (m) => m.op === "event" && m.event && m.event.type === "agent_settled");

        const cSub2 = new TestWsClient(portM0, token);
        await cSub2.handshake();
        cSub2.sendJson({
          type: "__agent",
          action: "subscribe",
          cwd: projDirM0,
          sessionPath: sAgents,
          fromSeq: 0,
          clientId: "m0-state-2",
        });
        const hSub2 = await cSub2.nextJson();
        assert.strictEqual(hSub2.ok, true);
        assert.strictEqual(hSub2.agentKind, "pi");
        assert.strictEqual(hSub2.running, false, "running must be false after agent_settled");
        assert.ok(hSub2.lastTurnEndSeq > 0, "lastTurnEndSeq must advance after a turn");
        cSub2.close();

        const cAg = new TestWsClient(portM0, token);
        await cAg.handshake();
        cAg.sendJson({ type: "__agent", action: "list_agents" });
        const rAg = await cAg.nextJson();
        const hubEntry = (rAg.hubs || []).find((h) => h.sessionPath === sAgents);
        assert.ok(hubEntry, "active hub must appear in list_agents");
        assert.strictEqual(hubEntry.agentKind, "pi");
        assert.strictEqual(hubEntry.running, false);
        assert.ok(hubEntry.seq > 0);
        await cAg.waitClose(2000);
        await cSub.close();
        console.log("  [ok] room state tracking (agentKind/running/lastTurnEndSeq) + origin depth normalization");
      } finally {
        try { agentM0.kill(); } catch (e) { /* ignore */ }
      }
    }

    // 6d. M0：只读回源工作区（open_workspace / rt_ls / rt_read + 路径逃逸 / 敏感文件 / 非文本 / commit 失效拦截）
    {
      const wsRepo = path.join(wd, "ws_repo");
      fs.mkdirSync(wsRepo, { recursive: true });
      const runGit = (args) => {
        const r = spawnSync("git", args, { cwd: wsRepo, encoding: "utf8", windowsHide: true });
        if (r.status !== 0) throw new Error("git " + args.join(" ") + " failed: " + (r.stderr || ""));
        return String(r.stdout || "").trim();
      };
      runGit(["init", "-q"]);
      runGit(["config", "user.email", "test@example.com"]);
      runGit(["config", "user.name", "Test"]);
      fs.writeFileSync(path.join(wsRepo, "main.c"), "int main(){return 0;}\nline2\nline3\nline4\n");
      fs.writeFileSync(path.join(wsRepo, "README.md"), "# ws repo\n");
      fs.mkdirSync(path.join(wsRepo, "src"));
      fs.writeFileSync(path.join(wsRepo, "src", "util.c"), "// util\n");
      fs.mkdirSync(path.join(wsRepo, ".github", "workflows"), { recursive: true });
      fs.writeFileSync(path.join(wsRepo, ".github", "workflows", "ci.yml"), "name: ci\n");
      runGit(["add", "-A"]);
      runGit(["commit", "-q", "-m", "init"]);

      const c = new TestWsClient(port, token);
      await c.handshake();
      c.sendJson({ type: "__agent", action: "open_workspace", cwd: wsRepo, mode: "review", sessionPath: "t-session" });
      const r = await c.nextJson();
      assert.strictEqual(r.ok, true, "open_workspace must succeed: " + JSON.stringify(r));
      assert.ok(r.workspace && r.workspace.workspaceId, "workspaceId missing");
      assert.ok(r.workspace.commit && r.workspace.treeDigest, "commit/treeDigest missing");
      const wsId = r.workspace.workspaceId;
      assert.ok(r.workspace.rtToken, "rtToken missing from workspace");
      const rtToken = r.workspace.rtToken;
      await c.waitClose(2000);

      // 受限 PIGUI2-RT 凭证：仅能对绑定 workspace 调用 rt_ls/rt_read
      {
        const c2w = new TestWsClient(port, token);
        await c2w.handshake();
        c2w.sendJson({ type: "__agent", action: "open_workspace", cwd: wsRepo, mode: "review", sessionPath: "t-session-2" });
        const r2w = await c2w.nextJson();
        assert.strictEqual(r2w.ok, true);
        const wsId2 = r2w.workspace.workspaceId;
        await c2w.waitClose(2000);

        {
          const sc = new TestWsClient(port, rtToken);
          await sc.handshake(wsId);
          sc.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: "main.c" });
          const rSc = await sc.nextJson();
          assert.strictEqual(rSc.ok, true, "scoped rt_read own workspace must succeed: " + JSON.stringify(rSc));
          await sc.waitClose(2000);
        }
        {
          const sc2 = new TestWsClient(port, rtToken);
          await sc2.handshake(wsId);
          sc2.sendJson({ type: "__agent", action: "ping" });
          const rPing = await sc2.nextJson();
          assert.strictEqual(rPing.ok, false, "scoped connection must not call ping");
          assert.strictEqual(rPing.code, "READONLY_MODE_ONLY");
          await sc2.waitClose(2000);
        }
        {
          const sc3 = new TestWsClient(port, rtToken);
          await sc3.handshake(wsId);
          sc3.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId2, path: "main.c" });
          const rCross = await sc3.nextJson();
          assert.strictEqual(rCross.ok, false, "scoped connection must not read other workspace");
          assert.strictEqual(rCross.code, "READONLY_MODE_ONLY");
          await sc3.waitClose(2000);
        }

        // 错误凭证（用主 token 当 scoped token）应握手失败
        {
          const badSc = new TestWsClient(port, token);
          let failed = false;
          try {
            await badSc.handshake(wsId);
          } catch (e) {
            failed = true;
          }
          assert.strictEqual(failed, true, "scoped handshake with wrong token must fail");
          try { badSc.close(); } catch (e) { /* ignore */ }
        }
        console.log("  [ok] scoped PIGUI2-RT credential restricted to bound workspace rt tools");
      }

      const c1 = new TestWsClient(port, token);
      await c1.handshake();
      c1.sendJson({ type: "__agent", action: "rt_ls", workspaceId: wsId, path: "", depth: 2 });
      const r1 = await c1.nextJson();
      assert.strictEqual(r1.ok, true, "rt_ls root must succeed: " + JSON.stringify(r1));
      assert.ok(r1.entries.some((e) => e.path === "main.c" && e.type === "file"), "main.c missing in rt_ls");
      assert.ok(r1.entries.some((e) => e.path === "src" && e.type === "dir"), "src dir missing in rt_ls");
      await c1.waitClose(2000);

      const c2 = new TestWsClient(port, token);
      await c2.handshake();
      c2.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: "main.c", offset: 2, limit: 2 });
      const r2 = await c2.nextJson();
      assert.strictEqual(r2.ok, true, "rt_read must succeed: " + JSON.stringify(r2));
      assert.strictEqual(r2.totalLines, 4);
      assert.strictEqual(r2.content, "line2\nline3");
      await c2.waitClose(2000);

      // .github 正常路径不应被 .git 误杀
      {
        const cGh = new TestWsClient(port, token);
        await cGh.handshake();
        cGh.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: ".github/workflows/ci.yml" });
        const rGh = await cGh.nextJson();
        assert.strictEqual(rGh.ok, true, ".github path must be readable: " + JSON.stringify(rGh));
        assert.strictEqual(rGh.content, "name: ci");
        await cGh.waitClose(2000);
      }

      const c3 = new TestWsClient(port, token);
      await c3.handshake();
      c3.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: "../outside.txt" });
      const r3 = await c3.nextJson();
      assert.strictEqual(r3.ok, false);
      assert.strictEqual(r3.code, "NEED_USER_APPROVAL");
      assert.ok(r3.approvalId && r3.requestedPath, "path escape must yield an approval request");
      await c3.waitClose(2000);

      const c4 = new TestWsClient(port, token);
      await c4.handshake();
      c4.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: ".git/config" });
      const r4 = await c4.nextJson();
      assert.strictEqual(r4.ok, false);
      assert.ok(["OUT_OF_WORKSPACE", "NOT_FOUND"].includes(r4.code), "expected .git block, got " + r4.code);
      await c4.waitClose(2000);

      // 新增敏感文件并 commit（旧 workspace 因 commit 变化失效）
      fs.writeFileSync(path.join(wsRepo, ".env"), "SECRET=1\n");
      runGit(["add", "-A"]);
      runGit(["commit", "-q", "-m", "add env"]);
      const c5 = new TestWsClient(port, token);
      await c5.handshake();
      c5.sendJson({ type: "__agent", action: "open_workspace", cwd: wsRepo, mode: "review", sessionPath: "t-session" });
      const r5 = await c5.nextJson();
      assert.strictEqual(r5.ok, true);
      const wsId2 = r5.workspace.workspaceId;
      await c5.waitClose(2000);

      const c6 = new TestWsClient(port, token);
      await c6.handshake();
      c6.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId2, path: ".env" });
      const r6 = await c6.nextJson();
      assert.strictEqual(r6.ok, false);
      assert.strictEqual(r6.code, "NEED_USER_APPROVAL");
      await c6.waitClose(2000);

      // 二进制/非文本拒绝
      fs.writeFileSync(path.join(wsRepo, "img.png"), Buffer.from([0x89, 0x50, 0x4e, 0x47, 0, 0, 0, 0]));
      runGit(["add", "-A"]);
      runGit(["commit", "-q", "-m", "add png"]);
      const c7 = new TestWsClient(port, token);
      await c7.handshake();
      c7.sendJson({ type: "__agent", action: "open_workspace", cwd: wsRepo, mode: "review", sessionPath: "t-session" });
      const r7 = await c7.nextJson();
      const wsId3 = r7.workspace.workspaceId;
      await c7.waitClose(2000);
      const c8 = new TestWsClient(port, token);
      await c8.handshake();
      c8.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId3, path: "img.png" });
      const r8 = await c8.nextJson();
      assert.strictEqual(r8.ok, false);
      assert.strictEqual(r8.code, "NOT_TEXT");
      await c8.waitClose(2000);

      // 旧 workspace 在 commit 变化后失效
      const c9 = new TestWsClient(port, token);
      await c9.handshake();
      c9.sendJson({ type: "__agent", action: "rt_ls", workspaceId: wsId2, path: "" });
      const r9 = await c9.nextJson();
      assert.strictEqual(r9.ok, false);
      assert.strictEqual(r9.code, "COMMIT_MISMATCH");
      await c9.waitClose(2000);

      // 不存在 workspace
      const c10 = new TestWsClient(port, token);
      await c10.handshake();
      c10.sendJson({ type: "__agent", action: "rt_read", workspaceId: "ws_deadbeef", path: "main.c" });
      const r10 = await c10.nextJson();
      assert.strictEqual(r10.ok, false);
      assert.strictEqual(r10.code, "WORKSPACE_NOT_FOUND");
      await c10.waitClose(2000);

      console.log("  [ok] rt_ls/rt_read read-only workspace + path-escape/sensitive/non-text/commit-mismatch guards");
    }

    // 6e. M0：review 派发仓库一致性（同 commit 本地 checkout / rt 回源 / 不匹配快速失败）+ subscribe 透传 workspace
    {
      const wd8 = path.join(wd, "host_m08");
      const sessionsDir8 = path.join(wd8, "sessions");
      const projDir8 = path.join(wd8, "proj8");
      const sFolder8 = path.join(sessionsDir8, "proj8");
      fs.mkdirSync(sFolder8, { recursive: true });
      fs.mkdirSync(projDir8, { recursive: true });
      const runGit8 = (cwd, args) => {
        const r = spawnSync("git", args, { cwd, encoding: "utf8", windowsHide: true });
        if (r.status !== 0) throw new Error("git " + args.join(" ") + " failed: " + (r.stderr || ""));
        return String(r.stdout || "").trim();
      };
      runGit8(projDir8, ["init", "-q"]);
      runGit8(projDir8, ["config", "user.email", "t@e.com"]);
      runGit8(projDir8, ["config", "user.name", "T"]);
      fs.writeFileSync(path.join(projDir8, "a.c"), "int a;\n");
      runGit8(projDir8, ["add", "-A"]);
      runGit8(projDir8, ["commit", "-q", "-m", "c1"]);

      const otherRepo = path.join(wd8, "other_repo");
      fs.mkdirSync(otherRepo, { recursive: true });
      runGit8(otherRepo, ["init", "-q"]);
      runGit8(otherRepo, ["config", "user.email", "t@e.com"]);
      runGit8(otherRepo, ["config", "user.name", "T"]);
      fs.writeFileSync(path.join(otherRepo, "b.c"), "int b;\n");
      runGit8(otherRepo, ["add", "-A"]);
      runGit8(otherRepo, ["commit", "-q", "-m", "other"]);

      const nonGit = path.join(wd8, "nongit");
      fs.mkdirSync(nonGit, { recursive: true });

      const fakeLog8 = path.join(wd8, "fakepi8.log");
      const port8 = await getFreePort();
      const agent8 = await startAgent(port8, token, {
        PIGUI_AGENT_SESSION_DIR: sessionsDir8,
        PIGUI_AGENT_HOME: wd8,
        PIGUI_AGENT_NO_WEB: "1",
        PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
        FAKEPI_LOG: fakeLog8,
        PIGUI_AGENT_IDLE_MS: "400",
      });
      try {
        const c = new TestWsClient(port8, token);
        await c.handshake();
        c.sendJson({ type: "__agent", action: "open_workspace", cwd: projDir8, mode: "review", sessionPath: "t-session" });
        const r = await c.nextJson();
        assert.strictEqual(r.ok, true);
        const ws = r.workspace;
        await c.waitClose(2000);

        const cBad = new TestWsClient(port8, token);
        await cBad.handshake();
        cBad.sendJson({
          type: "__agent", action: "subscribe", cwd: otherRepo,
          sessionPath: path.join(sFolder8, "bad.jsonl"), fromSeq: 0, clientId: "m08-bad",
          agentKind: "pi", mode: "review", repoAccess: "local", workspace: ws,
        });
        const hBad = await cBad.nextJson();
        assert.strictEqual(hBad.op, "hello");
        assert.strictEqual(hBad.ok, false);
        assert.strictEqual(hBad.code, "COMMIT_MISMATCH");
        await cBad.waitClose(2000);

        const cNg = new TestWsClient(port8, token);
        await cNg.handshake();
        cNg.sendJson({
          type: "__agent", action: "subscribe", cwd: nonGit,
          sessionPath: path.join(sFolder8, "nongit.jsonl"), fromSeq: 0, clientId: "m08-nongit",
          agentKind: "pi", mode: "review", repoAccess: "local", workspace: ws,
        });
        const hNg = await cNg.nextJson();
        assert.strictEqual(hNg.ok, false);
        assert.strictEqual(hNg.code, "REPO_NOT_AVAILABLE");
        await cNg.waitClose(2000);

        const cOk = new TestWsClient(port8, token);
        await cOk.handshake();
        cOk.sendJson({
          type: "__agent", action: "subscribe", cwd: projDir8,
          sessionPath: path.join(sFolder8, "ok.jsonl"), fromSeq: 0, clientId: "m08-ok",
          agentKind: "pi", mode: "review", repoAccess: "local", workspace: ws,
        });
        const hOk = await cOk.nextJson();
        assert.strictEqual(hOk.ok, true);
        assert.strictEqual(hOk.workspace && hOk.workspace.workspaceId, ws.workspaceId);
        assert.strictEqual(hOk.useRt, false);
        await cOk.close();

        const cRt = new TestWsClient(port8, token);
        await cRt.handshake();
        cRt.sendJson({
          type: "__agent", action: "subscribe", cwd: nonGit,
          sessionPath: path.join(sFolder8, "rt.jsonl"), fromSeq: 0, clientId: "m08-rt",
          agentKind: "pi", mode: "review", repoAccess: "rt", workspace: ws,
        });
        const hRt = await cRt.nextJson();
        assert.strictEqual(hRt.ok, true);
        assert.strictEqual(hRt.useRt, true);
        await cRt.close();

        console.log("  [ok] review repo consistency (local same-commit / rt backsource / mismatch fail-fast) + workspace passthrough");
      } finally {
        try { agent8.kill(); } catch (e) { /* ignore */ }
      }
    }

    // 6f. M0：工作区外/敏感文件访问的用户授权（approval_request 事件 + approval_respond + approvalId 单次有效 + 审计）
    {
      const wd9 = path.join(wd, "host_m09");
      const sessionsDir9 = path.join(wd9, "sessions");
      const projDir9 = path.join(wd9, "proj9");
      const sFolder9 = path.join(sessionsDir9, "proj9");
      fs.mkdirSync(sFolder9, { recursive: true });
      fs.mkdirSync(projDir9, { recursive: true });
      const runGit9 = (cwd, args) => {
        const r = spawnSync("git", args, { cwd, encoding: "utf8", windowsHide: true });
        if (r.status !== 0) throw new Error("git " + args.join(" ") + " failed: " + (r.stderr || ""));
        return String(r.stdout || "").trim();
      };
      runGit9(projDir9, ["init", "-q"]);
      runGit9(projDir9, ["config", "user.email", "t@e.com"]);
      runGit9(projDir9, ["config", "user.name", "T"]);
      fs.writeFileSync(path.join(projDir9, "main.c"), "int main(){return 0;}\n");
      fs.writeFileSync(path.join(projDir9, ".env"), "TOKEN=supersecret\n");
      const outsideSecret = path.join(wd9, "outside_secret.txt");
      fs.writeFileSync(outsideSecret, "external secret\n");
      runGit9(projDir9, ["add", "-A"]);
      runGit9(projDir9, ["commit", "-q", "-m", "c1"]);

      const fakeLog9 = path.join(wd9, "fakepi9.log");
      const auditLog9 = path.join(wd9, "audit.log");
      const port9 = await getFreePort();
      const agent9 = await startAgent(port9, token, {
        PIGUI_AGENT_SESSION_DIR: sessionsDir9,
        PIGUI_AGENT_HOME: wd9,
        PIGUI_AGENT_NO_WEB: "1",
        PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
        FAKEPI_LOG: fakeLog9,
        PIGUI_AGENT_AUDIT_LOG: auditLog9,
        PIGUI_UI_NONCE_FILE: path.join(wd9, "ui-nonce"),
        PIGUI_AGENT_IDLE_MS: "400",
      });
      try {
        // 一个在线订阅者：用于接收 approval_request 广播（模拟源主机 piGui 授权卡片）
        const sub = new TestWsClient(port9, token);
        await sub.handshake();
        sub.sendJson({
          type: "__agent", action: "subscribe", cwd: projDir9,
          sessionPath: path.join(sFolder9, "watch.jsonl"), fromSeq: 0, clientId: "approval-watch",
        });
        const hWatch = await sub.nextJson();
        assert.strictEqual(hWatch.ok, true);

        const c = new TestWsClient(port9, token);
        await c.handshake();
        c.sendJson({ type: "__agent", action: "open_workspace", cwd: projDir9, mode: "review", sessionPath: "t-session" });
        const r = await c.nextJson();
        assert.strictEqual(r.ok, true);
        const wsId = r.workspace.workspaceId;
        await c.waitClose(2000);

        const askRead = async (path_) => {
          const cc = new TestWsClient(port9, token);
          await cc.handshake();
          cc.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: path_ });
          const rr = await cc.nextJson();
          await cc.waitClose(2000);
          return rr;
        };
        const respond = async (approvalId, allow) => {
          const noncePath = path.join(wd9, "ui-nonce");
          const nonce = fs.existsSync(noncePath) ? fs.readFileSync(noncePath, "utf8").trim() : "";
          const cc = new TestWsClient(port9, token);
          await cc.handshake();
          cc.sendJson({ type: "__agent", action: "approval_respond", approvalId, allow, uiNonce: nonce });
          const rr = await cc.nextJson();
          await cc.waitClose(2000);
          return rr;
        };

        // 敏感文件 .env → NEED_USER_APPROVAL，且在线订阅者收到 approval_request 广播
        const r1 = await askRead(".env");
        assert.strictEqual(r1.ok, false);
        assert.strictEqual(r1.code, "NEED_USER_APPROVAL");
        assert.ok(r1.approvalId, "approvalId missing");
        const reqEvt = await sub.nextJson(3000);
        assert.strictEqual(reqEvt.op, "approval_request");
        assert.strictEqual(reqEvt.approval.approvalId, r1.approvalId);
        assert.ok(reqEvt.approval.requestedPath.includes(".env"));

        // list_approvals 需要本地 UI nonce；带 nonce 时可拉取待审批列表
        {
          const laNo = new TestWsClient(port9, token);
          await laNo.handshake();
          laNo.sendJson({ type: "__agent", action: "list_approvals" });
          const rLaNo = await laNo.nextJson();
          assert.strictEqual(rLaNo.ok, false, "list_approvals without nonce must be rejected");
          await laNo.waitClose(2000);

          const laOk = new TestWsClient(port9, token);
          await laOk.handshake();
          const nonceLa = fs.existsSync(path.join(wd9, "ui-nonce"))
            ? fs.readFileSync(path.join(wd9, "ui-nonce"), "utf8").trim()
            : "";
          laOk.sendJson({ type: "__agent", action: "list_approvals", uiNonce: nonceLa });
          const rLaOk = await laOk.nextJson();
          assert.strictEqual(rLaOk.ok, true, "list_approvals with nonce must succeed");
          assert.ok(
            Array.isArray(rLaOk.approvals) && rLaOk.approvals.some((a) => a.approvalId === r1.approvalId),
            "pending approval must be listed"
          );
          await laOk.waitClose(2000);
          console.log("  [ok] list_approvals requires UI nonce and returns pending approvals");
        }

        // 没有本地 UI nonce 的 approval_respond 必须被拒绍（防自审批）
        {
          const ccNo = new TestWsClient(port9, token);
          await ccNo.handshake();
          ccNo.sendJson({ type: "__agent", action: "approval_respond", approvalId: r1.approvalId, allow: true });
          const rNo = await ccNo.nextJson();
          assert.strictEqual(rNo.ok, false, "approval_respond without uiNonce must be rejected");
          await ccNo.waitClose(2000);
        }

        // 拒绝 -> 重试被拒绝
        await respond(r1.approvalId, false);
        const ccDeny = new TestWsClient(port9, token);
        await ccDeny.handshake();
        ccDeny.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: ".env", approvalId: r1.approvalId });
        const rDeny = await ccDeny.nextJson();
        assert.strictEqual(rDeny.ok, false);
        assert.strictEqual(rDeny.code, "APPROVAL_DENIED");
        await ccDeny.waitClose(2000);

        // 允许 -> 重试读取成功（单次有效）
        const r2 = await askRead(".env");
        assert.strictEqual(r2.code, "NEED_USER_APPROVAL");
        await sub.nextJson(3000); // 消费第二次 approval_request 广播
        await respond(r2.approvalId, true);
        const ccOk = new TestWsClient(port9, token);
        await ccOk.handshake();
        ccOk.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: ".env", approvalId: r2.approvalId });
        const rOk = await ccOk.nextJson();
        assert.strictEqual(rOk.ok, true, "approved read must succeed: " + JSON.stringify(rOk));
        assert.strictEqual(rOk.content, "TOKEN=supersecret");
        await ccOk.waitClose(2000);

        // 单次有效：第二次用同一 approvalId 必须失败
        const ccAgain = new TestWsClient(port9, token);
        await ccAgain.handshake();
        ccAgain.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: ".env", approvalId: r2.approvalId });
        const rAgain = await ccAgain.nextJson();
        assert.strictEqual(rAgain.ok, false);
        assert.strictEqual(rAgain.code, "APPROVAL_EXPIRED");
        await ccAgain.waitClose(2000);

        // 工作区外文件：越界 -> 授权 -> 读取成功
        const r3 = await askRead("../outside_secret.txt");
        assert.strictEqual(r3.ok, false);
        assert.strictEqual(r3.code, "NEED_USER_APPROVAL");
        await sub.nextJson(3000); // 消费 approval_request
        await respond(r3.approvalId, true);
        const ccOut = new TestWsClient(port9, token);
        await ccOut.handshake();
        ccOut.sendJson({ type: "__agent", action: "rt_read", workspaceId: wsId, path: "../outside_secret.txt", approvalId: r3.approvalId });
        const rOut = await ccOut.nextJson();
        assert.strictEqual(rOut.ok, true, "out-of-workspace approved read must succeed: " + JSON.stringify(rOut));
        assert.strictEqual(rOut.content, "external secret");
        await ccOut.waitClose(2000);

        // rt_ls 工作区外访问也必须走授权流程
        {
          const ccLs = new TestWsClient(port9, token);
          await ccLs.handshake();
          ccLs.sendJson({ type: "__agent", action: "rt_ls", workspaceId: wsId, path: ".." });
          const rLsAsk = await ccLs.nextJson();
          await ccLs.waitClose(2000);
          assert.strictEqual(rLsAsk.ok, false);
          assert.strictEqual(rLsAsk.code, "NEED_USER_APPROVAL");
          await sub.nextJson(3000); // 消费 approval_request 广播
          await respond(rLsAsk.approvalId, true);
          const ccLs2 = new TestWsClient(port9, token);
          await ccLs2.handshake();
          ccLs2.sendJson({ type: "__agent", action: "rt_ls", workspaceId: wsId, path: "..", approvalId: rLsAsk.approvalId });
          const rLsOk = await ccLs2.nextJson();
          await ccLs2.waitClose(2000);
          assert.strictEqual(rLsOk.ok, true, "approved out-of-workspace rt_ls must succeed: " + JSON.stringify(rLsOk));
          assert.ok(
            rLsOk.entries.some((e) => e.path === "outside_secret.txt"),
            "approved listing must include outside file: " + JSON.stringify(rLsOk)
          );
        }

        // symlink 指向工作区外：审批路径必须显示 realpath（而非词法上的工作区内路径）
        {
          const linkPath = path.join(projDir9, "link_to_outside.txt");
          let linked = false;
          try {
            fs.symlinkSync(outsideSecret, linkPath);
            linked = true;
          } catch (e) {
            /* Windows 无权限时跳过 */
          }
          if (linked) {
            const rSym = await askRead("link_to_outside.txt");
            assert.strictEqual(rSym.ok, false);
            assert.strictEqual(rSym.code, "NEED_USER_APPROVAL");
            const norm = (p) => path.resolve(p).toLowerCase();
            assert.strictEqual(
              norm(rSym.requestedPath),
              norm(outsideSecret),
              "symlink approval must show realpath target, got: " + rSym.requestedPath
            );
            await sub.nextJson(3000);
          }
        }

        await sub.close();

        // 审计日志包含请求/决定/消费记录
        const audit = fs.readFileSync(auditLog9, "utf8");
        assert.ok(audit.includes("approval_request"), "audit must log approval_request");
        assert.ok(audit.includes("approval_decision"), "audit must log approval_decision");
        assert.ok(audit.includes("approval_consume"), "audit must log approval_consume");
        console.log("  [ok] out-of-workspace/sensitive access user approval (request/respond/single-use/audit)");
      } finally {
        try { agent9.kill(); } catch (e) { /* ignore */ }
      }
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

    // 排队中的消息（disposition=queued）不得提前广播 user message_start 到聊天区
    clientA.sendJson({
      type: "__hub",
      op: "input",
      clientId: "desktop-A",
      payload: { type: "prompt", id: "queued-1", message: "queue_only check" },
    });
    const qMsgsA = await collectUntil(
      clientA,
      (m) => m.op === "reply" && m.requestId === "queued-1"
    );
    assert.strictEqual(qMsgsA[qMsgsA.length - 1].payload.data.disposition, "queued");
    await sleep(80);
    const leakedEvsA = qMsgsA.filter(
      (m) => m.op === "event" && m.event && m.event.type === "message_start"
    );
    assert.strictEqual(leakedEvsA.length, 0, "queued prompt must NOT prematurely emit user message_start");
    console.log("  [ok] queued prompt (disposition=queued) does not prematurely appear in chat");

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

    // 7b. 多订阅者共享同一 Hub 时，switch_session / new_session 必须被拒绝，防止串台
    {
      clientA.sendJson({
        type: "__hub",
        op: "input",
        clientId: "desktop-A",
        payload: { type: "switch_session", id: "sw-multi-1", sessionPath: path.join(sFolder, "other.jsonl") },
      });
      const rSw = await clientA.nextJson(3000);
      assert.strictEqual(rSw.op, "reply");
      assert.strictEqual(rSw.requestId, "sw-multi-1");
      assert.strictEqual(rSw.payload.success, false, "switch_session on multi-subscriber hub must fail");

      clientA.sendJson({
        type: "__hub",
        op: "input",
        clientId: "desktop-A",
        payload: { type: "new_session", id: "new-multi-1" },
      });
      const rNew = await clientA.nextJson(3000);
      assert.strictEqual(rNew.op, "reply");
      assert.strictEqual(rNew.requestId, "new-multi-1");
      assert.strictEqual(rNew.payload.success, false, "new_session on multi-subscriber hub must fail");

      clientA.sendJson({
        type: "__hub",
        op: "input",
        clientId: "desktop-A",
        payload: { type: "fork", id: "fork-multi-1", entryId: "e-1" },
      });
      const rFork = await clientA.nextJson(3000);
      assert.strictEqual(rFork.op, "reply");
      assert.strictEqual(rFork.requestId, "fork-multi-1");
      assert.strictEqual(rFork.payload.success, false, "fork on multi-subscriber hub must fail");

      clientA.sendJson({
        type: "__hub",
        op: "input",
        clientId: "desktop-A",
        payload: { type: "clone", id: "clone-multi-1", entryId: "e-1" },
      });
      const rClone = await clientA.nextJson(3000);
      assert.strictEqual(rClone.op, "reply");
      assert.strictEqual(rClone.requestId, "clone-multi-1");
      assert.strictEqual(rClone.payload.success, false, "clone on multi-subscriber hub must fail");
      console.log("  [ok] multi-subscriber hub rejects switch_session, new_session, fork, and clone upfront");
    }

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

    // 8b. 缺省 session 头的 .jsonl 能恢复标题并继承同目录兄弟 cwd；delete_session 能停掉活跃 Hub 再删文件
    {
      const brokenPath = path.join(sFolder, "s_headerless.jsonl");
      fs.writeFileSync(
        brokenPath,
        JSON.stringify({
          type: "message",
          id: "bh1",
          message: { role: "user", content: [{ type: "text", text: "Headerless Remote Title" }] },
        }) + "\n"
      );
      const cl = new TestWsClient(port, token);
      await cl.handshake();
      cl.sendJson({ type: "__agent", action: "list_sessions" });
      const rl = await cl.nextJson(3000);
      assert.strictEqual(rl.ok, true);
      assert.strictEqual(rl.projects.length, 1, "headerless session must inherit sibling project cwd");
      const foundBroken = rl.projects[0].sessions.find((s) => path.basename(s.path) === "s_headerless.jsonl");
      const foundValid = rl.projects[0].sessions.find((s) => path.basename(s.path) === "s1.jsonl");
      assert.ok(foundBroken, "headerless session should be listed");
      assert.strictEqual(foundBroken.title, "Headerless Remote Title");
      assert.strictEqual(foundBroken.cwd, projDir);
      assert.strictEqual(foundBroken.damaged, true, "headerless session must be marked damaged=true");
      assert.ok(foundValid, "valid session should be listed");
      assert.strictEqual(foundValid.damaged, false, "valid session must have damaged=false");
      await cl.waitClose(2000);

      // 订阅该会话使 Hub 处于活跃状态，先验证 stop_session 等待子进程退出，再发 delete_session
      const cSub = new TestWsClient(port, token);
      await cSub.handshake();
      cSub.sendJson({
        type: "__agent",
        action: "subscribe",
        cwd: projDir,
        sessionPath: brokenPath,
        fromSeq: 0,
        clientId: "del-sub",
      });
      const hDel = await cSub.nextJson(3000);
      assert.strictEqual(hDel.op, "hello");
      assert.strictEqual(hDel.ok, true);

      const cStop = new TestWsClient(port, token);
      await cStop.handshake();
      cStop.sendJson({ type: "__agent", action: "stop_session", path: brokenPath });
      const rStop = await cStop.nextJson(5000);
      assert.strictEqual(rStop.ok, true, "stop_session must succeed: " + JSON.stringify(rStop));
      assert.strictEqual(rStop.stopped, true, "stop_session must report active hub stopped");
      await cStop.waitClose(2000);
      await cSub.waitClose(3000);

      const cDel = new TestWsClient(port, token);
      await cDel.handshake();
      cDel.sendJson({ type: "__agent", action: "delete_session", path: brokenPath });
      const rDel = await cDel.nextJson(5000);
      assert.strictEqual(rDel.ok, true, "delete_session must succeed: " + JSON.stringify(rDel));
      assert.ok(!fs.existsSync(brokenPath), "deleted session file must be moved out");
      await cDel.waitClose(2000);
      console.log("  [ok] headerless session marked damaged=true & stop_session/delete_session waits for Hub exit");
    }

    // 8c. ephemeral:N 新会话通过 get_state 绑定真实路径后，stop_session/delete_session 能精准停掉该 Hub，
    //     且 --trash-dir CLI 参数控制回收目录位置
    {
      const portEph = await getFreePort();
      const customTrash = path.join(wd, "custom_cli_trash");
      const ephFile = path.join(sFolder, "s_ephemeral_created.jsonl");
      const ephEnv = Object.assign({}, process.env, {
        PIGUI_AGENT_SESSION_DIR: sessionsDir,
        PIGUI_AGENT_HOME: wd,
        PIGUI_AGENT_NO_WEB: "1",
        PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
        FAKEPI_NEW_SESSION_FILE: ephFile,
        PIGUI_AGENT_IDLE_MS: "5000",
      });
      delete ephEnv.PIGUI_AGENT_TRASH_DIR;
      const agentEph = await new Promise((resolve, reject) => {
        const proc = spawn(
          process.execPath,
          [
            AGENT_JS,
            "--port",
            String(portEph),
            "--token",
            token,
            "--bind",
            "127.0.0.1",
            "--no-mdns",
            "--trash-dir",
            customTrash,
          ],
          { env: ephEnv, stdio: ["ignore", "pipe", "pipe"] }
        );
        let out = "";
        const timer = setTimeout(() => reject(new Error("agentEph timeout: " + out)), 6000);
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
          reject(new Error("agentEph exited early code=" + code + " out=" + out));
        });
      });
      try {
        // 不传 sessionPath（新建会话 -> ephemeral:N）
        const cEph = new TestWsClient(portEph, token);
        await cEph.handshake();
        cEph.sendJson({
          type: "__agent",
          action: "subscribe",
          cwd: projDir,
          fromSeq: 0,
          clientId: "eph-client",
        });
        const hEph = await cEph.nextJson(3000);
        assert.strictEqual(hEph.op, "hello");
        assert.strictEqual(hEph.ok, true);

        // 发 get_state 让 pi 返回真实 sessionFile -> Hub 应自动重绑定 key 到 ephFile
        cEph.sendJson({
          type: "__hub",
          op: "input",
          clientId: "eph-client",
          payload: { type: "get_state", id: "gs-eph-1" },
        });
        const rGs = await cEph.nextJson(3000);
        assert.strictEqual(rGs.op, "reply");
        assert.strictEqual(rGs.payload.success, true);
        assert.strictEqual(rGs.payload.data.sessionFile, ephFile);

        // 用真实路径发 delete_session：必须命中已重绑定的 Hub（cEph 被停掉）且文件进入 --trash-dir 目录
        const cDelEph = new TestWsClient(portEph, token);
        await cDelEph.handshake();
        cDelEph.sendJson({ type: "__agent", action: "delete_session", path: ephFile });
        const rDelEph = await cDelEph.nextJson(5000);
        assert.strictEqual(rDelEph.ok, true, "delete_session on rebound ephemeral hub must succeed");
        assert.ok(!fs.existsSync(ephFile), "ephemeral session file must be moved");
        assert.ok(
          rDelEph.path && path.resolve(rDelEph.path).startsWith(path.resolve(customTrash)),
          "deleted file must land in --trash-dir: " + rDelEph.path
        );
        await cDelEph.waitClose(2000);
        await cEph.waitClose(3000);
        console.log("  [ok] ephemeral Hub rebound via get_state -> delete_session stopped Hub & honored --trash-dir");

        // 8d. 单订阅者 fork 从旧会话 A 重绑定到新会话 B 后，旧路径 A 已清出 aliases：
        //     stop_session(A) 不应误停已切到 B 的 Hub，而 stop_session(B) 能停掉 B。
        const origA = path.join(sFolder, "s_fork_src.jsonl");
        fs.writeFileSync(
          origA,
          JSON.stringify({ type: "session", version: 3, id: "fork-src", cwd: projDir }) + "\n"
        );
        const cFork = new TestWsClient(portEph, token);
        await cFork.handshake();
        cFork.sendJson({
          type: "__agent",
          action: "subscribe",
          cwd: projDir,
          sessionPath: origA,
          fromSeq: 0,
          clientId: "fork-solo",
        });
        const hFork = await cFork.nextJson(3000);
        assert.strictEqual(hFork.op, "hello");
        assert.strictEqual(hFork.ok, true);

        cFork.sendJson({
          type: "__hub",
          op: "input",
          clientId: "fork-solo",
          payload: { type: "fork", id: "fork-solo-1", entryId: "e-1" },
        });
        const rForkSolo = await cFork.nextJson(3000);
        assert.strictEqual(rForkSolo.op, "reply");
        assert.strictEqual(rForkSolo.payload.success, true);
        const forkedB = rForkSolo.payload.data && rForkSolo.payload.data.sessionFile;
        assert.ok(forkedB && forkedB !== origA, "fork must yield new sessionFile B: " + forkedB);

        // 对旧路径 A 调用 stop_session：不能命中已迁移到 B 的 Hub
        const cStopA = new TestWsClient(portEph, token);
        await cStopA.handshake();
        cStopA.sendJson({ type: "__agent", action: "stop_session", path: origA });
        const rStopA = await cStopA.nextJson(3000);
        assert.strictEqual(rStopA.ok, true);
        assert.strictEqual(rStopA.stopped, false, "stop_session(old A) must NOT stop Hub rebound to B");
        await cStopA.waitClose(2000);

        // B 上的 Hub 必须仍然存活可用
        cFork.sendJson({
          type: "__hub",
          op: "input",
          clientId: "fork-solo",
          payload: { type: "get_state", id: "gs-after-stop-a" },
        });
        const rGsB = await cFork.nextJson(3000);
        assert.strictEqual(rGsB.op, "reply");
        assert.strictEqual(rGsB.payload.success, true);
        assert.strictEqual(rGsB.payload.data.sessionFile, forkedB);

        // 对新路径 B 调用 stop_session：必须精准停掉该 Hub
        const cStopB = new TestWsClient(portEph, token);
        await cStopB.handshake();
        cStopB.sendJson({ type: "__agent", action: "stop_session", path: forkedB });
        const rStopB = await cStopB.nextJson(5000);
        assert.strictEqual(rStopB.ok, true);
        assert.strictEqual(rStopB.stopped, true, "stop_session(new B) must stop Hub running B");
        await cStopB.waitClose(2000);
        await cFork.waitClose(3000);
        console.log("  [ok] rebind A->B clears old alias so stop_session(A) does not kill Hub on B");
      } finally {
        try {
          agentEph.kill();
        } catch (e) {}
      }
    }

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

    // 12. 1-Hop Gateway Relay（A 中继 B、离线主机 C、防自环、不泄漏 token、subscribe/fromSeq/read_image/delete_session、--no-relay）
    {
      const wdB = path.join(wd, "host_b");
      const sessionsDirB = path.join(wdB, "sessions");
      const projDirB = path.join(wdB, "proj_b");
      const trashDirB = path.join(wdB, "trash");
      const sFolderB = path.join(sessionsDirB, "proj_b");
      fs.mkdirSync(sFolderB, { recursive: true });
      fs.mkdirSync(projDirB, { recursive: true });
      const sessionPathB = path.join(sFolderB, "b1.jsonl");
      fs.writeFileSync(
        sessionPathB,
        JSON.stringify({ type: "session", version: 3, id: "b1", cwd: projDirB }) +
          "\n" +
          JSON.stringify({
            type: "message",
            id: "bm1",
            parentId: null,
            message: { role: "user", content: [{ type: "text", text: "Remote B Task" }] },
          }) +
          "\n"
      );
      const sessionPathB2 = path.join(sFolderB, "b_del.jsonl");
      fs.writeFileSync(
        sessionPathB2,
        JSON.stringify({ type: "session", version: 3, id: "b_del", cwd: projDirB }) + "\n"
      );
      const remotePngBytes = Buffer.from(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGNgYGAAAAAEAAH2FzhVAAAAAElFTkSuQmCC",
        "base64"
      );
      const remoteImgPath = path.join(projDirB, "remote_b_only.png");
      fs.writeFileSync(remoteImgPath, remotePngBytes);
      const fakeLogB = path.join(wdB, "fakepi_b.log");

      const tokenB = "remotebtoken9876543210fedcba";
      const portB = await getFreePort();
      const offlinePort = await getFreePort();
      const portA = await getFreePort();

      const agentLogA = path.join(wd, "agent_a.log");
      const agentLogB = path.join(wdB, "agent_b.log");
      const agentB = await startAgent(portB, tokenB, {
        PIGUI_AGENT_SESSION_DIR: sessionsDirB,
        PIGUI_AGENT_HOME: wdB,
        PIGUI_AGENT_TRASH_DIR: trashDirB,
        PIGUI_AGENT_LOG: agentLogB,
        PIGUI_AGENT_NO_WEB: "1",
        PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
        FAKEPI_LOG: fakeLogB,
        PIGUI_AGENT_IDLE_MS: "500",
      });

      const hostsPath = path.join(wd, "hosts.json");
      fs.writeFileSync(
        hostsPath,
        JSON.stringify(
          [
            { name: "remote-b", host: "127.0.0.1", port: portB, token: tokenB },
            { name: "offline-c", host: "127.0.0.1", port: offlinePort, token: "offline-secret-token" },
            { name: "self-loop", host: "127.0.0.1", port: portA, token },
          ],
          null,
          2
        )
      );

      const agentA = await startAgent(portA, token, {
        PIGUI_AGENT_SESSION_DIR: sessionsDir,
        PIGUI_AGENT_HOME: wd,
        PIGUI_AGENT_TRASH_DIR: trashDir,
        PIGUI_AGENT_LOG: agentLogA,
        PIGUI_AGENT_NO_WEB: "1",
        PIGUI_REMOTE_HOSTS: hostsPath,
        PIGUI_AGENT_RELAY_LIST_TIMEOUT_MS: "1200",
        PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
        FAKEPI_LOG: path.join(wd, "fakepi_a.log"),
        PIGUI_AGENT_IDLE_MS: "500",
      });

      try {
        // 12a. list_sessions(includeRemote: true) 聚合 + 防自环 + 离线容错 + 不泄漏 token
        {
          const c = new TestWsClient(portA, token);
          await c.handshake();
          c.sendJson({ type: "__agent", action: "list_sessions", includeRemote: true });
          const r = await c.nextJson(5000);
          const rawStr = JSON.stringify(r);
          assert.strictEqual(r.ok, true);
          assert.ok(typeof r.hostname === "string" && r.hostname.length > 0, "hostname missing");
          assert.ok(!rawStr.includes(tokenB), "remote tokenB must NEVER leak in list_sessions");
          assert.ok(!rawStr.includes("offline-secret-token"), "offline token must NEVER leak");
          assert.ok(Array.isArray(r.remoteHosts), "remoteHosts must be array");
          assert.strictEqual(
            r.remoteHosts.some((h) => h.name === "self-loop"),
            false,
            "self-loop host must be filtered out"
          );
          const hb = r.remoteHosts.find((h) => h.name === "remote-b");
          const hc = r.remoteHosts.find((h) => h.name === "offline-c");
          assert.ok(hb && hb.online === true, "remote-b should be online");
          assert.ok(hc && hc.online === false, "offline-c should be offline");

          const localProj = r.projects.find((p) => !p.hostId);
          const remoteProj = r.projects.find((p) => p.hostId === "remote-b");
          assert.ok(localProj, "local project missing");
          assert.ok(remoteProj, "remote-b project missing");
          assert.ok(
            remoteProj.sessions.some((s) => s.title === "Remote B Task" && s.hostId === "remote-b"),
            "remote-b session missing or untagged"
          );
          await c.waitClose(2000);

          // 不带 includeRemote 时保持纯本机返回（兼容旧客户端且防止多跳）
          const cLocal = new TestWsClient(portA, token);
          await cLocal.handshake();
          cLocal.sendJson({ type: "__agent", action: "list_sessions" });
          const rLocal = await cLocal.nextJson(3000);
          assert.strictEqual(rLocal.ok, true);
          assert.strictEqual(
            rLocal.projects.some((p) => p.hostId),
            false,
            "list_sessions without includeRemote must not include remote projects"
          );
          await cLocal.waitClose(2000);
          console.log("  [ok] relay list_sessions aggregates remote-b, marks offline-c, filters self-loop, leaks zero tokens");
        }

        // 12a-2. M0：list_agents(includeRemote) 聚合远端 Runner 能力 + subscribe 透传 agentKind/mode/origin
        {
          const c = new TestWsClient(portA, token);
          await c.handshake();
          c.sendJson({ type: "__agent", action: "list_agents", includeRemote: true });
          const r = await c.nextJson(5000);
          const rawStr = JSON.stringify(r);
          assert.strictEqual(r.ok, true);
          assert.ok(!rawStr.includes(tokenB), "remote tokenB must NEVER leak in list_agents");
          assert.ok(!rawStr.includes("offline-secret-token"), "offline token must NEVER leak");
          assert.ok(Array.isArray(r.hosts), "hosts must be array");
          assert.strictEqual(r.hosts.some((h) => h.hostId === "self-loop"), false, "self-loop filtered");
          const hb = r.hosts.find((h) => h.hostId === "remote-b");
          const hc = r.hosts.find((h) => h.hostId === "offline-c");
          assert.ok(hb && hb.online === true && Array.isArray(hb.runners), "remote-b must be online with runners");
          assert.ok(hc && hc.online === false && hc.error, "offline-c must be offline with error");
          await c.waitClose(2000);
          console.log("  [ok] list_agents includeRemote aggregates remote-b runners, marks offline-c, leaks zero tokens");

          // 经 1 跳中继订阅远端并透传 agentKind/mode/origin
          const sessionPathB3 = path.join(sFolderB, "b_agents.jsonl");
          fs.writeFileSync(
            sessionPathB3,
            JSON.stringify({ type: "session", version: 3, id: "b-agents", cwd: projDirB }) + "\n"
          );
          const rc = new TestWsClient(portA, token);
          await rc.handshake();
          rc.sendJson({
            type: "__agent",
            action: "subscribe",
            hostId: "remote-b",
            cwd: projDirB,
            sessionPath: sessionPathB3,
            fromSeq: 0,
            clientId: "relay-m0",
            agentKind: "pi",
            mode: "edit",
            origin: { clientKind: "mcp", caller: "antigravity@local", depth: 1 },
          });
          const hello = await rc.nextJson(4000);
          assert.strictEqual(hello.op, "hello");
          assert.strictEqual(hello.ok, true);
          assert.strictEqual(hello.agentKind, "pi");
          assert.strictEqual(hello.mode, "edit", "mode must be forwarded through relay");
          assert.ok(hello.origin && hello.origin.caller === "antigravity@local" && hello.origin.depth === 1,
            "origin must be forwarded through relay");
          await rc.close();
          console.log("  [ok] relay subscribe forwards agentKind/mode/origin to remote hub");

          // 远端 mode=review 但无 workspace（绕过 MCP 直接订阅）必须被拒绍 REPO_NOT_AVAILABLE
          const rcBad = new TestWsClient(portA, token);
          await rcBad.handshake();
          rcBad.sendJson({
            type: "__agent",
            action: "subscribe",
            hostId: "remote-b",
            cwd: projDirB,
            sessionPath: path.join(sFolderB, "b_bad_review.jsonl"),
            fromSeq: 0,
            clientId: "relay-bad-review",
            agentKind: "pi",
            mode: "review",
          });
          const hBadR = await rcBad.nextJson(4000);
          assert.strictEqual(hBadR.op, "hello");
          assert.strictEqual(hBadR.ok, false);
          assert.strictEqual(hBadR.code, "REPO_NOT_AVAILABLE");
          await rcBad.close();
          console.log("  [ok] relay review without workspace rejected with REPO_NOT_AVAILABLE");
        }

        // 12b. subscribe 中继 + prompt 流式同步 + 断线 fromSeq 补发
        {
          const rc1 = new TestWsClient(portA, token);
          await rc1.handshake();
          rc1.sendJson({
            type: "__agent",
            action: "subscribe",
            hostId: "remote-b",
            cwd: projDirB,
            sessionPath: sessionPathB,
            fromSeq: 0,
            clientId: "web-relay-1",
          });
          const hello1 = await rc1.nextJson(4000);
          assert.strictEqual(hello1.type, "__hub");
          assert.strictEqual(hello1.op, "hello");
          assert.strictEqual(hello1.ok, true);

          rc1.sendJson({
            type: "__hub",
            op: "input",
            clientId: "web-relay-1",
            payload: { type: "prompt", id: "rp-1", message: "hello via relay" },
          });
          const msgs1 = await collectUntil(
            rc1,
            (m) => m.op === "event" && m.event && m.event.type === "agent_settled",
            5000
          );
          const evs1 = msgs1.filter((m) => m.op === "event");
          assert.ok(evs1.length >= 2, "expected relayed events");
          assert.ok(fs.existsSync(fakeLogB), "remote Hub B fakepi must have started");
          const lastSeq = evs1[evs1.length - 1].seq;
          rc1.close();
          await rc1.waitClose(2000);

          // 期间通过中继发第二条消息，再带 fromSeq 重连验证补发
          const rcOther = new TestWsClient(portA, token);
          await rcOther.handshake();
          rcOther.sendJson({
            type: "__agent",
            action: "subscribe",
            hostId: "remote-b",
            cwd: projDirB,
            sessionPath: sessionPathB,
            fromSeq: lastSeq,
            clientId: "web-relay-other",
          });
          await rcOther.nextJson(4000); // hello
          rcOther.sendJson({
            type: "__hub",
            op: "input",
            clientId: "web-relay-other",
            payload: { type: "prompt", id: "rp-2", message: "missed while disconnected" },
          });
          const msgs2 = await collectUntil(
            rcOther,
            (m) => m.op === "event" && m.event && m.event.type === "agent_settled",
            5000
          );
          const evs2 = msgs2.filter((m) => m.op === "event");

          const rcRe = new TestWsClient(portA, token);
          await rcRe.handshake();
          rcRe.sendJson({
            type: "__agent",
            action: "subscribe",
            hostId: "remote-b",
            cwd: projDirB,
            sessionPath: sessionPathB,
            fromSeq: lastSeq,
            clientId: "web-relay-1",
          });
          const helloRe = await rcRe.nextJson(4000);
          assert.strictEqual(helloRe.ok, true);
          assert.strictEqual(helloRe.needResync, false);
          assert.strictEqual(helloRe.seq, evs2[evs2.length - 1].seq);
          const replayed = [];
          for (let i = 0; i < evs2.length; i++) {
            replayed.push(await rcRe.nextJson(3000));
          }
          assert.strictEqual(replayed[0].seq, lastSeq + 1);
          assert.strictEqual(replayed[0].event.message.content[0].text, "missed while disconnected");
          rcOther.close();
          rcRe.close();
          await rcOther.waitClose(2000);
          await rcRe.waitClose(2000);
          console.log(`  [ok] relay subscribe + prompt streaming + fromSeq=${lastSeq} replay (${replayed.length} events)`);
        }

        // 12c. read_image 与 delete_session/undelete_session 中继到 remote-b
        {
          const ci = new TestWsClient(portA, token);
          await ci.handshake();
          ci.sendJson({
            type: "__agent",
            action: "read_image",
            hostId: "remote-b",
            path: remoteImgPath,
            cwd: projDirB,
          });
          const ri = await ci.nextJson(4000);
          assert.strictEqual(ri.ok, true);
          assert.strictEqual(ri.mimeType, "image/png");
          assert.strictEqual(Buffer.from(ri.data, "base64").equals(remotePngBytes), true);
          await ci.waitClose(2000);

          const cd = new TestWsClient(portA, token);
          await cd.handshake();
          cd.sendJson({ type: "__agent", action: "delete_session", hostId: "remote-b", path: sessionPathB2 });
          const rd = await cd.nextJson(4000);
          assert.strictEqual(rd.ok, true);
          assert.ok(!fs.existsSync(sessionPathB2));
          await cd.waitClose(2000);

          const cu = new TestWsClient(portA, token);
          await cu.handshake();
          cu.sendJson({
            type: "__agent",
            action: "undelete_session",
            hostId: "remote-b",
            from: rd.path,
            to: sessionPathB2,
          });
          const ru = await cu.nextJson(4000);
          assert.strictEqual(ru.ok, true);
          assert.ok(fs.existsSync(sessionPathB2));
          await cu.waitClose(2000);

          // 12c-2. list_files + upload_attachment 中继到 remote-b（含二进制完整性校验）
          const remOnlyFile = path.join(projDirB, "remote_only_mention_target.txt");
          fs.writeFileSync(remOnlyFile, "hello remote mention");
          const cf = new TestWsClient(portA, token);
          await cf.handshake();
          cf.sendJson({ type: "__agent", action: "list_files", hostId: "remote-b", cwd: projDirB, maxItems: 500 });
          const rf = await cf.nextJson(4000);
          assert.strictEqual(rf.ok, true);
          assert.ok(
            Array.isArray(rf.items) && rf.items.some((x) => x.p === "remote_only_mention_target.txt"),
            "relayed list_files must return remote-b file"
          );
          await cf.waitClose(2000);

          const upBytes = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 1, 2, 3, 4, 5, 6, 7, 8]);
          const cup = new TestWsClient(portA, token);
          await cup.handshake();
          cup.sendJson({
            type: "__agent",
            action: "upload_attachment",
            hostId: "remote-b",
            cwd: projDirB,
            sessionPath: sessionPathB,
            name: "pasted_shot.png",
            mimeType: "image/png",
            data: upBytes.toString("base64"),
          });
          const rup = await cup.nextJson(4000);
          assert.strictEqual(rup.ok, true);
          assert.ok(rup.path && fs.existsSync(rup.path), "uploaded binary must exist on remote-b");
          assert.strictEqual(fs.readFileSync(rup.path).equals(upBytes), true, "uploaded binary bytes must match");
          await cup.waitClose(2000);
          console.log("  [ok] relay read_image + delete_session + undelete_session + list_files + upload_attachment routed to remote-b");
        }

        // 12d. PIGUI_AGENT_NO_RELAY=1 禁用中继开关
        {
          const portNoRelay = await getFreePort();
          const agentNR = await startAgent(portNoRelay, token, {
            PIGUI_AGENT_SESSION_DIR: sessionsDir,
            PIGUI_AGENT_HOME: wd,
            PIGUI_AGENT_NO_WEB: "1",
            PIGUI_AGENT_NO_RELAY: "1",
            PIGUI_REMOTE_HOSTS: hostsPath,
          });
          try {
            const c1 = new TestWsClient(portNoRelay, token);
            await c1.handshake();
            c1.sendJson({ type: "__agent", action: "list_sessions", includeRemote: true });
            const r1 = await c1.nextJson(3000);
            assert.strictEqual(r1.ok, true);
            assert.strictEqual(r1.projects.some((p) => p.hostId), false);
            assert.strictEqual((r1.remoteHosts || []).length, 0);
            await c1.waitClose(2000);

            const c2 = new TestWsClient(portNoRelay, token);
            await c2.handshake();
            c2.sendJson({
              type: "__agent",
              action: "read_image",
              hostId: "remote-b",
              path: remoteImgPath,
              cwd: projDirB,
            });
            const r2 = await c2.nextJson(3000);
            assert.strictEqual(r2.ok, false);
            await c2.waitClose(2000);
            console.log("  [ok] PIGUI_AGENT_NO_RELAY=1 disables remote listing and hostId forwarding");

            // 12e. 本机回环加密 shutdown 请求（用于重启后关闭保留的本机服务）
            const exitPromise = new Promise((resolve) => agentNR.once("exit", (code) => resolve(code)));
            const c3 = new TestWsClient(portNoRelay, token);
            await c3.handshake();
            c3.sendJson({ type: "__agent", action: "shutdown" });
            const r3 = await c3.nextJson(3000);
            assert.strictEqual(r3.ok, true, "loopback authenticated shutdown must succeed");
            await c3.waitClose(2000);
            const exitCode = await Promise.race([
              exitPromise,
              sleep(3000).then(() => "timeout"),
            ]);
            assert.strictEqual(exitCode, 0, "agent must exit cleanly with code 0 after loopback shutdown");
            console.log("  [ok] loopback authenticated shutdown cleanly stopped surviving local agent");
          } finally {
            try { agentNR.kill(); } catch (e) {}
          }
        }
      } catch (err) {
        try { console.error("=== agentA log ===\n" + fs.readFileSync(agentLogA, "utf8")); } catch (e) {}
        try { console.error("=== agentB log ===\n" + fs.readFileSync(agentLogB, "utf8")); } catch (e) {}
        throw err;
      } finally {
        try { agentA.kill(); } catch (e) {}
        try { agentB.kill(); } catch (e) {}
      }
    }

    console.log("\nAll Node Session Hub tests PASSED.");
  } finally {
    try {
      agent.kill();
    } catch (e) {
      /* ignore */
    }
    try {
      fs.rmSync(wd, { recursive: true, force: true });
    } catch (e) {
      /* ignore Windows locked handle on cleanup */
    }
  }
}

main().catch((err) => {
  console.error("TEST FAILED:", err);
  process.exit(1);
});
