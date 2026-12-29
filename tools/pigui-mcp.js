#!/usr/bin/env node
// piGui MCP 桥接服务：零 npm 外部依赖的单文件 MCP (Model Context Protocol) JSON-RPC 2.0 Server。
//
// 把本机/远端 pigui-agent.js 的 Hub 能力（list_agents / dispatch_task / wait_turn /
// send_message / read_session / interrupt_session / rt_ls / rt_read）暴露为标准 MCP stdio 工具，
// 让 Antigravity / Codex / Hermes / Pi 任意一方只需配置本文件即可把任务派发给任意已登记主机。
//
// 用法：
//   node tools/pigui-mcp.js                    # 自动读 local-service.json 连本机 Hub
//   node tools/pigui-mcp.js --port 8765 --token <token>   # 显式覆盖本机 Hub 连接
//
// 连接配置优先级：命令行参数 / 环境变量 → 自动读取 piGui 的 local-service.json
//   Windows: %LOCALAPPDATA%\piGui\local-service.json   { "port": 8765, "token": "..." }
//   macOS:   ~/Library/Application Support/piGui/local-service.json
//   Linux:   ~/.local/share/piGui/local-service.json
// 远端主机（hostId 路由）读取 piGui 的 hosts.json（1 跳中继由本机 Hub 完成）。
//
// 环境变量：
//   PIGUI_LOCAL_HUB_PORT / PIGUI_LOCAL_HUB_TOKEN   覆盖本机 Hub 连接
//   PIGUI_AGENT_PORT / PIGUI_AGENT_TOKEN           同上（兼容 agent 命名）
//   PIGUI_REMOTE_HOSTS                             覆盖 hosts.json 路径
//   PIGUI_MAX_DISPATCH_DEPTH                       派发深度上限（默认 1）

"use strict";

const fs = require("fs");
const os = require("os");
const path = require("path");
const net = require("net");
const crypto = require("crypto");

/* ==================== 命令行参数 ==================== */

function argVal(name, dflt) {
  const idx = process.argv.indexOf(name);
  if (idx >= 0 && idx + 1 < process.argv.length) return process.argv[idx + 1];
  return dflt;
}

if (process.argv.includes("--help") || process.argv.includes("-h")) {
  console.error(
    "piGui MCP bridge (zero-dependency)\n" +
      "  --port <n>     local hub port override\n" +
      "  --token <s>    local hub token override\n" +
      "  --help         show this help"
  );
  process.exit(0);
}

/* ==================== 常量 ==================== */

const SECURE_MASTER_LABEL = "piGui-agent-v2";
const SECURE_MAX_FRAME = 16 * 1024 * 1024;
const SECURE_CHUNK_SIZE = 4 * 1024 * 1024;
const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
const WS_MAX_FRAME = SECURE_MAX_FRAME + 4096;
const MAX_DISPATCH_DEPTH = (() => {
  const v = parseInt(process.env.PIGUI_MAX_DISPATCH_DEPTH || "1", 10);
  return Number.isFinite(v) && v >= 0 ? v : 1;
})();

/* ==================== PIGUI2 加密握手原语（与 pigui-agent.js 保持一致） ==================== */

function secureMasterKey(token) {
  return crypto
    .createHmac("sha256", SECURE_MASTER_LABEL)
    .update(String(token || ""), "utf8")
    .digest();
}

function secureHmacHex(master, label, cnonceHex, snonceHex) {
  return crypto
    .createHmac("sha256", master)
    .update(label + "|" + cnonceHex + "|" + snonceHex, "utf8")
    .digest("hex");
}

function secureSessionKey(master, label, cnonceHex, snonceHex) {
  return crypto
    .createHmac("sha256", master)
    .update(label + "|" + cnonceHex + "|" + snonceHex, "utf8")
    .digest();
}

function secureNonce(seq) {
  const b = Buffer.alloc(12);
  b.writeUInt32BE(0, 0);
  b.writeBigUInt64BE(BigInt(seq), 4);
  return b;
}

function timingSafeHexEqual(a, b) {
  if (typeof a !== "string" || typeof b !== "string" || a.length !== b.length) return false;
  try {
    return crypto.timingSafeEqual(Buffer.from(a, "utf8"), Buffer.from(b, "utf8"));
  } catch (e) {
    return false;
  }
}

function wsEncodeClientFrame(opcode, payloadBuf) {
  const payload = Buffer.isBuffer(payloadBuf) ? payloadBuf : Buffer.from(payloadBuf || "");
  const len = payload.length;
  let hdr;
  if (len < 126) {
    hdr = Buffer.allocUnsafe(2);
    hdr[0] = 0x80 | (opcode & 0x0f);
    hdr[1] = 0x80 | len;
  } else if (len < 65536) {
    hdr = Buffer.allocUnsafe(4);
    hdr[0] = 0x80 | (opcode & 0x0f);
    hdr[1] = 0x80 | 126;
    hdr.writeUInt16BE(len, 2);
  } else {
    hdr = Buffer.allocUnsafe(10);
    hdr[0] = 0x80 | (opcode & 0x0f);
    hdr[1] = 0x80 | 127;
    hdr.writeBigUInt64BE(BigInt(len), 2);
  }
  const mask = crypto.randomBytes(4);
  const masked = Buffer.allocUnsafe(len);
  for (let i = 0; i < len; i++) masked[i] = payload[i] ^ mask[i & 3];
  return Buffer.concat([hdr, mask, masked]);
}

