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
const { spawn } = require("child_process");

function argVal(name, dflt) {
  const i = process.argv.indexOf(name);
  return i >= 0 && i + 1 < process.argv.length ? process.argv[i + 1] : dflt;
}
const PORT = parseInt(argVal("--port", process.env.PIGUI_AGENT_PORT || "8765"), 10);
const BIND = argVal("--bind", process.env.PIGUI_AGENT_BIND || "127.0.0.1");
const TOKEN = argVal("--token", process.env.PIGUI_AGENT_TOKEN || "");
const LOG_FILE = process.env.PIGUI_AGENT_LOG || "";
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
});
