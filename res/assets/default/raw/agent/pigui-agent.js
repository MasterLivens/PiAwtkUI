#!/usr/bin/env node
// piGui 远程会话代理：在一台机器上监听 TCP JSONL，供本机 piGui 读取/控制远程 pi 会话。
//
// 用法：
//   node tools/pigui-agent.js --port 8765 --token <token> [--bind 127.0.0.1]
//
// 传输安全：连接建立后先做基于 token 的 HMAC 握手（token 本身不在网络上传输），
// 随后所有 JSONL / pi RPC 数据都用 AES-256-GCM 帧加密（每方向独立密钥 + 递增 nonce）。
// 明文旧协议会被拒绝。
//
// 加密握手后的应用协议（每条一个 JSON 对象 + \n，均在密文帧内）：
//   - ping            -> {"type":"__agent_response","ok":true,...}
//   - list_sessions   -> 扫描会话目录，返回 projects + sessions
//   - open            -> {"cwd":..., "sessionPath":...} 启动远端 pi --mode rpc，
//                        回 ok 后这条加密 TCP 连接变成 pi RPC JSONL 双向转发
//
// 默认只监听 127.0.0.1；界面启动本机服务时可绑定 0.0.0.0，靠 token 鉴权和加密通道保护。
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
const crypto = require("crypto");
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

function agentHome() {
  const h = process.env.PIGUI_AGENT_HOME;
  return h && String(h).trim() ? path.resolve(expandHome(String(h).trim())) : os.homedir();
}

function listDirs(reqPath) {
  const home = agentHome();
  let target = reqPath && String(reqPath).trim() ? expandHome(String(reqPath).trim()) : home;
  if (!path.isAbsolute(target)) target = path.resolve(home, target);
  target = path.resolve(target);
  let st;
  try {
    st = fs.statSync(target);
  } catch (e) {
    return { ok: false, error: "folder not found: " + target };
  }
  if (!st.isDirectory()) return { ok: false, error: "not a folder: " + target };
  let entries;
  try {
    entries = fs.readdirSync(target, { withFileTypes: true });
  } catch (e) {
    return { ok: false, error: "cannot read folder: " + String(e && e.message ? e.message : e) };
  }
  const dirs = [];
  for (const ent of entries) {
    if (!ent || !ent.name || ent.name.startsWith(".")) continue;
    const full = path.join(target, ent.name);
    let isDir = ent.isDirectory();
    if (!isDir && ent.isSymbolicLink()) {
      try {
        isDir = fs.statSync(full).isDirectory();
      } catch (e) {
        isDir = false;
      }
    }
    if (isDir) dirs.push({ name: ent.name, path: full });
  }
  dirs.sort((a, b) => a.name.localeCompare(b.name, undefined, { numeric: true, sensitivity: "base" }));
  const par = path.dirname(target);
  return {
    ok: true,
    path: target,
    parent: par === target ? "" : par,
    home,
    dirs,
  };
}

function makeDir(reqPath, reqName) {
  const home = agentHome();
  let base = reqPath && String(reqPath).trim() ? expandHome(String(reqPath).trim()) : home;
  if (!path.isAbsolute(base)) base = path.resolve(home, base);
  base = path.resolve(base);
  const name = String(reqName || "").trim();
  if (!name) return { ok: false, error: "folder name cannot be empty" };
  if (name === "." || name === ".." || /[\\/\0]/.test(name)) {
    return { ok: false, error: "invalid folder name" };
  }
  let st;
  try {
    st = fs.statSync(base);
  } catch (e) {
    return { ok: false, error: "parent folder not found: " + base };
  }
  if (!st.isDirectory()) return { ok: false, error: "parent is not a folder: " + base };
  const full = path.join(base, name);
  if (fs.existsSync(full)) return { ok: false, error: "folder already exists: " + name };
  try {
    fs.mkdirSync(full);
  } catch (e) {
    return { ok: false, error: "mkdir failed: " + String(e && e.message ? e.message : e) };
  }
  return { ok: true, path: full, parent: base };
}

function trashRoot() {
  const env = process.env.PIGUI_AGENT_TRASH_DIR;
  if (env && String(env).trim()) return path.resolve(expandHome(String(env).trim()));
  return path.join(agentHome(), ".pi", "agent", "trash");
}