/* 建立到 pigui-agent 的加密 WebSocket 客户端连接（PIGUI2 HMAC 握手 + AES-256-GCM 帧）。 */
function connectUpstream(hostCfg, timeoutMs) {
  return new Promise((resolve, reject) => {
    const sock = net.createConnection({ host: hostCfg.host, port: hostCfg.port });
    sock.setNoDelay && sock.setNoDelay(true);
    let settled = false;
    let upgraded = false;
    let established = false;
    let closed = false;
    let rawBuf = Buffer.alloc(0);
    let fragOp = 0;
    let fragChunks = [];
    let fragTotal = 0;
    let sendKey = null;
    let recvKey = null;
    let sendSeq = 0;
    let recvSeq = 0;
    const wsKey = crypto.randomBytes(16).toString("base64");
    const cnonce = crypto.randomBytes(16).toString("hex");
    const master = secureMasterKey(hostCfg.token);

    const up = { onData: null, onClose: null, sendPlain: null, sendJson: null, close: null };

    const timer = setTimeout(() => fail("connect timeout"), timeoutMs || 5000);
    function clearT() {
      if (timer) clearTimeout(timer);
    }

    function emitClose(reason) {
      if (closed) return;
      closed = true;
      clearT();
      try {
        sock.destroy();
      } catch (e) {
        /* ignore */
      }
      if (!settled) {
        settled = true;
        reject(new Error(reason || "upstream closed"));
        return;
      }
      if (up.onClose) {
        const cb = up.onClose;
        up.onClose = null;
        try {
          cb(reason);
        } catch (e) {
          /* ignore */
        }
      }
    }

    function fail(reason) {
      emitClose(reason);
    }

    function sendChunk(chunk) {
      if (closed || !established) return false;
      try {
        const clen = chunk.length + 16;
        const hdr = Buffer.alloc(4);
        hdr.writeUInt32BE(clen, 0);
        const nonce = secureNonce(sendSeq++);
        const cipher = crypto.createCipheriv("aes-256-gcm", sendKey, nonce, { authTagLength: 16 });
        cipher.setAAD(hdr);
        const ct = Buffer.concat([cipher.update(chunk), cipher.final()]);
        const tag = cipher.getAuthTag();
        sock.write(wsEncodeClientFrame(0x2, Buffer.concat([hdr, ct, tag])));
        return true;
      } catch (e) {
        fail("upstream encrypt failed");
        return false;
      }
    }

    up.sendPlain = (plainBuf) => {
      if (closed || !established) return false;
      const data = Buffer.isBuffer(plainBuf) ? plainBuf : Buffer.from(String(plainBuf), "utf8");
      if (data.length <= SECURE_MAX_FRAME - 16) return sendChunk(data);
      for (let off = 0; off < data.length; off += SECURE_CHUNK_SIZE) {
        if (!sendChunk(data.subarray(off, Math.min(off + SECURE_CHUNK_SIZE, data.length)))) return false;
      }
      return true;
    };
    up.sendJson = (obj) => up.sendPlain(JSON.stringify(obj) + "\n");
    up.close = () => {
      if (closed) return;
      try {
        if (!sock.destroyed) sock.write(wsEncodeClientFrame(0x8, Buffer.alloc(0)));
      } catch (e) {
        /* ignore */
      }
      emitClose("closed");
    };

    function onWsMessage(opcode, payload) {
      if (!established) {
        if (opcode !== 0x1) return fail("unexpected binary before handshake");
        const line = payload.toString("utf8").trim();
        const m = /^PIGUI2-OK ([0-9a-f]{32}) ([0-9a-f]{64})$/.exec(line);
        if (!m) return fail("upstream handshake rejected: " + line);
        const snonce = m[1];
        const sproof = m[2];
        const expected = secureHmacHex(master, "piGui-v2-server", cnonce, snonce);
        if (!timingSafeHexEqual(sproof, expected)) return fail("upstream auth verify failed");
        const cproof = secureHmacHex(master, "piGui-v2-client", cnonce, snonce);
        sock.write(wsEncodeClientFrame(0x1, Buffer.from("PIGUI2-AUTH " + cproof, "utf8")));
        sendKey = secureSessionKey(master, "piGui-v2-c", cnonce, snonce);
        recvKey = secureSessionKey(master, "piGui-v2-s", cnonce, snonce);
        sendSeq = 0;
        recvSeq = 0;
        established = true;
        clearT();
        if (!settled) {
          settled = true;
          resolve(up);
        }
        return;
      }
      if (opcode !== 0x2) return fail("unexpected non-binary frame from upstream");
      if (payload.length < 4) return fail("truncated upstream frame");
      const clen = payload.readUInt32BE(0);
      if (clen < 16 || clen > SECURE_MAX_FRAME || payload.length !== 4 + clen) {
        return fail("invalid upstream frame length");
      }
      const hdr = payload.subarray(0, 4);
      const body = payload.subarray(4, 4 + clen);
      const nonce = secureNonce(recvSeq++);
      let plain;
      try {
        const decipher = crypto.createDecipheriv("aes-256-gcm", recvKey, nonce, {
          authTagLength: 16,
        });
        decipher.setAAD(hdr);
        decipher.setAuthTag(body.subarray(clen - 16));
        plain = Buffer.concat([decipher.update(body.subarray(0, clen - 16)), decipher.final()]);
      } catch (e) {
        return fail("upstream decrypt failed");
      }
      if (up.onData) up.onData(plain);
    }

    function processServerFrames() {
      while (!closed && rawBuf.length >= 2) {
        const b0 = rawBuf[0];
        const b1 = rawBuf[1];
        const fin = (b0 & 0x80) !== 0;
        const opcode = b0 & 0x0f;
        const masked = (b1 & 0x80) !== 0;
        let plen = b1 & 0x7f;
        let off = 2;
        if (plen === 126) {
          if (rawBuf.length < 4) return;
          plen = rawBuf.readUInt16BE(2);
          off = 4;
        } else if (plen === 127) {
          if (rawBuf.length < 10) return;
          const hi = rawBuf.readUInt32BE(2);
          const lo = rawBuf.readUInt32BE(6);
          if (hi > 0x001fffff) return fail("frame overflow");
          plen = hi * 4294967296 + lo;
          off = 10;
        }
        if (plen > WS_MAX_FRAME) return fail("upstream frame too large");
        const mlen = masked ? 4 : 0;
        if (rawBuf.length < off + mlen + plen) return;
        let payload;
        if (masked) {
          const m = rawBuf.subarray(off, off + 4);
          payload = Buffer.allocUnsafe(plen);
          for (let i = 0; i < plen; i++) payload[i] = rawBuf[off + 4 + i] ^ m[i & 3];
        } else {
          payload = rawBuf.subarray(off, off + plen);
        }
        rawBuf = rawBuf.subarray(off + mlen + plen);

        if (opcode === 0x8) return emitClose("upstream closed");
        if (opcode === 0x9) {
          try {
            sock.write(wsEncodeClientFrame(0xA, payload));
          } catch (e) {
            /* ignore */
          }
          continue;
        }
        if (opcode === 0xA) continue;
        if (opcode === 0x1 || opcode === 0x2) {
          if (fin) onWsMessage(opcode, payload);
          else {
            fragOp = opcode;
            fragChunks = [payload];
            fragTotal = payload.length;
          }
        } else if (opcode === 0x0 && fragOp !== 0) {
          fragTotal += payload.length;
          if (fragTotal > WS_MAX_FRAME) return fail("fragment too large");
          fragChunks.push(payload);
          if (fin) {
            const full = Buffer.concat(fragChunks, fragTotal);
            const op = fragOp;
            fragOp = 0;
            fragChunks = [];
            fragTotal = 0;
            onWsMessage(op, full);
          }
        }
      }
    }

    sock.on("connect", () => {
      const req =
        "GET / HTTP/1.1\r\n" +
        `Host: ${hostCfg.host}:${hostCfg.port}\r\n` +
        "Upgrade: websocket\r\n" +
        "Connection: Upgrade\r\n" +
        `Sec-WebSocket-Key: ${wsKey}\r\n` +
        "Sec-WebSocket-Version: 13\r\n\r\n";
      sock.write(req);
    });

    sock.on("data", (chunk) => {
      if (closed) return;
      rawBuf = rawBuf.length > 0 ? Buffer.concat([rawBuf, chunk]) : Buffer.from(chunk);
      if (!upgraded) {
        const idx = rawBuf.indexOf("\r\n\r\n");
        if (idx < 0) return;
        const headText = rawBuf.subarray(0, idx).toString("utf8");
        rawBuf = rawBuf.subarray(idx + 4);
        if (!/^HTTP\/1\.[01] 101\b/i.test(headText)) return fail("upstream ws upgrade failed");
        const expectedAccept = crypto.createHash("sha1").update(wsKey + WS_GUID).digest("base64");
        if (!headText.includes(expectedAccept)) return fail("upstream ws accept mismatch");
        upgraded = true;
        const helloFrame = hostCfg.scope
          ? "PIGUI2-RT " + hostCfg.scope + " " + cnonce
          : "PIGUI2 " + cnonce;
        sock.write(wsEncodeClientFrame(0x1, Buffer.from(helloFrame, "utf8")));
      }
      processServerFrames();
    });

    sock.on("error", (err) => fail(err && err.message ? err.message : String(err)));
    sock.on("close", () => emitClose("upstream disconnected"));
  });
}

