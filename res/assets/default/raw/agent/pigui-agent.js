#!/usr/bin/env node
// piGui 远程会话代理：在一台机器上监听 TCP JSONL，供本机 piGui 读取/控制远程 pi 会话。
//
// 用法：
//   node tools/pigui-agent.js --port 8765 --token <token> [--bind 127.0.0.1]
//
// 协议（每条一个 JSON 对象 + \n）：
//   连接第一行必须是 {"type":"__agent","action":...}
//   - ping            -> {"type":"__agent_response","ok":true,...}
//   - list_sessions   -> 扫描会话目录，返回 projects + sessions
//   - open            -> {"cwd":..., "sessionPath":...} 启动远端 pi --mode rpc，
//                        回 ok 后这条 TCP 连接变成纯 pi RPC JSONL 双向转发
//
// 安全：默认只监听 127.0.0.1，跨机建议通过 SSH 隧道（ssh -L）连接；token 可在 hosts.json 配。
// 环境变量：
//   PIGUI_AGENT_TOKEN       未给 --token 时用
//   PI_CODING_AGENT_SESSION_DIR  会话目录（与 piGui/pi 一致）
//   PIGUI_PI_CMD            覆盖启动 pi 的命令（测试时用假 pi）
//   PIGUI_AGENT_LOG         记录 open/switch 日志
const net = require("net");
const fs = require("fs");
const os = require("os");
const path = require("path");
const dgram = require("dgram");
const { spawn } = require("child_process");

function argVal(name, dflt) {
  const i = process.argv.indexOf(name);
  return i >= 0 && i + 1 < process.argv.length ? process.argv[i + 1] : dflt;
}
const PORT = parseInt(argVal("--port", process.env.PIGUI_AGENT_PORT || "8765"), 10);
const BIND = argVal("--bind", process.env.PIGUI_AGENT_BIND || "127.0.0.1");
const TOKEN = argVal("--token", process.env.PIGUI_AGENT_TOKEN || "");
const LOG_FILE = process.env.PIGUI_AGENT_LOG || "";
const MDNS_ENABLED = process.env.PIGUI_AGENT_MDNS !== "0" && !process.argv.includes("--no-mdns");
const MDNS_PORT = parseInt(argVal("--mdns-port", process.env.PIGUI_MDNS_PORT || "5353"), 10) || 5353;
const MDNS_GROUP = "224.0.0.251";
const MDNS_SERVICE = "_pigui-agent._tcp.local";
const MAX_SESSIONS_PER_PROJECT = 40;
const HEAD_BYTES = 96 * 1024;
const TAIL_BYTES = 64 * 1024;

function logLine(s) {
  if (!LOG_FILE) return;
  try {
    fs.appendFileSync(LOG_FILE, s + "\n");
  } catch (e) {
    /* ignore */
  }
}

function expandHome(p) {
  if (!p) return p;
  if (p === "~") return os.homedir();
  if (p.startsWith("~/") || p.startsWith("~\\")) return path.join(os.homedir(), p.slice(2));
  return p;
}

function sessionsRoot() {
  if (process.env.PIGUI_AGENT_SESSION_DIR) return process.env.PIGUI_AGENT_SESSION_DIR;
  if (process.env.PI_CODING_AGENT_SESSION_DIR) return process.env.PI_CODING_AGENT_SESSION_DIR;
  const agentDir = path.join(os.homedir(), ".pi", "agent");
  try {
    const settings = JSON.parse(fs.readFileSync(path.join(agentDir, "settings.json"), "utf8"));
    if (settings && typeof settings.sessionDir === "string" && settings.sessionDir) {
      return expandHome(settings.sessionDir);
    }
  } catch (e) {
    /* ignore */
  }
  return path.join(agentDir, "sessions");
}

function sanitizeTitle(text) {
  if (!text) return text;
  let out = "";
  for (const ch of String(text)) {
    const cp = ch.codePointAt(0);
    if (cp < 0x20 && cp !== 9) continue;
    out += ch;
  }
  out = out.replace(/\s+/g, " ").trim();
  if (out.length > 120) out = out.slice(0, 120);
  return out;
}