function isSubpath(root, target) {
  const r = path.resolve(root);
  const t = path.resolve(target);
  const rel = path.relative(r, t);
  return !!rel && rel !== "." && rel !== ".." && !rel.startsWith(".." + path.sep) &&
    !path.isAbsolute(rel);
}

function isInsideLexical(root, target) {
  const r = path.resolve(root);
  const t = path.resolve(target);
  const rel = path.relative(r, t);
  return !!rel && rel !== "." && rel !== ".." && !rel.startsWith(".." + path.sep) &&
    !path.isAbsolute(rel);
}

function realpathOrNull(p) {
  try {
    return fs.realpathSync(p);
  } catch (e) {
    return null;
  }
}

/* 已存在文件的安全校验：词法上在 root 内 + 最终 realpath 也在 root 内（防目录 symlink 逃逸）；
   拒绝最终成员本身是 symlink（只处理普通 .jsonl 会话文件）。 */
function checkExistingInside(root, target) {
  if (!isInsideLexical(root, target)) {
    return { ok: false, error: "path is outside allowed directory" };
  }
  const rootReal = realpathOrNull(root);
  if (!rootReal) return { ok: false, error: "allowed directory not found" };
  let lst;
  try {
    lst = fs.lstatSync(target);
  } catch (e) {
    return { ok: false, error: "file not found" };
  }
  if (lst.isSymbolicLink()) return { ok: false, error: "symlink is not allowed" };
  if (!lst.isFile()) return { ok: false, error: "not a regular file" };
  const targetReal = realpathOrNull(target);
  if (!targetReal || !isSubpath(rootReal, targetReal)) {
    return { ok: false, error: "path escapes allowed directory" };
  }
  return { ok: true, real: targetReal };
}

/* 待创建目标的安全校验：词法上在 root 内 + 最近已存在的父目录 realpath 也在 root 内
   （目标父目录可能是 symlink 指向 root 外）。 */
function checkDestinationInside(root, target) {
  if (!isInsideLexical(root, target)) {
    return { ok: false, error: "path is outside allowed directory" };
  }
  const rootReal = realpathOrNull(root);
  if (!rootReal) return { ok: false, error: "allowed directory not found" };
  let cur = path.dirname(path.resolve(target));
  for (;;) {
    if (fs.existsSync(cur)) {
      const curReal = realpathOrNull(cur);
      if (!curReal) return { ok: false, error: "path escapes allowed directory" };
      if (path.resolve(curReal) !== path.resolve(rootReal) && !isSubpath(rootReal, curReal)) {
        return { ok: false, error: "path escapes allowed directory" };
      }
      break;
    }
    const parent = path.dirname(cur);
    if (parent === cur) return { ok: false, error: "destination parent not found" };
    cur = parent;
  }
  return { ok: true };
}

function uniqueDestPath(dir, name) {
  let cand = path.join(dir, name);
  if (!fs.existsSync(cand)) return cand;
  const ext = path.extname(name);
  const base = ext ? name.slice(0, name.length - ext.length) : name;
  for (let n = 2; n < 500; n++) {
    cand = path.join(dir, base + "~" + n + ext);
    if (!fs.existsSync(cand)) return cand;
  }
  throw new Error("too many duplicate names");
}

function moveFileSync(src, dst) {
  fs.mkdirSync(path.dirname(dst), { recursive: true });
  try {
    fs.renameSync(src, dst);
  } catch (e) {
    if (e && e.code === "EXDEV") {
      fs.copyFileSync(src, dst);
      fs.unlinkSync(src);
    } else {
      throw e;
    }
  }
}

function deleteSession(reqPath) {
  if (!reqPath) return { ok: false, error: "session path is empty" };
  const root = sessionsRoot();
  const target = path.resolve(expandHome(String(reqPath)));
  if (!target.toLowerCase().endsWith(".jsonl")) {
    return { ok: false, error: "not a session file" };
  }
  const check = checkExistingInside(root, target);
  if (!check.ok) return check;
  const realTarget = check.real;
  if (process.env.PIGUI_AGENT_PURGE === "1") {
    try {
      fs.unlinkSync(realTarget);
    } catch (e) {
      return { ok: false, error: "delete failed: " + String(e && e.message ? e.message : e) };
    }
    logLine("delete purge " + realTarget);
    return { ok: true, path: "" };
  }
  try {
    const now = new Date();
    const p2 = (n) => String(n).padStart(2, "0");
    const stamp =
      String(now.getFullYear()) + p2(now.getMonth() + 1) + p2(now.getDate()) + "-" +
      p2(now.getHours()) + p2(now.getMinutes()) + p2(now.getSeconds());
    const proj = path.basename(path.dirname(realTarget)) || "misc";
    const destDir = path.join(trashRoot(), stamp, proj);
    const dst = uniqueDestPath(destDir, path.basename(realTarget));
    moveFileSync(realTarget, dst);
    logLine("delete session " + realTarget + " -> " + dst);
    return { ok: true, path: dst };
  } catch (e) {
    return { ok: false, error: String(e && e.message ? e.message : e) };
  }
}