/* 短连接请求：连接 → 发一条 __agent 请求 → 收到一条响应 → 关闭。 */
function shortRequest(hostCfg, reqObj, timeoutMs) {
  return new Promise((resolve, reject) => {
    let up = null;
    let done = false;
    let buf = Buffer.alloc(0);
    const timer = setTimeout(() => {
      if (done) return;
      done = true;
      if (up) up.close();
      reject(new Error("upstream request timeout"));
    }, timeoutMs || 8000);

    function finish(err, val) {
      if (done) return;
      done = true;
      clearTimeout(timer);
      if (up) up.close();
      if (err) reject(err);
      else resolve(val);
    }

    connectUpstream(hostCfg, timeoutMs || 8000)
      .then((client) => {
        if (done) {
          client.close();
          return;
        }
        up = client;
        up.onData = (chunk) => {
          buf = Buffer.concat([buf, Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk)]);
          const nl = buf.indexOf(10);
          if (nl >= 0) {
            const line = buf.subarray(0, nl).toString("utf8");
            try {
              finish(null, JSON.parse(line));
            } catch (e) {
              finish(new Error("invalid JSON from upstream"));
            }
          }
        };
        up.onClose = (reason) => finish(new Error(reason || "upstream closed before response"));
        up.sendJson(reqObj);
      })
      .catch((err) => finish(err));
  });
}

/* ==================== 配置解析（local-service.json / hosts.json / 环境变量） ==================== */

function localServicePath() {
  if (process.platform === "win32") {
    const base = process.env.LOCALAPPDATA || path.join(os.homedir(), "AppData", "Local");
    return path.join(base, "piGui", "local-service.json");
  }
  if (process.platform === "darwin") {
    return path.join(os.homedir(), "Library", "Application Support", "piGui", "local-service.json");
  }
  const xdg = process.env.XDG_DATA_HOME || path.join(os.homedir(), ".local", "share");
  return path.join(xdg, "piGui", "local-service.json");
}

function localHubConfig() {
  let port = 8765;
  let token = "";
  const envPort = process.env.PIGUI_LOCAL_HUB_PORT || process.env.PIGUI_AGENT_PORT || "";
  if (envPort && parseInt(envPort, 10) > 0) port = parseInt(envPort, 10);
  const envToken = process.env.PIGUI_LOCAL_HUB_TOKEN || process.env.PIGUI_AGENT_TOKEN || "";
  if (envToken) token = envToken;
  const cliPort = argVal("--port", null);
  if (cliPort !== null && parseInt(cliPort, 10) > 0) port = parseInt(cliPort, 10);
  const cliToken = argVal("--token", null);
  if (cliToken !== null) token = cliToken;
  try {
    const root = JSON.parse(fs.readFileSync(localServicePath(), "utf8"));
    if (!token && root && typeof root.token === "string") token = root.token;
    if (cliPort === null && !envPort && root && typeof root.port === "number" && root.port > 0) {
      port = root.port;
    }
  } catch (e) {
    /* ignore */
  }
  return {
    host: (process.env.PIGUI_LOCAL_HUB_HOST || "127.0.0.1").trim() || "127.0.0.1",
    port,
    token,
    scope: (process.env.PIGUI_LOCAL_HUB_SCOPE || "").trim(),
  };
}