function parseSessionFile(filePath) {
  const info = { id: null, cwd: null, title: null, customName: null };
  let fd = -1;
  try {
    fd = fs.openSync(filePath, "r");
    const st = fs.fstatSync(fd);
    const headLen = Math.min(st.size, HEAD_BYTES);
    const head = Buffer.alloc(headLen);
    fs.readSync(fd, head, 0, headLen, 0);
    let state = 0;
    for (const line of head.toString("utf8").split("\n")) {
      if (!line.startsWith("{")) continue;
      let rec;
      try {
        rec = JSON.parse(line);
      } catch (e) {
        continue;
      }
      if (state === 0 && rec.type === "session") {
        if (typeof rec.id === "string") info.id = rec.id;
        if (typeof rec.cwd === "string") info.cwd = rec.cwd;
        state = 1;
      } else if (state === 1 && rec.type === "message") {
        const msg = rec.message;
        if (msg && msg.role === "user") {
          if (typeof msg.content === "string") {
            info.title = sanitizeTitle(msg.content);
          } else if (Array.isArray(msg.content)) {
            for (const item of msg.content) {
              if (item && item.type === "text" && typeof item.text === "string") {
                info.title = sanitizeTitle(item.text);
                break;
              }
            }
          }
          state = 2;
        }
      } else if (rec.type === "session_info" && typeof rec.name === "string" && rec.name) {
        info.customName = sanitizeTitle(rec.name);
      }
    }
    if (st.size > HEAD_BYTES) {
      const tailLen = Math.min(st.size, TAIL_BYTES);
      const tail = Buffer.alloc(tailLen);
      fs.readSync(fd, tail, 0, tailLen, st.size - tailLen);
      for (const line of tail.toString("utf8").split("\n")) {
        if (!line.startsWith("{")) continue;
        let rec;
        try {
          rec = JSON.parse(line);
        } catch (e) {
          continue;
        }
        if (rec.type === "session_info" && typeof rec.name === "string" && rec.name) {
          info.customName = sanitizeTitle(rec.name);
        }
      }
    }
  } catch (e) {
    /* ignore */
  } finally {
    if (fd >= 0) {
      try {
        fs.closeSync(fd);
      } catch (e) {
        /* ignore */
      }
    }
  }
  if (info.customName) info.title = info.customName;
  return info;
}

function normKey(dir) {
  return String(dir || "").replace(/\\/g, "/").replace(/\/+$/, "");
}

function scanSessions() {
  const root = sessionsRoot();
  const projectsByDir = new Map();
  let entries = [];
  try {
    entries = fs.readdirSync(root, { withFileTypes: true });
  } catch (e) {
    return [];
  }
  for (const projEnt of entries) {
    if (!projEnt.isDirectory()) continue;
    const projDir = path.join(root, projEnt.name);
    let files = [];
    try {
      files = fs.readdirSync(projDir);
    } catch (e) {
      continue;
    }
    for (const name of files) {
      if (!name.endsWith(".jsonl")) continue;
      const full = path.join(projDir, name);
      let st;
      try {
        st = fs.statSync(full);
      } catch (e) {
        continue;
      }
      if (!st.isFile()) continue;
      const parsed = parseSessionFile(full);
      const dir = parsed.cwd || projDir;
      const key = normKey(dir).toLowerCase();
      let proj = projectsByDir.get(key);
      if (!proj) {
        proj = { dir, name: path.basename(normKey(dir)) || dir, mtime_ms: 0, sessions: [] };
        projectsByDir.set(key, proj);
      }
      const mtime = Math.floor(st.mtimeMs);
      if (mtime > proj.mtime_ms) proj.mtime_ms = mtime;
      proj.sessions.push({
        path: full,
        id: parsed.id || "",
        cwd: dir,
        title: parsed.title || "",
        mtime_ms: mtime,
      });
    }
  }
  const projects = [];
  for (const proj of projectsByDir.values()) {
    proj.sessions.sort((a, b) => (b.mtime_ms - a.mtime_ms) || a.path.localeCompare(b.path));
    if (proj.sessions.length > MAX_SESSIONS_PER_PROJECT) {
      proj.sessions = proj.sessions.slice(0, MAX_SESSIONS_PER_PROJECT);
    }
    projects.push(proj);
  }
  projects.sort((a, b) => (b.mtime_ms - a.mtime_ms) || a.name.localeCompare(b.name));
  return projects;
}

