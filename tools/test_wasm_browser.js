#!/usr/bin/env node
// 真实浏览器（Headless Chrome + CDP）WASM 模拟手机端多标签页同步验收测试（零 npm 依赖）。
// 验证：
//   1. Hub 静态文件托管（/ -> index.html, /js/pigui.wasm -> application/wasm, 防路径穿越 403）；
//   2. 两个不同视口宽度的浏览器标签页加载 AWTK WASM（pigui.wasm）并经 PIGUI2 + AES-256-GCM 连接同一 Hub 会话；
//   3. 模拟桌面客户端 + 两个 WASM 标签页共享唯一 pi 进程（start 次数 = 1）；
//   4. 桌面发 prompt -> 两个 WASM 标签页均实时收到唯一用户消息、流式 assistant 回复和工具调用；
//   5. 两个 WASM 标签页各自发送输入，均由 Hub 串行写入唯一 pi 并同步全端；
//   6. 标签页 1 本地折叠工具卡片不影响标签页 2 的折叠状态；
//   7. 标签页 2 断线期间产生新事件 -> 重连带 fromSeq 补齐断线期间事件（needResync=false）。
const assert = require("assert");
const crypto = require("crypto");
const fs = require("fs");
const http = require("http");
const net = require("net");
const os = require("os");
const path = require("path");
const { spawn } = require("child_process");

const ROOT = path.resolve(__dirname, "..");
const AGENT_JS = path.join(ROOT, "res", "assets", "default", "raw", "agent", "pigui-agent.js");
const FAKEPI_JS = path.join(ROOT, "tools", "fakepi_hub.js");
const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

function findBrowser() {
  const cands = [
    process.env.CHROME_BIN,
    "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
    "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
    "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
    "/usr/bin/google-chrome",
    "/usr/bin/chromium",
    "/usr/bin/chromium-browser",
  ].filter(Boolean);
  for (const p of cands) {
    if (fs.existsSync(p)) return p;
  }
  return null;
}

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

function httpGet(url) {
  return new Promise((resolve, reject) => {
    http
      .get(url, (res) => {
        const chunks = [];
        res.on("data", (d) => chunks.push(d));
        res.on("end", () =>
          resolve({ status: res.statusCode, headers: res.headers, body: Buffer.concat(chunks) })
        );
      })
      .on("error", reject);
  });
}

function httpPut(url) {
  return new Promise((resolve, reject) => {
    const u = new URL(url);
    const req = http.request(
      { hostname: u.hostname, port: u.port, path: u.pathname + u.search, method: "PUT" },
      (res) => {
        const chunks = [];
        res.on("data", (d) => chunks.push(d));
        res.on("end", () =>
          resolve({ status: res.statusCode, body: Buffer.concat(chunks).toString("utf8") })
        );
      }
    );
    req.on("error", reject);
    req.end();
  });
}

function wsEncode(opcode, buf) {
  const payload = Buffer.isBuffer(buf) ? buf : Buffer.from(buf || "");
  const len = payload.length;
  let hdr;
  if (len < 126) hdr = Buffer.from([0x80 | opcode, 0x80 | len]);
  else if (len < 65536) {
    hdr = Buffer.alloc(4);
    hdr[0] = 0x80 | opcode;
    hdr[1] = 0x80 | 126;
    hdr.writeUInt16BE(len, 2);
  } else {
    hdr = Buffer.alloc(10);
    hdr[0] = 0x80 | opcode;
    hdr[1] = 0x80 | 127;
    hdr.writeBigUInt64BE(BigInt(len), 2);
  }
  const mask = crypto.randomBytes(4);
  const out = Buffer.allocUnsafe(len);
  for (let i = 0; i < len; i++) out[i] = payload[i] ^ mask[i & 3];
  return Buffer.concat([hdr, mask, out]);
}