function undeleteSession(req) {
  const fromRaw = req && req.from;
  const toRaw = req && req.to;
  if (!fromRaw || !toRaw) return { ok: false, error: "missing restore path" };
  const from = path.resolve(expandHome(String(fromRaw)));
  const to = path.resolve(expandHome(String(toRaw)));
  if (!from.toLowerCase().endsWith(".jsonl")) {
    return { ok: false, error: "trash path is not a session file" };
  }
  if (!to.toLowerCase().endsWith(".jsonl")) {
    return { ok: false, error: "target is not a session path" };
  }
  const fromCheck = checkExistingInside(trashRoot(), from);
  if (!fromCheck.ok) return fromCheck;
  const destCheck = checkDestinationInside(sessionsRoot(), to);
  if (!destCheck.ok) return destCheck;
  try {
    const dst = uniqueDestPath(path.dirname(to), path.basename(to));
    moveFileSync(fromCheck.real, dst);
    logLine("undelete session " + fromCheck.real + " -> " + dst);
    return { ok: true, path: dst };
  } catch (e) {
    return { ok: false, error: String(e && e.message ? e.message : e) };
  }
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

const SECURE_MASTER_LABEL = "piGui-agent-v2";
const SECURE_MAX_FRAME = 16 * 1024 * 1024;

function secureMasterKey() {
  return crypto
    .createHmac("sha256", SECURE_MASTER_LABEL)
    .update(String(TOKEN || ""), "utf8")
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

/* 加密连接：握手用 HMAC 证明双方持有同一个 token（token 本身不传输），
 * 握手后所有 JSONL / pi RPC 数据都走 AES-256-GCM 帧。 */
function createSecureConn(socket) {
  const state = {
    socket,
    established: false,
    closed: false,
    rawBuf: Buffer.alloc(0),
    sendKey: null,
    recvKey: null,
    sendSeq: 0,
    recvSeq: 0,
    onData: null,
    onReady: null,
    onClose: null,
  };
  const master = secureMasterKey();
  let phase = 0;
  let cnonce = "";
  let snonce = "";
  let handshakeTimer = setTimeout(() => fail("handshake timeout"), 15000);

  function fail(reason) {
    if (state.closed) return;
    state.closed = true;
    if (handshakeTimer) {
      clearTimeout(handshakeTimer);
      handshakeTimer = null;
    }
    logLine("secure error " + reason);
    try {
      socket.destroy();
    } catch (e) {
      /* ignore */
    }
    if (state.onClose) {
      const cb = state.onClose;
      state.onClose = null;
      try {
        cb();
      } catch (e) {
        /* ignore */
      }
    }
  }

  function sendPlain(plainBuf) {
    if (state.closed || !state.established) return false;
    const data = Buffer.isBuffer(plainBuf) ? plainBuf : Buffer.from(String(plainBuf), "utf8");
    if (data.length > SECURE_MAX_FRAME - 16) {
      fail("frame too large");
      return false;
    }
    try {
      const clen = data.length + 16;
      const hdr = Buffer.alloc(4);
      hdr.writeUInt32BE(clen, 0);
      const nonce = secureNonce(state.sendSeq++);
      const cipher = crypto.createCipheriv("aes-256-gcm", state.sendKey, nonce, {
        authTagLength: 16,
      });
      cipher.setAAD(hdr);
      const ct = Buffer.concat([cipher.update(data), cipher.final()]);
      const tag = cipher.getAuthTag();
      socket.write(Buffer.concat([hdr, ct, tag]));
      return true;
    } catch (e) {
      fail("encrypt failed: " + (e && e.message ? e.message : String(e)));
      return false;
    }
  }

  function sendJson(obj) {
    return sendPlain(JSON.stringify(obj) + "\n");
  }

  function end() {
    try {
      socket.end();
    } catch (e) {
      /* ignore */
    }
  }

  function processRaw() {
    while (!state.closed && state.established) {
      if (state.rawBuf.length < 4) return;
      const clen = state.rawBuf.readUInt32BE(0);
      if (clen < 16 || clen > SECURE_MAX_FRAME) {
        fail("invalid frame length");
        return;
      }
      if (state.rawBuf.length < 4 + clen) return;
      const hdr = state.rawBuf.subarray(0, 4);
      const body = state.rawBuf.subarray(4, 4 + clen);
      state.rawBuf = state.rawBuf.subarray(4 + clen);
      const nonce = secureNonce(state.recvSeq++);
      let plain;
      try {
        const decipher = crypto.createDecipheriv("aes-256-gcm", state.recvKey, nonce, {
          authTagLength: 16,
        });
        decipher.setAAD(hdr);
        decipher.setAuthTag(body.subarray(clen - 16));
        plain = Buffer.concat([decipher.update(body.subarray(0, clen - 16)), decipher.final()]);
      } catch (e) {
        fail("decrypt/verify failed");
        return;
      }
      if (state.onData) state.onData(plain);
    }
  }

  function processBuffer() {
    while (!state.closed && !state.established) {
      const idx = state.rawBuf.indexOf(10);
      if (idx < 0) {
        if (state.rawBuf.length > 1024) fail("handshake too long");
        return;
      }
      if (idx > 1024) {
        fail("handshake too long");
        return;
      }
      const line = state.rawBuf.subarray(0, idx).toString("utf8").trim();
      state.rawBuf = state.rawBuf.subarray(idx + 1);
      if (phase === 0) {
        const m = /^PIGUI2 ([0-9a-f]{32})$/.exec(line);
        if (!m) {
          try {
            socket.write("PIGUI2-ERR protocol\n");
          } catch (e) {
            /* ignore */
          }
          fail("bad hello");
          return;
        }
        cnonce = m[1];
        snonce = crypto.randomBytes(16).toString("hex");
        const proof = secureHmacHex(master, "piGui-v2-server", cnonce, snonce);
        try {
          socket.write("PIGUI2-OK " + snonce + " " + proof + "\n");
        } catch (e) {
          fail("write hello failed");
          return;
        }
        phase = 1;
      } else if (phase === 1) {
        const m = /^PIGUI2-AUTH ([0-9a-f]{64})$/.exec(line);
        const expected = secureHmacHex(master, "piGui-v2-client", cnonce, snonce);
        if (!m || !timingSafeHexEqual(m[1], expected)) {
          try {
            socket.write("PIGUI2-ERR unauthorized\n");
          } catch (e) {
            /* ignore */
          }
          fail("bad auth");
          return;
        }
        state.sendKey = secureSessionKey(master, "piGui-v2-s", cnonce, snonce);
        state.recvKey = secureSessionKey(master, "piGui-v2-c", cnonce, snonce);
        state.sendSeq = 0;
        state.recvSeq = 0;
        state.established = true;
        phase = 2;
        if (handshakeTimer) {
          clearTimeout(handshakeTimer);
          handshakeTimer = null;
        }
        if (state.onReady) {
          const cb = state.onReady;
          state.onReady = null;
          cb();
        }
      }
    }
    if (state.established) processRaw();
  }

  socket.on("data", (chunk) => {
    if (state.closed) return;
    state.rawBuf = Buffer.concat([state.rawBuf, chunk]);
    processBuffer();
  });
  socket.on("error", (err) => fail("socket error: " + (err && err.message ? err.message : String(err))));
  socket.on("close", () => fail("closed"));

  state.send = sendPlain;
  state.sendJson = sendJson;
  state.end = end;
  state.fail = fail;
  return state;
}

function handleOpen(conn, req, leftover) {
  const cwd = req.cwd;
  const sessionPath = req.sessionPath || null;
  if (!cwd || !fs.existsSync(cwd) || !fs.statSync(cwd).isDirectory()) {
    conn.sendJson({
      type: "__agent_response",
      action: "open",
      ok: false,
      error: "remote cwd does not exist: " + (cwd || ""),
    });
    conn.end();
    return;
  }
  const spec = buildPiSpawnArgs(cwd, sessionPath);
  const childEnv = Object.assign({}, process.env, {
    PYTHONIOENCODING: "utf-8",
    PYTHONUTF8: "1",
  });
  const child = spawn(spec.cmd, spec.args, {
    cwd,
    env: childEnv,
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
  };
  conn.onClose = closeAll;
  child.on("error", (err) => {
    conn.sendJson({
      type: "__agent_response",
      action: "open",
      ok: false,
      error: "failed to start pi: " + err.message,
    });
    conn.end();
  });
  child.on("spawn", () => {
    conn.sendJson({ type: "__agent_response", action: "open", ok: true, cwd, sessionPath });
    if (leftover && leftover.length > 0) {
      try {
        child.stdin.write(leftover);
      } catch (e) {
        /* ignore */
      }
    }
    conn.onData = (chunk) => {
      if (child.stdin.writable) {
        try {
          child.stdin.write(chunk);
        } catch (e) {
          /* ignore */
        }
      }
    };
    child.stdout.on("data", (chunk) => {
      if (!conn.closed) conn.send(chunk);
    });
    child.stderr.on("data", (chunk) => {
      logLine(`stderr ${chunk.toString("utf8").trim()}`);
    });
    child.on("exit", (code, signal) => {
      logLine(`exit code=${code} signal=${signal || ""}`);
    });
    child.on("close", () => {
      conn.end();
    });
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
  const conn = createSecureConn(socket);
  let opened = false;
  let plainText = "";

  function processLines() {
    let idx;
    while (!opened && !conn.closed && (idx = plainText.indexOf("\n")) >= 0) {
      const line = plainText.slice(0, idx);
      plainText = plainText.slice(idx + 1);
      let req;
      try {
        req = JSON.parse(line);
      } catch (e) {
        conn.sendJson({ type: "__agent_response", ok: false, error: "invalid json" });
        conn.end();
        return;
      }
      if (!req || req.type !== "__agent") {
        conn.sendJson({ type: "__agent_response", ok: false, error: "unauthorized" });
        conn.end();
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
        conn.sendJson({
          type: "__agent_response",
          action: "ping",
          ok: true,
          version: 1,
          os: process.platform,
          hostname: os.hostname(),
          user,
          session_root: sessionsRoot(),
        });
        conn.end();
        return;
      }
      if (action === "list_sessions") {
        let projects = [];
        try {
          projects = scanSessions();
        } catch (e) {
          conn.sendJson({
            type: "__agent_response",
            action: "list_sessions",
            ok: false,
            error: String(e && e.message ? e.message : e),
          });
          conn.end();
          return;
        }
        conn.sendJson({
          type: "__agent_response",
          action: "list_sessions",
          ok: true,
          session_root: sessionsRoot(),
          projects,
        });
        conn.end();
        return;
      }
      if (action === "list_dirs") {
        let r;
        try {
          r = listDirs(req.path);
        } catch (e) {
          r = { ok: false, error: String(e && e.message ? e.message : e) };
        }
        conn.sendJson(Object.assign({ type: "__agent_response", action: "list_dirs" }, r));
        conn.end();
        return;
      }
      if (action === "mkdir") {
        let r;
        try {
          r = makeDir(req.path, req.name);
        } catch (e) {
          r = { ok: false, error: String(e && e.message ? e.message : e) };
        }
        conn.sendJson(Object.assign({ type: "__agent_response", action: "mkdir" }, r));
        conn.end();
        return;
      }
      if (action === "delete_session") {
        let r;
        try {
          r = deleteSession(req.path);
        } catch (e) {
          r = { ok: false, error: String(e && e.message ? e.message : e) };
        }
        conn.sendJson(Object.assign({ type: "__agent_response", action: "delete_session" }, r));
        conn.end();
        return;
      }
      if (action === "undelete_session") {
        let r;
        try {
          r = undeleteSession(req);
        } catch (e) {
          r = { ok: false, error: String(e && e.message ? e.message : e) };
        }
        conn.sendJson(Object.assign({ type: "__agent_response", action: "undelete_session" }, r));
        conn.end();
        return;
      }
      if (action === "open") {
        opened = true;
        handleOpen(conn, req, plainText);
        plainText = "";
        return;
      }
      conn.sendJson({ type: "__agent_response", action, ok: false, error: "unknown action" });
      conn.end();
      return;
    }
  }

  conn.onData = (chunk) => {
    plainText += chunk.toString("utf8");
    if (!opened) processLines();
  };
});

server.listen(PORT, BIND, () => {
  logLine(`listen ${BIND}:${PORT} sessions=${sessionsRoot()}`);
  console.log(`piGui agent listening on ${BIND}:${PORT}`);
  startMdns();
});