function splitCommandLine(line) {
  const out = [];
  let cur = "";
  let quote = "";
  for (let i = 0; i < line.length; i++) {
    const c = line[i];
    if (quote) {
      if (c === quote) quote = "";
      else cur += c;
    } else if (c === '"' || c === "'") {
      quote = c;
    } else if (/\s/.test(c)) {
      if (cur) {
        out.push(cur);
        cur = "";
      }
    } else {
      cur += c;
    }
  }
  if (cur) out.push(cur);
  return out;
}

function buildPiSpawnArgs(cwd, sessionPath) {
  const extra = ["--mode", "rpc"];
  if (sessionPath) extra.push("--session", sessionPath);
  const custom = process.env.PIGUI_PI_CMD;
  if (custom && custom.trim()) {
    const parts = splitCommandLine(custom.trim());
    if (parts.length > 0) return { cmd: parts[0], args: [...parts.slice(1), ...extra] };
  }
  const home = os.homedir();
  const launcher = path.join(home, ".pi", "agent", "bin", "pi-launcher.js");
  if (fs.existsSync(launcher)) {
    return { cmd: process.execPath, args: [launcher, ...extra] };
  }
  return { cmd: process.platform === "win32" ? "pi.cmd" : "pi", args: extra, shell: process.platform === "win32" };
}

function sendJson(socket, obj) {
  if (socket.destroyed) return;
  socket.write(JSON.stringify(obj) + "\n");
}

function readFirstLine(socket, maxLen, cb) {
  let buf = Buffer.alloc(0);
  let done = false;
  const onData = (chunk) => {
    if (done) return;
    buf = Buffer.concat([buf, chunk]);
    if (buf.length > maxLen) {
      done = true;
      cleanup();
      cb(new Error("request too large"), null);
      return;
    }
    const idx = buf.indexOf(10);
    if (idx >= 0) {
      done = true;
      const line = buf.slice(0, idx).toString("utf8").trim();
      const rest = buf.slice(idx + 1);
      cleanup();
      cb(null, line, rest);
    }
  };
  const onErr = (err) => {
    if (done) return;
    done = true;
    cleanup();
    cb(err, null);
  };
  const onClose = () => {
    if (done) return;
    done = true;
    cleanup();
    cb(new Error("closed"), null);
  };
  function cleanup() {
    socket.removeListener("data", onData);
    socket.removeListener("error", onErr);
    socket.removeListener("close", onClose);
  }
  socket.on("data", onData);
  socket.on("error", onErr);
  socket.on("close", onClose);
}

function authOk(req) {
  if (!TOKEN) return true;
  return req && req.token === TOKEN;
}

function handleOpen(socket, req, leftover) {
  const cwd = req.cwd;
  const sessionPath = req.sessionPath || null;
  if (!cwd || !fs.existsSync(cwd) || !fs.statSync(cwd).isDirectory()) {
    sendJson(socket, {
      type: "__agent_response",
      action: "open",
      ok: false,
      error: "remote cwd does not exist: " + (cwd || ""),
    });
    socket.end();
    return;
  }
  const spec = buildPiSpawnArgs(cwd, sessionPath);
  const child = spawn(spec.cmd, spec.args, {
    cwd,
    shell: spec.shell === true,
    windowsHide: true,
    stdio: ["pipe", "pipe", "pipe"],
  });
  logLine(`open cwd=${cwd} session=${sessionPath || ""} cmd=${spec.cmd}`);
  let closed = false;
  const closeAll = () => {
    if (closed) return;
    closed = true;
    try {
      child.stdin.end();
    } catch (e) {
      /* ignore */
    }
    try {
      child.kill();
    } catch (e) {
      /* ignore */
    }
    try {
      socket.end();
    } catch (e) {
      /* ignore */
    }
  };
  child.on("error", (err) => {
    sendJson(socket, {
      type: "__agent_response",
      action: "open",
      ok: false,
      error: "failed to start pi: " + err.message,
    });
    socket.end();
  });
  child.on("spawn", () => {
    sendJson(socket, { type: "__agent_response", action: "open", ok: true, cwd, sessionPath });
    if (leftover && leftover.length > 0) {
      try {
        child.stdin.write(leftover);
      } catch (e) {
        /* ignore */
      }
    }
    // 握手完成后变成纯 JSONL 双向管道
    let inBuf = "";
    socket.on("data", (chunk) => {
      inBuf += chunk.toString("utf8");
      let idx;
      while ((idx = inBuf.indexOf("\n")) >= 0) {
        const line = inBuf.slice(0, idx);
        inBuf = inBuf.slice(idx + 1);
        if (child.stdin.writable) child.stdin.write(line + "\n");
      }
    });
    let outBuf = "";
    child.stdout.on("data", (chunk) => {
      if (socket.destroyed) return;
      outBuf += chunk.toString("utf8");
      let idx;
      while ((idx = outBuf.indexOf("\n")) >= 0) {
        const line = outBuf.slice(0, idx);
        outBuf = outBuf.slice(idx + 1);
        if (!socket.destroyed) socket.write(line + "\n");
      }
    });
    child.stderr.on("data", (chunk) => {
      logLine(`stderr ${chunk.toString("utf8").trim()}`);
    });
    child.on("exit", (code, signal) => {
      logLine(`exit code=${code} signal=${signal || ""}`);
      if (outBuf.trim() && !socket.destroyed) socket.write(outBuf.endsWith("\n") ? outBuf : outBuf + "\n");
      try {
        socket.end();
      } catch (e) {
        /* ignore */
      }
    });
    socket.on("close", closeAll);
    socket.on("error", closeAll);
  });
}