class RawWs {
  constructor(urlStr) {
    this.url = new URL(urlStr);
    this.sock = null;
    this.rawBuf = Buffer.alloc(0);
    this.fragOp = 0;
    this.fragBufs = [];
    this.onMessage = null;
  }
  connect() {
    return new Promise((resolve, reject) => {
      const sock = net.createConnection({
        host: this.url.hostname,
        port: parseInt(this.url.port, 10),
      });
      this.sock = sock;
      const key = crypto.randomBytes(16).toString("base64");
      let upgraded = false;
      let hdr = Buffer.alloc(0);
      sock.on("connect", () => {
        sock.write(
          `GET ${this.url.pathname}${this.url.search} HTTP/1.1\r\n` +
            `Host: ${this.url.host}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n` +
            `Sec-WebSocket-Key: ${key}\r\nSec-WebSocket-Version: 13\r\n\r\n`
        );
      });
      sock.on("data", (c) => {
        if (!upgraded) {
          hdr = Buffer.concat([hdr, c]);
          const idx = hdr.indexOf("\r\n\r\n");
          if (idx < 0) return;
          const headStr = hdr.subarray(0, idx).toString("utf8");
          if (!headStr.startsWith("HTTP/1.1 101")) {
            reject(new Error("WS upgrade failed: " + headStr));
            return;
          }
          upgraded = true;
          this.rawBuf = hdr.subarray(idx + 4);
          this._parse();
          resolve();
          return;
        }
        this.rawBuf = Buffer.concat([this.rawBuf, c]);
        this._parse();
      });
      sock.on("error", (e) => {
        if (!upgraded) reject(e);
      });
    });
  }
  _parse() {
    while (this.rawBuf.length >= 2) {
      const b0 = this.rawBuf[0];
      const b1 = this.rawBuf[1];
      const fin = (b0 & 0x80) !== 0;
      const op = b0 & 0x0f;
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
      const pl = Buffer.from(this.rawBuf.subarray(off, off + plen));
      this.rawBuf = this.rawBuf.subarray(off + plen);
      if (op === 0x9) {
        this.sock.write(wsEncode(0xA, pl));
        continue;
      }
      if (op === 0x8) return;
      if (op === 0x1 || op === 0x2) {
        if (fin) {
          if (this.onMessage) this.onMessage(op, pl);
        } else {
          this.fragOp = op;
          this.fragBufs = [pl];
        }
      } else if (op === 0x0 && this.fragOp) {
        this.fragBufs.push(pl);
        if (fin) {
          const full = Buffer.concat(this.fragBufs);
          const fop = this.fragOp;
          this.fragOp = 0;
          this.fragBufs = [];
          if (this.onMessage) this.onMessage(fop, full);
        }
      }
    }
  }
  sendText(s) {
    this.sock.write(wsEncode(0x1, Buffer.from(s, "utf8")));
  }
  sendBinary(b) {
    this.sock.write(wsEncode(0x2, b));
  }
  close() {
    try {
      this.sock.end();
    } catch (e) {}
  }
}

class CdpTab {
  constructor(wsUrl) {
    this.ws = new RawWs(wsUrl);
    this.seq = 0;
    this.pending = new Map();
    this.logs = [];
  }
  async connect() {
    this.ws.onMessage = (op, pl) => {
      if (op !== 0x1) return;
      const msg = JSON.parse(pl.toString("utf8"));
      if (msg.id && this.pending.has(msg.id)) {
        const p = this.pending.get(msg.id);
        this.pending.delete(msg.id);
        if (msg.error) p.reject(new Error(JSON.stringify(msg.error)));
        else p.resolve(msg.result);
      } else if (msg.method === "Runtime.consoleAPICalled") {
        const text = (msg.params.args || []).map((a) => a.value || a.description || "").join(" ");
        this.logs.push(text);
      } else if (msg.method === "Runtime.exceptionThrown") {
        this.logs.push("EXCEPTION: " + JSON.stringify(msg.params.exceptionDetails));
      }
    };
    await this.ws.connect();
    await this.send("Runtime.enable");
    await this.send("Page.enable");
  }
  send(method, params = {}) {
    const id = ++this.seq;
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error("CDP timeout: " + method));
      }, 15000);
      this.pending.set(id, {
        resolve: (v) => {
          clearTimeout(t);
          resolve(v);
        },
        reject: (e) => {
          clearTimeout(t);
          reject(e);
        },
      });
      this.ws.sendText(JSON.stringify({ id, method, params }));
    });
  }
  async evalJson(expr) {
    const res = await this.send("Runtime.evaluate", {
      expression: `JSON.stringify((() => { return (${expr}); })())`,
      returnByValue: true,
    });
    if (res.exceptionDetails) {
      throw new Error("JS eval error: " + JSON.stringify(res.exceptionDetails));
    }
    const v = res.result && res.result.value;
    return v ? JSON.parse(v) : null;
  }
  close() {
    this.ws.close();
  }
}