/* 单入口：本 MCP 只连本机 Hub；远端主机（hostId）由本机 Hub 经 1 跳中继触达 hosts.json。 */
function localHubCfg() {
  return localHubConfig();
}

function friendlyConnectError(err) {
  const cfg = localHubConfig();
  const msg = err && err.message ? err.message : String(err);
  return (
    "cannot reach piGui Hub (" +
    cfg.host +
    ":" +
    cfg.port +
    "): " +
    msg +
    " — make sure piGui is running and the local service is started"
  );
}

/* ==================== 持久 Hub 会话（subscribe 后保持长连接，供多轮互动/等待） ==================== */

const sessions = new Map(); /* key -> { hostId, hostCfg, cwd, sessionPath, agentKind, sess } */

function sessionKey(hostId, sessionPath) {
  return String(hostId || "") + "|" + String(sessionPath || "");
}

function openHubSession(hostCfg, subscribeReq, timeoutMs) {
  return new Promise((resolve, reject) => {
    connectUpstream(hostCfg, timeoutMs || 8000)
      .then((up) => {
        const sess = {
          up,
          hello: null,
          closed: false,
          buf: "",
          queue: [],
          waiters: [],
          lastSeq: 0,
          running: false,
          eventLog: [],
          clientId: subscribeReq.clientId || "mcp-" + crypto.randomBytes(6).toString("hex"),
        };

        function failAll(err) {
          for (const w of sess.waiters.splice(0)) {
            clearTimeout(w.timer);
            w.reject(err);
          }
        }

        up.onData = (chunk) => {
          sess.buf += chunk.toString("utf8");
          let idx;
          while ((idx = sess.buf.indexOf("\n")) >= 0) {
            const line = sess.buf.slice(0, idx);
            sess.buf = sess.buf.slice(idx + 1);
            if (!line.trim()) continue;
            let msg;
            try {
              msg = JSON.parse(line);
            } catch (e) {
              continue;
            }
            if (msg && msg.type === "__hub" && msg.op === "hello") {
              sess.hello = msg;
              sess.lastSeq = msg.seq || 0;
              sess.running = !!msg.running;
              if (sess.helloWaiter) {
                const w = sess.helloWaiter;
                sess.helloWaiter = null;
                clearTimeout(w.timer);
                w.resolve(msg);
              }
              continue;
            }
            if (msg && msg.type === "__hub") {
              if (typeof msg.seq === "number") {
                sess.lastSeq = msg.seq;
                sess.eventLog.push({ seq: msg.seq, msg });
                if (sess.eventLog.length > 5000) sess.eventLog.splice(0, sess.eventLog.length - 5000);
              }
              if (msg.op === "event" && msg.event) {
                const t = msg.event.type;
                if (t === "agent_start") sess.running = true;
                else if (t === "agent_end" || t === "agent_settled" || t === "__process_exit") sess.running = false;
              }
              const w = sess.waiters.shift();
              if (w) {
                clearTimeout(w.timer);
                w.resolve(msg);
              } else {
                if (sess.queue.length > 1000) sess.queue.shift();
                sess.queue.push(msg);
              }
            }
          }
        };
        up.onClose = (reason) => {
          if (sess.closed) return;
          sess.closed = true;
          const err = new Error(reason || "hub disconnected");
          if (sess.helloWaiter) {
            const w = sess.helloWaiter;
            sess.helloWaiter = null;
            clearTimeout(w.timer);
            w.reject(err);
          }
          failAll(err);
        };

        sess.waitHello = (tMs) =>
          new Promise((res, rej) => {
            if (sess.hello) return res(sess.hello);
            if (sess.closed) return rej(new Error("hub disconnected before hello"));
            const timer = setTimeout(() => {
              sess.helloWaiter = null;
              rej(new Error("hello timeout"));
            }, tMs || 8000);
            sess.helloWaiter = { resolve: (h) => res(h), reject: rej, timer };
          });

        sess.next = (tMs) =>
          new Promise((res, rej) => {
            if (sess.queue.length) return res(sess.queue.shift());
            if (sess.closed) return rej(new Error("hub disconnected"));
            const timer = setTimeout(() => {
              const i = sess.waiters.indexOf(entry);
              if (i >= 0) sess.waiters.splice(i, 1);
              rej(new Error("timeout"));
            }, tMs || 3000);
            const entry = {
              resolve: (m) => {
                clearTimeout(timer);
                res(m);
              },
              reject: rej,
              timer,
            };
            sess.waiters.push(entry);
          });

        sess.sendInput = (payload) => {
          if (sess.closed) return false;
          return sess.up.sendJson({ type: "__hub", op: "input", clientId: sess.clientId, payload });
        };

        sess.collectUntil = async (predicate, tMs, afterSeq) => {
          const deadline = Date.now() + (tMs || 15000);
          const out = [];
          while (Date.now() < deadline) {
            const left = Math.max(50, deadline - Date.now());
            let m;
            try {
              m = await sess.next(left);
            } catch (e) {
              break;
            }
            if (afterSeq != null && typeof m.seq === "number" && m.seq <= afterSeq) continue;
            out.push(m);
            if (predicate(m, out)) return { timedOut: false, items: out };
          }
          return { timedOut: true, items: out };
        };

        /* 从已记录的历史事件中查找 fromSeq 之后的第一个轮次结束（用于已完成后重查/跨进程）。 */
        sess.findTurnEndAfter = (fromSeq) => {
          const items = [];
          for (const e of sess.eventLog) {
            if (fromSeq != null && e.seq <= fromSeq) continue;
            items.push(e.msg);
            if (e.msg.op === "event" && isTurnEndEvent(e.msg.event)) return items;
          }
          return null;
        };

        sess.drain = () => {
          const out = sess.queue.slice();
          sess.queue.length = 0;
          return out;
        };

        sess.close = () => {
          if (!sess.closed) sess.up.close();
        };

        sess.up.sendJson(subscribeReq);
        resolve(sess);
      })
      .catch((err) => reject(err));
  });
}