/* ==================== mDNS / DNS-SD 广播 ====================
 * 广播 _pigui-agent._tcp.local，供局域网里的 piGui 发现。TXT 里只放名称/平台/协议版本，
 * 不放 token（mDNS 是明文多播，token 得让用户当面/通过安全通道填）。 */
let mdnsSocket = null;
let mdnsStarted = false;

function mdnsSanitizeLabel(s) {
  let out = String(s || "").replace(/[^A-Za-z0-9_-]/g, "-").replace(/^-+|-+$/g, "");
  if (!out) out = "host";
  if (out.length > 40) out = out.slice(0, 40);
  return out;
}

function mdnsHostLabel() {
  return "pigui-" + mdnsSanitizeLabel(os.hostname());
}

function mdnsInstanceName() {
  let label = "piGui Agent (" + mdnsSanitizeLabel(os.hostname()) + "-" + PORT + ")";
  if (Buffer.byteLength(label, "utf8") > 63) label = label.slice(0, 63);
  return label + "." + MDNS_SERVICE;
}

function mdnsTargetHost() {
  return mdnsHostLabel() + ".local";
}

function mdnsAddresses() {
  const forced = process.env.PIGUI_AGENT_ADVERTISE_HOST || "";
  if (forced) return [forced];
  const out = [];
  try {
    const ifs = os.networkInterfaces();
    for (const name of Object.keys(ifs)) {
      for (const info of ifs[name] || []) {
        const isV4 = info.family === "IPv4" || info.family === 4;
        if (!isV4 || info.internal) continue;
        const addr = info.address;
        if (!addr || addr.startsWith("169.254.")) continue;
        if (!out.includes(addr)) out.push(addr);
      }
    }
  } catch (e) {
    /* ignore */
  }
  if (out.length === 0) out.push("127.0.0.1");
  return out;
}

function dnsEncodeName(name) {
  const parts = String(name || "").replace(/\.+$/, "").split(".").filter(Boolean);
  const chunks = [];
  for (const part of parts) {
    const b = Buffer.from(part, "utf8");
    const n = Math.min(b.length, 63);
    chunks.push(Buffer.from([n]));
    chunks.push(b.subarray(0, n));
  }
  chunks.push(Buffer.from([0]));
  return Buffer.concat(chunks);
}

function dnsReadName(buf, start) {
  let off = start;
  let next = start;
  let jumped = false;
  let guard = 0;
  const labels = [];
  while (off < buf.length && guard++ < 64) {
    const c = buf[off];
    if (c === 0) {
      if (!jumped) next = off + 1;
      return { name: labels.join("."), next };
    }
    if ((c & 0xc0) === 0xc0) {
      if (off + 1 >= buf.length) return null;
      const ptr = ((c & 0x3f) << 8) | buf[off + 1];
      if (!jumped) next = off + 2;
      jumped = true;
      off = ptr;
      continue;
    }
    if (c & 0xc0) return null;
    off++;
    if (off + c > buf.length) return null;
    labels.push(buf.slice(off, off + c).toString("utf8"));
    off += c;
  }
  return null;
}