class DesktopSimClient {
  constructor(port, token) {
    this.ws = new RawWs(`ws://127.0.0.1:${port}/`);
    this.token = token;
    this.master = crypto.createHmac("sha256", "piGui-agent-v2").update(token, "utf8").digest();
    this.sendKey = null;
    this.recvKey = null;
    this.sendSeq = 0;
    this.recvSeq = 0;
    this.plainBuf = "";
    this.events = [];
  }
  async connectAndSubscribe(cwd, sessionPath) {
    await this.ws.connect();
    const cnonce = crypto.randomBytes(16).toString("hex");
    await new Promise((resolve, reject) => {
      let step = 0;
      this.ws.onMessage = (op, pl) => {
        if (step === 0) {
          const m = /^PIGUI2-OK ([0-9a-f]{32}) ([0-9a-f]{64})$/.exec(pl.toString("utf8").trim());
          if (!m) return reject(new Error("bad handshake"));
          const snonce = m[1];
          const cp = crypto
            .createHmac("sha256", this.master)
            .update(`piGui-v2-client|${cnonce}|${snonce}`)
            .digest("hex");
          this.ws.sendText(`PIGUI2-AUTH ${cp}`);
          this.sendKey = crypto
            .createHmac("sha256", this.master)
            .update(`piGui-v2-c|${cnonce}|${snonce}`)
            .digest();
          this.recvKey = crypto
            .createHmac("sha256", this.master)
            .update(`piGui-v2-s|${cnonce}|${snonce}`)
            .digest();
          step = 1;
          this.sendJson({
            type: "__agent",
            action: "subscribe",
            cwd,
            sessionPath,
            fromSeq: 0,
            clientId: "desktop-sim",
          });
        } else if (op === 0x2) {
          const clen = pl.readUInt32BE(0);
          const hdr = pl.subarray(0, 4);
          const body = pl.subarray(4);
          const n = Buffer.alloc(12);
          n.writeBigUInt64BE(BigInt(this.recvSeq++), 4);
          const d = crypto.createDecipheriv("aes-256-gcm", this.recvKey, n, { authTagLength: 16 });
          d.setAAD(hdr);
          d.setAuthTag(body.subarray(clen - 16));
          this.plainBuf += Buffer.concat([d.update(body.subarray(0, clen - 16)), d.final()]).toString(
            "utf8"
          );
          let idx;
          while ((idx = this.plainBuf.indexOf("\n")) >= 0) {
            const line = this.plainBuf.slice(0, idx).trim();
            this.plainBuf = this.plainBuf.slice(idx + 1);
            if (!line) continue;
            const obj = JSON.parse(line);
            if (step === 1 && obj.op === "hello") {
              step = 2;
              resolve(obj);
            } else {
              this.events.push(obj);
            }
          }
        }
      };
      this.ws.sendText(`PIGUI2 ${cnonce}`);
    });
  }
  sendJson(obj) {
    const plain = Buffer.from(JSON.stringify(obj) + "\n", "utf8");
    const hdr = Buffer.alloc(4);
    hdr.writeUInt32BE(plain.length + 16, 0);
    const n = Buffer.alloc(12);
    n.writeBigUInt64BE(BigInt(this.sendSeq++), 4);
    const c = crypto.createCipheriv("aes-256-gcm", this.sendKey, n, { authTagLength: 16 });
    c.setAAD(hdr);
    const ct = Buffer.concat([c.update(plain), c.final()]);
    this.ws.sendBinary(Buffer.concat([hdr, ct, c.getAuthTag()]));
  }
  close() {
    this.ws.close();
  }
}

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

async function waitUntil(fn, timeoutMs = 15000, desc = "") {
  const end = Date.now() + timeoutMs;
  let last = null;
  while (Date.now() < end) {
    try {
      last = await fn();
      if (last) return last;
    } catch (e) {
      last = e.message;
    }
    await sleep(120);
  }
  throw new Error(`Timeout waiting for ${desc} (last=${JSON.stringify(last)})`);
}

function startAgent(port, token, envExtra) {
  return new Promise((resolve, reject) => {
    const proc = spawn(
      process.execPath,
      [AGENT_JS, "--port", String(port), "--token", token, "--bind", "127.0.0.1", "--no-mdns"],
      { env: Object.assign({}, process.env, envExtra), stdio: ["ignore", "pipe", "pipe"] }
    );
    let out = "";
    const t = setTimeout(() => reject(new Error("agent start timeout: " + out)), 6000);
    proc.stdout.on("data", (d) => {
      out += d.toString("utf8");
      if (out.includes("listening on ws://")) {
        clearTimeout(t);
        resolve(proc);
      }
    });
    proc.stderr.on("data", (d) => (out += d.toString("utf8")));
  });
}