/* ==================== 事件归一化辅助 ==================== */

function extractText(content) {
  if (typeof content === "string") return content;
  if (Array.isArray(content)) {
    let out = "";
    for (const item of content) {
      if (item && item.type === "text" && typeof item.text === "string") out += item.text;
    }
    return out;
  }
  return "";
}

function isTurnEndEvent(ev) {
  if (!ev) return false;
  return ev.type === "agent_settled" || ev.type === "__process_exit";
}

function summarizeTurn(events) {
  let replyText = "";
  const tools = [];
  for (const m of events) {
    if (m.op !== "event" || !m.event) continue;
    const ev = m.event;
    if (ev.type === "message_end" && ev.message && ev.message.role === "assistant") {
      const t = extractText(ev.message.content);
      if (t) replyText += t;
    } else if (ev.type === "tool_execution_start" && ev.toolName) {
      tools.push(ev.toolName);
    }
  }
  const out = { replyText };
  if (tools.length) out.toolSummary = tools;
  return out;
}

/* ==================== MCP 工具实现 ==================== */

function ok(obj) {
  return { ok: true, ...obj };
}

/* 委派子 Agent 的 MCP 进程继承 PIGUI_DISPATCH_DEPTH，深度强制 ≥ env+1，无法自报降级。 */
function effectiveDepth(requested) {
  let d = Number.isFinite(Number(requested)) ? Math.max(0, Math.floor(Number(requested))) : 0;
  const raw = process.env.PIGUI_DISPATCH_DEPTH;
  if (raw !== undefined && raw !== null && String(raw).trim() !== "" && Number.isFinite(Number(raw))) {
    const envD = Math.max(0, Math.floor(Number(raw)));
    d = Math.max(d, envD + 1);
  }
  return d;
}

async function toolListAgents(args) {
  const includeRemote = args && args.includeRemote === true;
  const hostCfg = localHubConfig();
  const resp = await shortRequest(
    hostCfg,
    { type: "__agent", action: "list_agents", includeRemote },
    10000
  ).catch((err) => {
    throw new Error(friendlyConnectError(err));
  });
  return resp;
}

function pickAdvertiseHost() {
  if (process.env.PIGUI_RT_HUB_HOST && process.env.PIGUI_RT_HUB_HOST.trim()) {
    return process.env.PIGUI_RT_HUB_HOST.trim();
  }
  try {
    const ifs = os.networkInterfaces();
    for (const name of Object.keys(ifs)) {
      for (const info of ifs[name] || []) {
        const isV4 = info.family === "IPv4" || info.family === 4;
        if (!isV4 || info.internal) continue;
        if (!info.address || info.address.startsWith("169.254.")) continue;
        return info.address;
      }
    }
  } catch (e) {
    /* ignore */
  }
  return "127.0.0.1";
}

async function toolDispatchTask(args) {
  const hostId = (args.hostId && String(args.hostId).trim()) || "";
  const agentKind = typeof args.agentKind === "string" && args.agentKind.trim() ? args.agentKind.trim() : "pi";
  const cwd = String(args.cwd || "").trim();
  if (!cwd) throw new Error("dispatch_task requires cwd");
  const mode = args.mode === "review" ? "review" : "edit";
  const explicitSession = typeof args.sessionPath === "string" && args.sessionPath.trim() ? args.sessionPath.trim() : "";
  const remoteCwd = typeof args.remoteCwd === "string" && args.remoteCwd.trim() ? args.remoteCwd.trim() : cwd;
  const prompt = String(args.prompt || "");
  if (!prompt) throw new Error("dispatch_task requires prompt");
  let depth = effectiveDepth(args.depth);
  if (depth > MAX_DISPATCH_DEPTH) {
    throw new Error("dispatch depth limit reached (" + depth + " > " + MAX_DISPATCH_DEPTH + "); refusing to re-dispatch");
  }
  const caller = typeof args.caller === "string" ? args.caller : undefined;
  const model = typeof args.model === "string" && args.model.trim() ? args.model.trim() : "";
  const thinkingLevel =
    typeof args.thinkingLevel === "string" && args.thinkingLevel.trim()
      ? args.thinkingLevel.trim()
      : typeof args.effort === "string" && args.effort.trim()
        ? args.effort.trim()
        : "";

  const hostCfg = localHubConfig(); /* 单入口：只连本机 Hub，hostId 交由本机 Hub 1 跳中继 */

  /* review 派发到远端时，先从源（本机）Hub 签发 workspace，供远端做仓库一致性校验 + rt 回源。 */
  let workspace;
  if (mode === "review" && hostId) {
    const signSession = explicitSession || ("auto@" + cwd + "#" + Date.now());
    const ws = await shortRequest(
      localHubConfig(),
      { type: "__agent", action: "open_workspace", cwd, mode: "review", sessionPath: signSession },
      10000
    ).catch((err) => {
      throw new Error("open_workspace on source hub failed: " + (err && err.message ? err.message : err));
    });
    if (!ws || !ws.ok) throw new Error("open_workspace failed: " + (ws && ws.error));
    workspace = ws.workspace;
  }

  const origin = {
    clientKind: "mcp",
    caller: caller || (hostId ? "mcp@" + hostId : "mcp@local"),
    depth,
  };
  if (process.env.PIGUI_DISPATCH_TOKEN) origin.delegateToken = process.env.PIGUI_DISPATCH_TOKEN;

  const subscribeReq = {
    type: "__agent",
    action: "subscribe",
    cwd: hostId ? remoteCwd : cwd,
    fromSeq: 0,
    agentKind,
    mode,
    origin,
    autoSession: !explicitSession,
  };
  if (model) subscribeReq.model = model;
  if (thinkingLevel) subscribeReq.thinkingLevel = thinkingLevel;
  if (hostId) subscribeReq.hostId = hostId;
  if (explicitSession) subscribeReq.sessionPath = explicitSession;
  if (workspace) {
    subscribeReq.workspace = workspace;
    subscribeReq.repoAccess = args.repoAccess || "auto";
    if (hostId && (args.repoAccess || "auto") !== "local") {
      subscribeReq.rt = {
        workspaceId: workspace.workspaceId,
        host: pickAdvertiseHost(),
        port: hostCfg.port,
        rtToken: workspace.rtToken || "",
      };
    }
  }

  const sess = await openHubSession(hostCfg, subscribeReq, 10000).catch((err) => {
    throw new Error(friendlyConnectError(err));
  });
  const hello = await sess.waitHello(10000).catch((err) => {
    sess.close();
    throw new Error("subscribe hello failed: " + err.message);
  });
  if (!hello || hello.ok !== true) {
    sess.close();
    const extra = hello && hello.code ? " [" + hello.code + "]" : "";
    throw new Error("subscribe rejected: " + (hello && hello.error ? hello.error : "unknown") + extra);
  }
  const finalSession = (hello && hello.sessionPath) || explicitSession || "";

  const key = sessionKey(hostId, finalSession);
  sessions.set(key, {
    hostId,
    hostCfg,
    cwd: hostId ? remoteCwd : cwd,
    sessionPath: finalSession,
    agentKind,
    lastConsumedSeq: hello.seq || 0,
    sess,
  });
  sess.sendInput({ type: "prompt", message: prompt });
  return ok({
    hostId,
    agentKind,
    sessionPath: finalSession,
    startSeq: hello.seq || 0,
    depth,
    model: model || undefined,
    thinkingLevel: thinkingLevel || undefined,
    workspace: workspace
      ? {
          workspaceId: workspace.workspaceId,
          commit: workspace.commit,
          treeDigest: workspace.treeDigest,
          root: workspace.root,
          scope: workspace.scope,
        }
      : undefined,
  });
}