function dnsRR(name, type, cls, ttl, rdata) {
  const nb = dnsEncodeName(name);
  const head = Buffer.alloc(10);
  head.writeUInt16BE(type, 0);
  head.writeUInt16BE(cls, 2);
  head.writeUInt32BE(ttl, 4);
  head.writeUInt16BE(rdata.length, 8);
  return Buffer.concat([nb, head, rdata]);
}

function mdnsDnsRecords() {
  const instance = mdnsInstanceName();
  const target = mdnsTargetHost();
  const ptr = dnsRR(MDNS_SERVICE, 12, 1, 120, dnsEncodeName(instance));
  const targetBuf = dnsEncodeName(target);
  const srvData = Buffer.alloc(6 + targetBuf.length);
  srvData.writeUInt16BE(0, 0);
  srvData.writeUInt16BE(0, 2);
  srvData.writeUInt16BE(PORT, 4);
  targetBuf.copy(srvData, 6);
  const srv = dnsRR(instance, 33, 0x8001, 120, srvData);
  let hostname = "";
  try {
    hostname = os.hostname();
  } catch (e) {
    /* ignore */
  }
  const txtItems = ["ver=1", "os=" + process.platform, "name=" + hostname, "port=" + PORT];
  const txtData = Buffer.concat(
    txtItems.map((x) => {
      const b = Buffer.from(x, "utf8");
      return Buffer.concat([Buffer.from([Math.min(b.length, 255)]), b.subarray(0, 255)]);
    })
  );
  const txt = dnsRR(instance, 16, 0x8001, 120, txtData);
  const aRecords = mdnsAddresses()
    .map((addr) => {
      const parts = String(addr).split(".").map((x) => parseInt(x, 10));
      if (parts.length !== 4 || parts.some((n) => !(n >= 0 && n <= 255))) return null;
      return dnsRR(target, 1, 0x8001, 120, Buffer.from(parts));
    })
    .filter(Boolean);
  return { ptr, srv, txt, aRecords, all: [ptr, srv, txt, ...aRecords] };
}

function mdnsMakeResponse(id, question, records) {
  const head = Buffer.alloc(12);
  head.writeUInt16BE(id & 0xffff, 0);
  head.writeUInt16BE(0x8400, 2); /* QR=1, AA=1 */
  head.writeUInt16BE(question ? 1 : 0, 4);
  head.writeUInt16BE(records.length, 6);
  head.writeUInt16BE(0, 8);
  head.writeUInt16BE(0, 10);
  return Buffer.concat(question ? [head, question, ...records] : [head, ...records]);
}

function mdnsHandleQuery(buf, rinfo) {
  if (!buf || buf.length < 12) return;
  const flags = buf.readUInt16BE(2);
  if (flags & 0x8000) return; /* 只响应查询 */
  const qd = buf.readUInt16BE(4);
  if (qd < 1) return;
  let off = 12;
  let qname = "";
  let qEnd = 0;
  for (let i = 0; i < qd; i++) {
    const r = dnsReadName(buf, off);
    if (!r) return;
    if (i === 0) {
      if (r.next + 4 > buf.length) return;
      qname = r.name;
      qEnd = r.next + 4;
    }
    off = r.next + 4;
    if (off > buf.length) return;
  }
  const lower = qname.toLowerCase();
  const instance = mdnsInstanceName().toLowerCase();
  const target = mdnsTargetHost().toLowerCase();
  const isService = lower === MDNS_SERVICE;
  const isServicesList = lower === "_services._dns-sd._udp.local";
  const isInstance = lower === instance;
  const isTarget = lower === target;
  if (!isService && !isServicesList && !isInstance && !isTarget) return;
  const recs = mdnsDnsRecords();
  let answers;
  if (isServicesList) answers = [recs.ptr];
  else if (isTarget && !isService && !isInstance) answers = recs.aRecords;
  else if (isInstance && !isService) answers = [recs.srv, recs.txt, ...recs.aRecords];
  else answers = recs.all;
  if (answers.length === 0) return;
  const question = buf.subarray(12, qEnd);
  const resp = mdnsMakeResponse(buf.readUInt16BE(0), question, answers);
  if (!mdnsSocket) return;
  const unicast = rinfo && rinfo.port && rinfo.port !== MDNS_PORT;
  if (unicast) {
    mdnsSocket.send(resp, 0, resp.length, rinfo.port, rinfo.address, () => {});
  } else {
    mdnsSocket.send(resp, 0, resp.length, MDNS_PORT, MDNS_GROUP, () => {});
  }
}