async function main() {
  const browserBin = findBrowser();
  if (!browserBin) {
    throw new Error("No Chrome/Edge browser found for WASM E2E test");
  }

  const wd = fs.mkdtempSync(path.join(os.tmpdir(), "pigui_wasm_e2e_"));
  const sessionsDir = path.join(wd, "sessions");
  const projDir = path.join(wd, "proj");
  const sFolder = path.join(sessionsDir, "proj");
  fs.mkdirSync(sFolder, { recursive: true });
  fs.mkdirSync(projDir, { recursive: true });
  const sessionPath = path.join(sFolder, "wasm_sync.jsonl");
  fs.writeFileSync(
    sessionPath,
    JSON.stringify({ type: "session", version: 3, id: "wasm_sync", cwd: projDir }) + "\n"
  );
  const fakeLog = path.join(wd, "fakepi.log");
  const token = "wasm_e2e_token_0123456789abcdef";

  const hubPort = await getFreePort();
  const cdpPort = await getFreePort();
  const userDataDir = path.join(wd, "chrome_profile");

  const agent = await startAgent(hubPort, token, {
    PIGUI_AGENT_SESSION_DIR: sessionsDir,
    PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`,
    FAKEPI_LOG: fakeLog,
    PIGUI_AGENT_IDLE_MS: "60000",
  });

  let chrome = null;
  let tab1 = null;
  let tab2 = null;
  let desktop = null;

  try {
    // 1. 验证 Hub 静态托管与防路径穿越
    const rIndex = await httpGet(`http://127.0.0.1:${hubPort}/`);
    assert.strictEqual(rIndex.status, 200);
    assert.ok(String(rIndex.headers["content-type"]).includes("text/html"));
    assert.ok(rIndex.body.toString("utf8").includes("js/awtk_web.js"));

    const rWasm = await httpGet(`http://127.0.0.1:${hubPort}/js/pigui.wasm`);
    assert.strictEqual(rWasm.status, 200);
    assert.strictEqual(rWasm.headers["content-type"], "application/wasm");
    assert.ok(rWasm.body.length > 200000);

    const rTrav = await httpGet(`http://127.0.0.1:${hubPort}/../agent/pigui-agent.js`);
    assert.ok(rTrav.status === 403 || rTrav.status === 404);
    console.log("  [ok] Hub hosts WASM static bundle (index.html + application/wasm + traversal blocked)");

    // 2. 启动 Headless Chrome
    chrome = spawn(
      browserBin,
      [
        "--headless=new",
        "--disable-gpu",
        "--no-first-run",
        "--no-default-browser-check",
        `--remote-debugging-port=${cdpPort}`,
        `--user-data-dir=${userDataDir}`,
        "about:blank",
      ],
      { stdio: ["ignore", "ignore", "pipe"] }
    );
    await waitUntil(async () => {
      const r = await httpGet(`http://127.0.0.1:${cdpPort}/json/version`);
      return r.status === 200;
    }, 10000, "Chrome CDP ready");

    // 3. 桌面模拟客户端先订阅会话
    desktop = new DesktopSimClient(hubPort, token);
    await desktop.connectAndSubscribe(projDir, sessionPath);
    console.log("  [ok] Desktop client subscribed to session");

    // 4. 先测试真实鼠标点击交互：无参数打开主页 -> 点 Token 输入框输入 -> 点 Connect to Hub -> 点会话行进入聊天
    const clickTabInfo = JSON.parse(
      (await httpPut(`http://127.0.0.1:${cdpPort}/json/new?about:blank`)).body
    );
    const clickTab = new CdpTab(clickTabInfo.webSocketDebuggerUrl);
    await clickTab.connect();
    await clickTab.send("Emulation.setDeviceMetricsOverride", {
      width: 390,
      height: 844,
      deviceScaleFactor: 2,
      mobile: true,
    });
    await clickTab.send("Page.navigate", { url: `http://127.0.0.1:${hubPort}/` });
    await waitUntil(async () => {
      const s = await clickTab.evalJson("window.piGuiWeb && window.piGuiWeb.getState()");
      return s && s.view === 0 ? s : null;
    }, 10000, "Connect view ready");
    if (process.env.WASM_SHOT_DIR) {
      await sleep(150);
      const s0 = await clickTab.send("Page.captureScreenshot", { format: "png" });
      fs.writeFileSync(path.join(process.env.WASM_SHOT_DIR, "wasm_view_connect.png"), Buffer.from(s0.data, "base64"));
    }
    // 点击 Token 输入框 (panel_connect y=52, ed_token y=130..168 -> 全局 y=182..220)
    async function mouseClick(tab, x, y) {
      await tab.send("Input.dispatchMouseEvent", { type: "mouseMoved", x, y, button: "none" });
      await tab.send("Input.dispatchMouseEvent", { type: "mousePressed", x, y, button: "left", clickCount: 1 });
      await sleep(40);
      await tab.send("Input.dispatchMouseEvent", { type: "mouseReleased", x, y, button: "left", clickCount: 1 });
    }
    await mouseClick(clickTab, 180, 200);
    await waitUntil(async () => {
      return await clickTab.evalJson("!!(document.querySelector('input#awtk_edit') && !document.querySelector('input#awtk_edit').hidden)");
    }, 5000, "HTML input overlay shown for ed_token");
    await clickTab.send("Input.insertText", { text: token });
    await sleep(80);
    // 点击 Connect to Hub 按钮 (panel_connect y=52, b_conn y=188..230 -> 全局 y=240..282)
    await mouseClick(clickTab, 180, 260);
    await waitUntil(async () => {
      const s = await clickTab.evalJson("window.piGuiWeb.getState()");
      return s && s.view === 1 && s.sessionCount >= 1 ? s : null;
    }, 10000, "Click Connect to Hub -> Sessions view");
    if (process.env.WASM_SHOT_DIR) {
      await sleep(150);
      const s1 = await clickTab.send("Page.captureScreenshot", { format: "png" });
      fs.writeFileSync(path.join(process.env.WASM_SHOT_DIR, "wasm_view_sessions.png"), Buffer.from(s1.data, "base64"));
    }
    // 点击顶部右侧 Refresh 按钮 (x~345, y=26) 刷新会话列表并等待真实刷新完成
    const listSeqBefore = (await clickTab.evalJson("window.piGuiWeb.getState()")).listSeq || 0;
    await mouseClick(clickTab, 345, 26);
    await waitUntil(async () => {
      const s = await clickTab.evalJson("window.piGuiWeb.getState()");
      return s && s.view === 1 && s.sessionCount >= 1 && (s.listSeq || 0) > listSeqBefore ? s : null;
    }, 8000, "Click Refresh on Sessions view");
    // 点击第一条会话行 (sidebar y=52, sv_sessions y=52 -> 104; section 30 + proj 38 -> srow y=68..110 -> 全局 y=172..214)
    await mouseClick(clickTab, 180, 193);
    await waitUntil(async () => {
      const s = await clickTab.evalJson("window.piGuiWeb.getState()");
      return s && s.view === 2 && s.connected ? s : null;
    }, 10000, "Click session row -> Chat view connected");
    // 在聊天页真鼠标点底部输入框 -> 输入文字 -> 点 Send 按钮
    await mouseClick(clickTab, 120, 815);
    await waitUntil(async () => {
      return await clickTab.evalJson("!!(document.querySelector('textarea#awtk_edit, input#awtk_edit') && !document.querySelector('textarea#awtk_edit, input#awtk_edit').hidden)");
    }, 5000, "HTML input overlay shown for chat ed_input");
    await clickTab.send("Input.insertText", { text: "hi via mobile touch" });
    await sleep(80);
    await mouseClick(clickTab, 290, 815);
    await waitUntil(async () => {
      const s = await clickTab.evalJson("window.piGuiWeb.getState()");
      return s && s.items.some((x) => x.text.includes("echo:1:hi via mobile touch")) ? s : null;
    }, 10000, "Real click Send in mobile Chat -> synced reply");
    // 点击 < Back 返回会话列表，再点回会话确认历史完整加载
    await mouseClick(clickTab, 40, 26);
    await waitUntil(async () => {
      const s = await clickTab.evalJson("window.piGuiWeb.getState()");
      return s && s.view === 1 && s.sessionCount >= 1 ? s : null;
    }, 8000, "Click < Back -> Sessions view");
    await mouseClick(clickTab, 180, 193);
    await waitUntil(async () => {
      const s = await clickTab.evalJson("window.piGuiWeb.getState()");
      return s && s.view === 2 && s.connected && s.items.some((x) => x.text.includes("hi via mobile touch")) ? s : null;
    }, 10000, "Re-enter session -> history reloaded");
    clickTab.close();
    console.log("  [ok] Real mouse clicks verified: Token -> Connect -> Refresh -> Session -> Send -> Back -> Reload");

    // 5. 在浏览器中打开两个不同视口尺寸的 WASM 标签页（模拟手机 390x844 + 桌面浏览器宽屏 1280x800）
    const url =
      `http://127.0.0.1:${hubPort}/?token=${encodeURIComponent(token)}` +
      `&session=${encodeURIComponent(sessionPath)}&cwd=${encodeURIComponent(projDir)}`;

    const t1Info = JSON.parse((await httpPut(`http://127.0.0.1:${cdpPort}/json/new?about:blank`)).body);
    const t2Info = JSON.parse((await httpPut(`http://127.0.0.1:${cdpPort}/json/new?about:blank`)).body);

    tab1 = new CdpTab(t1Info.webSocketDebuggerUrl);
    tab2 = new CdpTab(t2Info.webSocketDebuggerUrl);
    await tab1.connect();
    await tab2.connect();
    await tab1.send("Emulation.setDeviceMetricsOverride", {
      width: 390,
      height: 844,
      deviceScaleFactor: 2,
      mobile: true,
    });
    await tab2.send("Emulation.setDeviceMetricsOverride", {
      width: 1280,
      height: 800,
      deviceScaleFactor: 1,
      mobile: false,
    });
    await tab1.send("Page.navigate", { url });
    await tab2.send("Page.navigate", { url });

    const st1 = await waitUntil(async () => {
      const s = await tab1.evalJson("window.piGuiWeb && window.piGuiWeb.getState()");
      return s && s.connected && s.mode === "mobile" ? s : null;
    }, 15000, "WASM Tab 1 (mobile) connected");
    const st2 = await waitUntil(async () => {
      const s = await tab2.evalJson("window.piGuiWeb && window.piGuiWeb.getState()");
      return s && s.connected && s.mode === "desktop" && s.sidebarVisible && s.sessionCount >= 1 && s.model ? s : null;
    }, 15000, "WASM Tab 2 (desktop wide) connected with sidebar + model");

    assert.notStrictEqual(st1.clientId, st2.clientId);
    assert.strictEqual(st1.mode, "mobile");
    assert.strictEqual(st2.mode, "desktop");
    assert.strictEqual(st2.sidebarVisible, true);
    assert.strictEqual(st2.model, "fake/fake-hub");
    assert.strictEqual(st2.thinkingLevel, "medium");
    // 验证 canvas 真正渲染出来
    const hasCanvas = await tab1.evalJson("!!document.querySelector('canvas')");
    assert.strictEqual(hasCanvas, true, "AWTK WASM canvas must be mounted");
    console.log(
      `  [ok] Mobile(390x844) + Desktop-wide(1280x800, sidebar+model=${st2.model}) WASM tabs subscribed over encrypted WS`
    );

    // 5. 桌面发 prompt（含中文、英文、单码点与 ZWJ 组合彩色 Emoji）-> 两个 WASM 标签页实时收到
    const deskMsg = "你好桌面端！Hello 🚀✅ 👨‍👩‍👧‍👦 🇨🇳 自动换行与原生字体排版测试";
    desktop.sendJson({
      type: "__hub",
      op: "input",
      clientId: "desktop-sim",
      payload: { type: "prompt", id: "d-1", message: deskMsg },
    });

    const s1AfterDesk = await waitUntil(async () => {
      const s = await tab1.evalJson("window.piGuiWeb.getState()");
      return s && s.items.some((x) => x.text.includes("echo:2:" + deskMsg)) && s.items.some((x) => x.type === 3) ? s : null;
    }, 10000, "Tab 1 desktop prompt sync");
    const s2AfterDesk = await waitUntil(async () => {
      const s = await tab2.evalJson("window.piGuiWeb.getState()");
      return s && s.items.some((x) => x.text.includes("echo:2:" + deskMsg)) && s.items.some((x) => x.type === 3) ? s : null;
    }, 10000, "Tab 2 desktop prompt sync");

    // 确认 user message 不重复（只 1 条）
    const userCount1 = s1AfterDesk.items.filter(
      (x) => x.type === 0 && x.text === deskMsg
    ).length;
    const userCount2 = s2AfterDesk.items.filter(
      (x) => x.type === 0 && x.text === deskMsg
    ).length;
    assert.strictEqual(userCount1, 1);
    assert.strictEqual(userCount2, 1);
    // 验证浏览器原生字体已接管：零 try font load 警告，且未分配 1024x1024 字模图集
    assert.strictEqual(
      tab1.logs.filter((l) => l.includes("try font load")).length,
      0,
      "Browser native font must produce zero 'try font load' warnings"
    );
    assert.strictEqual(
      tab1.logs.some((l) => l.includes("createMutableImage")),
      false,
      "Pure browser native font must not allocate 1024x1024 glyph atlas"
    );
    await sleep(250);
    if (process.env.WASM_SHOT_PATH) {
      const shot = await tab1.send("Page.captureScreenshot", { format: "png" });
      fs.writeFileSync(process.env.WASM_SHOT_PATH, Buffer.from(shot.data, "base64"));
      console.log("  [ok] Saved mobile viewport screenshot ->", process.env.WASM_SHOT_PATH);
    }
    if (process.env.WASM_SHOT_DIR) {
      const shot1 = await tab1.send("Page.captureScreenshot", { format: "png" });
      fs.writeFileSync(path.join(process.env.WASM_SHOT_DIR, "wasm_view_chat_mobile.png"), Buffer.from(shot1.data, "base64"));
      const shot2 = await tab2.send("Page.captureScreenshot", { format: "png" });
      fs.writeFileSync(path.join(process.env.WASM_SHOT_DIR, "wasm_view_desktop_1280.png"), Buffer.from(shot2.data, "base64"));
    }

    // 5b. 验证动态窗口缩放：Tab 2 从 1280x800 缩窄到 420x800 自动切换 mobile，再拉宽回 1280x800 自动切回 desktop
    await tab2.send("Emulation.setDeviceMetricsOverride", {
      width: 420,
      height: 800,
      deviceScaleFactor: 1,
      mobile: true,
    });
    await waitUntil(async () => {
      const s = await tab2.evalJson("window.piGuiWeb.getState()");
      return s && s.mode === "mobile" && s.winW === 420 ? s : null;
    }, 5000, "Live resize desktop -> mobile");
    await tab2.send("Emulation.setDeviceMetricsOverride", {
      width: 1280,
      height: 800,
      deviceScaleFactor: 1,
      mobile: false,
    });
    await waitUntil(async () => {
      const s = await tab2.evalJson("window.piGuiWeb.getState()");
      return s && s.mode === "desktop" && s.winW === 1280 && s.sidebarVisible ? s : null;
    }, 5000, "Live resize mobile -> desktop");
    console.log("  [ok] Live responsive resize verified (1280x800 desktop <-> 420x800 mobile)");
    console.log("  [ok] Desktop prompt synced to both WASM tabs (deduplicated user msg + stream + tool + native browser font)");

    // 6. Tab 1 本地展开工具卡片，验证 Tab 2 保持折叠（各端折叠互不影响）
    const toolIdx = s1AfterDesk.items.findIndex((x) => x.type === 3);
    assert.ok(toolIdx >= 0, "expected a tool item in transcript");
    assert.strictEqual(s1AfterDesk.items[toolIdx].collapsed, true);
    assert.strictEqual(s2AfterDesk.items[toolIdx].collapsed, true);
    await tab1.evalJson(`window.piGuiWeb.toggleItem(${toolIdx})`);
    const s1Toggled = await tab1.evalJson("window.piGuiWeb.getState()");
    const s2Unchanged = await tab2.evalJson("window.piGuiWeb.getState()");
    assert.strictEqual(s1Toggled.items[toolIdx].collapsed, false);
    assert.strictEqual(s2Unchanged.items[toolIdx].collapsed, true);
    console.log("  [ok] Independent local folding verified (Tab 1 expanded, Tab 2 stayed collapsed)");

    // 7. 两个 WASM 标签页各自发送输入 -> Hub 串行处理，全部三端一致同步
    await tab1.evalJson('window.piGuiWeb.sendPrompt("from wasm tab 1")');
    await tab2.evalJson('window.piGuiWeb.sendPrompt("from wasm tab 2")');

    await waitUntil(async () => {
      const s1 = await tab1.evalJson("window.piGuiWeb.getState()");
      const s2 = await tab2.evalJson("window.piGuiWeb.getState()");
      return (
        s1.items.some((x) => x.text.includes("from wasm tab 2")) &&
        s2.items.some((x) => x.text.includes("from wasm tab 1")) &&
        s1.items.some((x) => x.text.includes("echo:4:")) &&
        s2.items.some((x) => x.text.includes("echo:4:"))
      );
    }, 10000, "both WASM tabs prompts synced");
    assert.ok(
      desktop.events.some((e) => e.op === "event" && JSON.stringify(e).includes("from wasm tab 2")),
      "Desktop must also see WASM tab 2 prompt"
    );
    console.log("  [ok] Prompts from both WASM tabs serialized by Hub and synced to all 3 clients");

    // 8. Tab 2 断线 -> Tab 1 发消息 -> Tab 2 重连带 fromSeq 补齐
    const seqBeforeDrop = (await tab2.evalJson("window.piGuiWeb.getState()")).seq;
    await tab2.evalJson("window.piGuiWeb.disconnect()");
    await waitUntil(async () => {
      const s = await tab2.evalJson("window.piGuiWeb.getState()");
      return s && !s.connected;
    }, 5000, "Tab 2 disconnected");

    await tab1.evalJson('window.piGuiWeb.sendPrompt("while tab 2 offline")');
    await waitUntil(async () => {
      const s = await tab1.evalJson("window.piGuiWeb.getState()");
      return s && s.items.some((x) => x.text.includes("echo:5:while tab 2 offline"));
    }, 10000, "Tab 1 turn 5 settled");

    await tab2.evalJson("window.piGuiWeb.reconnect()");
    const s2Reconn = await waitUntil(async () => {
      const s = await tab2.evalJson("window.piGuiWeb.getState()");
      return s && s.connected && s.items.some((x) => x.text.includes("echo:5:while tab 2 offline"))
        ? s
        : null;
    }, 10000, "Tab 2 reconnected and caught up");
    assert.strictEqual(s2Reconn.needResync, false);
    assert.ok(s2Reconn.seq > seqBeforeDrop);
    console.log(`  [ok] WASM Tab 2 reconnected fromSeq=${seqBeforeDrop} -> seq=${s2Reconn.seq} (needResync=false)`);

    // 8b. 验证手机端发送 abort 控制命令能够到达唯一 pi 进程
    await tab1.evalJson("window.piGuiWeb.stop()");
    await waitUntil(async () => {
      return fs.readFileSync(fakeLog, "utf8").split("\n").some((l) => l.trim() === "abort");
    }, 5000, "abort command reached pi");
    console.log("  [ok] Mobile remote Stop (abort) command forwarded by Hub to pi");

    // 9. 全程只有 1 个 pi 进程
    const starts = fs
      .readFileSync(fakeLog, "utf8")
      .split("\n")
      .filter((l) => l.startsWith("start pid="));
    assert.strictEqual(starts.length, 1, "expected 1 pi process, got " + starts.length);
    console.log("  [ok] Single pi process shared across desktop + 2 WASM browser tabs");

    console.log("\nAll WASM Browser E2E tests PASSED.");
  } catch (err) {
    try {
      if (tab1) {
        console.error("--- Tab 1 diag ---", JSON.stringify(await tab1.evalJson(
          "({href: location.href, hasMod: !!window.Module, hasFn: !!(window.Module && Module._pigui_web_get_state_json), state: (function(){ try { return window.piGuiWeb && window.piGuiWeb.getState(); } catch(e){ return 'ERR:' + e.message; } })()})"
        )));
      }
    } catch (e2) {}
    if (tab1 && tab1.logs.length) console.error("--- Tab 1 console ---\n" + tab1.logs.slice(0, 40).join("\n"));
    if (tab2 && tab2.logs.length) console.error("--- Tab 2 console ---\n" + tab2.logs.slice(0, 40).join("\n"));
    throw err;
  } finally {
    if (desktop) desktop.close();
    if (tab1) tab1.close();
    if (tab2) tab2.close();
    if (chrome) {
      try {
        chrome.kill();
      } catch (e) {}
    }
    try {
      agent.kill();
    } catch (e) {}
    await sleep(300);
    try {
      fs.rmSync(wd, { recursive: true, force: true });
    } catch (e) {}
  }
}

main().catch((err) => {
  console.error("WASM E2E FAILED:", err);
  process.exit(1);
});