function getSession(hostId, sessionPath) {
  const key = sessionKey(hostId, sessionPath);
  const rec = sessions.get(key);
  if (!rec || rec.sess.closed) return null;
  return rec;
}

async function resolveCwdForSession(hostId, sessionPath) {
  try {
    const resp = await shortRequest(
      localHubConfig(),
      { type: "__agent", action: "list_sessions", includeRemote: !!hostId },
      8000
    );
    const projects = (resp && resp.projects) || [];
    for (const p of projects) {
      if (hostId && p.hostId !== hostId) continue;
      for (const s of p.sessions || []) {
        if (s.path === sessionPath) return s.cwd || p.dir;
      }
    }
  } catch (e) {
    /* ignore */
  }
  return null;
}

async function ensureSessionOpen(hostId, sessionPath, fromSeq) {
  let rec = getSession(hostId, sessionPath);
  if (rec) return rec;
  const cwd = await resolveCwdForSession(hostId, sessionPath);
  if (!cwd) {
    throw new Error(
      "session not found in list_sessions and not open in this MCP process: " + sessionPath
    );
  }
  const subReq = {
    type: "__agent",
    action: "subscribe",
    cwd,
    sessionPath,
    fromSeq: fromSeq || 0,
    clientId: "mcp-" + crypto.randomBytes(6).toString("hex"),
  };
  if (hostId) subReq.hostId = hostId;
  const sess = await openHubSession(localHubConfig(), subReq, 10000).catch((err) => {
    throw new Error(friendlyConnectError(err));
  });
  const hello = await sess.waitHello(10000).catch((err) => {
    sess.close();
    throw new Error("reopen session failed: " + err.message);
  });
  if (!hello || hello.ok !== true) {
    sess.close();
    throw new Error("reopen session rejected: " + (hello && hello.error ? hello.error : "unknown"));
  }
  rec = {
    hostId,
    hostCfg: localHubConfig(),
    cwd,
    sessionPath,
    agentKind: hello.agentKind || "pi",
    lastConsumedSeq: hello.seq || 0,
    sess,
  };
  sessions.set(sessionKey(hostId, sessionPath), rec);
  return rec;
}

function buildTurnResult(items, statusOverride) {
  const last = items[items.length - 1];
  const lastSeq = last && last.seq ? last.seq : 0;
  const endEv = items.map((m) => m.event).find((ev) => ev && ev.type === "__process_exit");
  const summary = summarizeTurn(items);
  return {
    status: statusOverride || (endEv ? "exited" : "done"),
    lastSeq,
    replyText: summary.replyText,
    toolSummary: summary.toolSummary,
    error: endEv ? (endEv.stderr || ("process exited code " + endEv.exitCode)) : undefined,
  };
}

async function toolWaitTurn(args) {
  const hostId = (args.hostId && String(args.hostId).trim()) || "";
  const sessionPath = String(args.sessionPath || "");
  const timeoutMs = Number.isFinite(Number(args.timeoutMs)) && Number(args.timeoutMs) > 0
    ? Math.floor(Number(args.timeoutMs))
    : 15000;
  const fromSeq =
    args.fromSeq !== undefined && args.fromSeq !== null && Number.isFinite(Number(args.fromSeq))
      ? Math.max(0, Math.floor(Number(args.fromSeq)))
      : null;
  const rec = await ensureSessionOpen(hostId, sessionPath, fromSeq == null ? 0 : fromSeq);
  const baseSeq =
    fromSeq != null
      ? fromSeq
      : rec.lastConsumedSeq != null
        ? rec.lastConsumedSeq
        : rec.sess.hello
          ? rec.sess.hello.seq || 0
          : 0;
  const already = rec.sess.findTurnEndAfter(baseSeq);
  if (already) {
    const out0 = buildTurnResult(already);
    rec.lastConsumedSeq = Math.max(rec.lastConsumedSeq || 0, out0.lastSeq || 0);
    return out0;
  }
  const res = await rec.sess.collectUntil(
    (m) => m.op === "event" && isTurnEndEvent(m.event),
    timeoutMs,
    baseSeq
  );
  const out = res.timedOut
    ? Object.assign(buildTurnResult(res.items, "timeout"), { error: "wait_turn timeout" })
    : buildTurnResult(res.items);
  rec.lastConsumedSeq = Math.max(rec.lastConsumedSeq || 0, baseSeq, out.lastSeq || 0);
  return out;
}