function startMdns() {
  if (!MDNS_ENABLED || mdnsStarted) return;
  mdnsStarted = true;
  try {
    const sock = dgram.createSocket({ type: "udp4", reuseAddr: true });
    mdnsSocket = sock;
    sock.on("error", (err) => {
      logLine("mdns error " + (err && err.message ? err.message : String(err)));
      if (mdnsSocket === sock) mdnsSocket = null;
      try {
        sock.close();
      } catch (e) {
        /* ignore */
      }
    });
    sock.on("message", (msg, rinfo) => {
      try {
        mdnsHandleQuery(msg, rinfo);
      } catch (e) {
        logLine("mdns handle error " + (e && e.message ? e.message : String(e)));
      }
    });
    sock.bind(MDNS_PORT, () => {
      try {
        sock.addMembership(MDNS_GROUP);
      } catch (e) {
        logLine("mdns join error " + (e && e.message ? e.message : String(e)));
      }
      try {
        sock.setMulticastTTL(255);
        sock.setMulticastLoopback(true);
      } catch (e) {
        /* ignore */
      }
      logLine("mdns listen " + MDNS_GROUP + ":" + MDNS_PORT + " " + mdnsInstanceName());
      const sendAnnounce = () => {
        if (!mdnsSocket) return;
        try {
          const recs = mdnsDnsRecords();
          const ann = mdnsMakeResponse(0, null, recs.all);
          mdnsSocket.send(ann, 0, ann.length, MDNS_PORT, MDNS_GROUP, () => {});
        } catch (e) {
          /* ignore */
        }
      };
      sendAnnounce();
      setTimeout(sendAnnounce, 1200).unref();
      setTimeout(sendAnnounce, 3500).unref();
      setInterval(sendAnnounce, 60000).unref();
    });
  } catch (e) {
    logLine("mdns start error " + (e && e.message ? e.message : String(e)));
    mdnsSocket = null;
  }
}

const server = net.createServer((socket) => {
  socket.setNoDelay && socket.setNoDelay(true);
  readFirstLine(socket, 4 * 1024 * 1024, (err, line, leftover) => {
    if (err) {
      try {
        socket.destroy();
      } catch (e) {
        /* ignore */
      }
      return;
    }
    let req;
    try {
      req = JSON.parse(line);
    } catch (e) {
      sendJson(socket, { type: "__agent_response", ok: false, error: "invalid json" });
      socket.end();
      return;
    }
    if (!req || req.type !== "__agent" || !authOk(req)) {
      sendJson(socket, { type: "__agent_response", ok: false, error: "unauthorized" });
      socket.end();
      return;
    }
    const action = req.action;
    if (action === "ping") {
      let user = "";
      try {
        user = os.userInfo().username;
      } catch (e) {
        /* ignore */
      }
      sendJson(socket, {
        type: "__agent_response",
        action: "ping",
        ok: true,
        version: 1,
        os: process.platform,
        hostname: os.hostname(),
        user,
        session_root: sessionsRoot(),
      });
      socket.end();
      return;
    }
    if (action === "list_sessions") {
      let projects = [];
      try {
        projects = scanSessions();
      } catch (e) {
        sendJson(socket, {
          type: "__agent_response",
          action: "list_sessions",
          ok: false,
          error: String(e && e.message ? e.message : e),
        });
        socket.end();
        return;
      }
      sendJson(socket, {
        type: "__agent_response",
        action: "list_sessions",
        ok: true,
        session_root: sessionsRoot(),
        projects,
      });
      socket.end();
      return;
    }
    if (action === "open") {
      // 后续数据转给子进程；先摘掉 readFirstLine 的监听（它已在回调里 cleanup）
      handleOpen(socket, req, leftover);
      return;
    }
    sendJson(socket, { type: "__agent_response", action, ok: false, error: "unknown action" });
    socket.end();
  });
});

server.listen(PORT, BIND, () => {
  logLine(`listen ${BIND}:${PORT} sessions=${sessionsRoot()}`);
  console.log(`piGui agent listening on ${BIND}:${PORT}`);
  startMdns();
});