async function toolSendMessage(args) {
  const hostId = (args.hostId && String(args.hostId).trim()) || "";
  const sessionPath = String(args.sessionPath || "");
  const message = String(args.message || "");
  if (!message) throw new Error("send_message requires message");
  const mode = args.mode === "steer" || args.mode === "follow_up" ? args.mode : "prompt";
  let depth = effectiveDepth(args.depth);
  if (depth > MAX_DISPATCH_DEPTH) {
    throw new Error("dispatch depth limit reached (" + depth + " > " + MAX_DISPATCH_DEPTH + "); refusing to re-dispatch");
  }
  const rec = await ensureSessionOpen(hostId, sessionPath, null);
  const okSend = rec.sess.sendInput({ type: mode, message, depth });
  if (!okSend) throw new Error("session closed");
  return ok({ startSeq: rec.sess.lastSeq || 0 });
}

async function toolReadSession(args) {
  const hostId = (args.hostId && String(args.hostId).trim()) || "";
  const sessionPath = String(args.sessionPath || "");
  const fromSeq = Number.isFinite(Number(args.fromSeq)) ? Math.max(0, Math.floor(Number(args.fromSeq))) : 0;
  const limit = Number.isFinite(Number(args.limit)) ? Math.max(1, Math.floor(Number(args.limit))) : 200;
  const rec = await ensureSessionOpen(hostId, sessionPath, fromSeq);
  /* eventLog 为权威记录，清空等待队列避免长时间会话双份堆积 */
  rec.sess.queue.length = 0;
  const items = rec.sess.eventLog
    .filter((e) => e.seq > fromSeq)
    .slice(0, limit)
    .map((e) => e.msg);
  const events = [];
  const messages = [];
  for (const m of items) {
    if (m.op === "event" && m.event) {
      events.push(m.event);
      if (m.event.type === "message_end" && m.event.message) {
        messages.push({ role: m.event.message.role, text: extractText(m.event.message.content) });
      }
    }
  }
  return {
    running: !!rec.sess.running,
    seq: rec.sess.lastSeq || 0,
    events,
    messages,
  };
}

async function toolInterruptSession(args) {
  const hostId = (args.hostId && String(args.hostId).trim()) || "";
  const sessionPath = String(args.sessionPath || "");
  const rec = getSession(hostId, sessionPath);
  if (rec && !rec.sess.closed) {
    rec.sess.sendInput({ type: "abort" });
    rec.sess.close();
    sessions.delete(sessionKey(hostId, sessionPath));
    return ok({});
  }
  const hostCfg = localHubConfig();
  const stopReq = { type: "__agent", action: "stop_session", path: sessionPath };
  if (hostId) stopReq.hostId = hostId;
  const resp = await shortRequest(hostCfg, stopReq, 10000).catch((err) => {
    throw new Error(friendlyConnectError(err));
  });
  return { ok: !!resp.ok, error: resp.error };
}

async function toolRtLs(args) {
  const workspaceId = String(args.workspaceId || "");
  if (!workspaceId) throw new Error("rt_ls requires workspaceId");
  const hostCfg = localHubConfig();
  const resp = await shortRequest(
    hostCfg,
    {
      type: "__agent",
      action: "rt_ls",
      workspaceId,
      path: args.path || "",
      depth: args.depth,
      maxEntries: args.maxEntries,
    },
    10000
  ).catch((err) => {
    throw new Error(friendlyConnectError(err));
  });
  return resp;
}

async function toolRtRead(args) {
  const workspaceId = String(args.workspaceId || "");
  if (!workspaceId) throw new Error("rt_read requires workspaceId");
  const hostCfg = localHubConfig();
  const resp = await shortRequest(
    hostCfg,
    {
      type: "__agent",
      action: "rt_read",
      workspaceId,
      path: args.path || "",
      offset: args.offset,
      limit: args.limit,
      maxBytes: args.maxBytes,
      approvalId: args.approvalId,
    },
    10000
  ).catch((err) => {
    throw new Error(friendlyConnectError(err));
  });
  return resp;
}

const TOOLS = {
  list_agents: toolListAgents,
  dispatch_task: toolDispatchTask,
  wait_turn: toolWaitTurn,
  send_message: toolSendMessage,
  read_session: toolReadSession,
  interrupt_session: toolInterruptSession,
  rt_ls: toolRtLs,
  rt_read: toolRtRead,
};

/* ==================== MCP stdio JSON-RPC 2.0 Server ==================== */

const SERVER_INFO = { name: "pigui-mcp", version: "0.1.0" };

const TOOL_DEFS = [
  {
    name: "list_agents",
    description:
      "List available execution hosts and agent backends (local + registered remote hosts). Returns per-host online status, available runners (pi/codex/agy/hermes) and active sessions.",
    inputSchema: {
      type: "object",
      properties: { includeRemote: { type: "boolean", description: "Aggregate remote hosts from hosts.json via 1-hop relay." } },
    },
  },
  {
    name: "dispatch_task",
    description:
      "Dispatch a task to a host/agent backend (asynchronously). Opens a session, sends a prompt, and returns immediately with the session path and start sequence. Use wait_turn to collect the result.",
    inputSchema: {
      type: "object",
      required: ["cwd", "prompt"],
      properties: {
        hostId: { type: "string", description: "Target host name (omit for local)." },
        agentKind: { type: "string", enum: ["pi", "codex", "antigravity", "hermes"], description: "Backend agent (default pi)." },
        cwd: { type: "string", description: "Working directory for the task (also source workspace root for review)." },
        remoteCwd: { type: "string", description: "Target-host working directory when hostId is set (defaults to cwd)." },
        sessionPath: { type: "string", description: "Existing session file path (optional; a new one is generated on the target under its sessions root if omitted)." },
        prompt: { type: "string", description: "Task prompt." },
        mode: { type: "string", enum: ["review", "edit"], description: "review = read-only policy." },
        caller: { type: "string" },
        depth: { type: "integer", description: "Dispatch depth (recursion guard, default 0)." },
        repoAccess: { type: "string", enum: ["local", "rt", "auto"], description: "Review repo consistency policy." },
        model: { type: "string", description: "Model for the reviewer (e.g. provider/id for Pi; agy model name; default = backend default)." },
        thinkingLevel: { type: "string", description: "Thinking/effort level: default/off/minimal/low/medium/high/xhigh/max." },
      },
    },
  },
  {
    name: "wait_turn",
    description:
      "Wait for the current turn of a dispatched session to finish (agent_end/agent_settled or process exit). Returns the final reply text and tool summary.",
    inputSchema: {
      type: "object",
      required: ["sessionPath"],
      properties: {
        hostId: { type: "string" },
        sessionPath: { type: "string" },
        fromSeq: { type: "integer", description: "Wait for a turn end after this sequence number." },
        timeoutMs: { type: "integer", description: "Default 15000." },
      },
    },
  },
  {
    name: "send_message",
    description: "Continue an existing session with another turn (prompt / steer / follow_up).",
    inputSchema: {
      type: "object",
      required: ["sessionPath", "message"],
      properties: {
        hostId: { type: "string" },
        sessionPath: { type: "string" },
        message: { type: "string" },
        mode: { type: "string", enum: ["prompt", "steer", "follow_up"] },
        depth: { type: "integer" },
      },
    },
  },
  {
    name: "read_session",
    description: "Read buffered progress/events of a dispatched session (non-blocking).",
    inputSchema: {
      type: "object",
      required: ["sessionPath"],
      properties: {
        hostId: { type: "string" },
        sessionPath: { type: "string" },
        fromSeq: { type: "integer" },
        limit: { type: "integer", description: "Max events returned (default 200)." },
      },
    },
  },
  {
    name: "interrupt_session",
    description: "Interrupt a running session (abort current turn and stop the session).",
    inputSchema: {
      type: "object",
      required: ["sessionPath"],
      properties: { hostId: { type: "string" }, sessionPath: { type: "string" } },
    },
  },
  {
    name: "rt_ls",
    description: "List files in a read-only backsource workspace (git-tracked + diff files within the bound scope).",
    inputSchema: {
      type: "object",
      required: ["workspaceId"],
      properties: {
        workspaceId: { type: "string" },
        path: { type: "string", description: "Path relative to workspace root." },
        depth: { type: "integer" },
        maxEntries: { type: "integer" },
      },
    },
  },
  {
    name: "rt_read",
    description: "Read a file (line range) from a read-only backsource workspace. Out-of-workspace/sensitive files require an approvalId.",
    inputSchema: {
      type: "object",
      required: ["workspaceId", "path"],
      properties: {
        workspaceId: { type: "string" },
        path: { type: "string", description: "Path relative to workspace root." },
        offset: { type: "integer" },
        limit: { type: "integer" },
        maxBytes: { type: "integer" },
        approvalId: { type: "string", description: "One-shot approval token for out-of-scope/sensitive reads." },
      },
    },
  },
];

function writeJson(obj) {
  process.stdout.write(JSON.stringify(obj) + "\n");
}

function rpcResult(id, result) {
  return { jsonrpc: "2.0", id, result };
}

function rpcError(id, code, message) {
  return { jsonrpc: "2.0", id, error: { code, message } };
}

async function handleCall(id, name, args) {
  if (process.env.PIGUI_LOCAL_HUB_SCOPE && name !== "rt_ls" && name !== "rt_read") {
    return rpcError(id, -32602, "tool not allowed on scoped rt connection: " + name);
  }
  const fn = TOOLS[name];
  if (!fn) return rpcError(id, -32602, "unknown tool: " + name);
  try {
    const result = await fn(args || {});
    return rpcResult(id, { content: [{ type: "text", text: JSON.stringify(result, null, 2) }] });
  } catch (e) {
    return rpcResult(id, {
      content: [{ type: "text", text: JSON.stringify({ ok: false, error: e && e.message ? e.message : String(e) }) }],
      isError: true,
    });
  }
}

function handleRequest(msg) {
  const id = msg && msg.id !== undefined ? msg.id : null;
  const method = msg && msg.method;
  if (method === "initialize") {
    return rpcResult(id, {
      protocolVersion: "2024-11-05",
      capabilities: { tools: {} },
      serverInfo: SERVER_INFO,
    });
  }
  if (method === "notifications/initialized" || (method && method.startsWith("notifications/"))) {
    return null;
  }
  if (method === "ping") {
    return rpcResult(id, {});
  }
  if (method === "tools/list") {
    const scoped = !!(process.env.PIGUI_LOCAL_HUB_SCOPE && process.env.PIGUI_LOCAL_HUB_SCOPE.trim());
    const list = scoped ? TOOL_DEFS.filter((t) => t.name === "rt_ls" || t.name === "rt_read") : TOOL_DEFS;
    return rpcResult(id, { tools: list });
  }
  if (method === "tools/call") {
    return handleCall(id, msg.params && msg.params.name, msg.params && msg.params.arguments);
  }
  if (id === null) return null;
  return rpcError(id, -32601, "method not found: " + method);
}

function main() {
  process.stdin.setEncoding("utf8");
  let buf = "";
  process.stdin.on("data", (chunk) => {
    buf += chunk;
    let idx;
    while ((idx = buf.indexOf("\n")) >= 0) {
      const line = buf.slice(0, idx).trim();
      buf = buf.slice(idx + 1);
      if (!line) continue;
      let msg;
      try {
        msg = JSON.parse(line);
      } catch (e) {
        continue;
      }
      Promise.resolve(handleRequest(msg))
        .then((resp) => {
          if (resp !== null && resp !== undefined) writeJson(resp);
        })
        .catch((err) => {
          writeJson(rpcError(msg && msg.id, -32603, err && err.message ? err.message : String(err)));
        });
    }
  });
  process.stdin.on("end", () => {
    for (const rec of sessions.values()) {
      try {
        rec.sess.close();
      } catch (e) {
        /* ignore */
      }
    }
    process.exit(0);
  });
}

main();
