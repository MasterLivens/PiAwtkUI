#!/usr/bin/env node
// piGui 会话 Hub 与远程代理：基于标准 WebSocket（RFC6455）+ 应用层加密（PIGUI2 HMAC + AES-256-GCM），
// 统一服务桌面本机、远端桌面与手机/WASM 多端实时会话同步。
//
// 用法：
//   node tools/pigui-agent.js --port 8765 --token <token> [--bind 127.0.0.1]
//
// 传输安全：HTTP Upgrade 升级到 WebSocket 后，先通过 WS text 帧完成基于 token 的 HMAC 双向握手
// （token 本身不在网络上传输），随后所有业务 JSONL 均通过 WS binary 帧承载 AES-256-GCM 加密帧
// （每方向独立密钥 + 递增 nonce）。不再接受旧原始 TCP 明文协议。
//
// 加密握手后的应用协议（每条一个 JSON 对象 + \n，均在密文帧内）：
//   - ping / list_sessions / list_dirs / mkdir / delete_session / undelete_session
//       -> {"type":"__agent_response","action":...,"ok":...}
//   - subscribe -> 按规范化 sessionPath 复用或启动唯一 pi --mode rpc 进程，
//       返回 {"type":"__hub","op":"hello",...} 后进入事件流（event 广播 / input 串行 / reply 单播）
//
// 默认只监听 127.0.0.1；桌面本机 Hub / 界面启动本机服务时可绑定 0.0.0.0，靠 token 鉴权和加密通道保护。
// 环境变量：
//   PIGUI_AGENT_TOKEN       未给 --token 时用
//   PI_CODING_AGENT_SESSION_DIR  会话目录（与 piGui/pi 一致）
//   PIGUI_PI_CMD            覆盖启动 pi 的命令（测试时用假 pi）
//   PIGUI_AGENT_LOG         记录 subscribe/hub 日志
//   PIGUI_AGENT_IDLE_MS     无订阅者后回收 pi 进程的空闲超时（默认 300000ms）
const http = require("http");
const net = require("net");
const fs = require("fs");
const os = require("os");
const path = require("path");
const dgram = require("dgram");
const crypto = require("crypto");
const { StringDecoder } = require("string_decoder");
const { spawn, spawnSync } = require("child_process");

function argVal(name, dflt) {
  const i = process.argv.indexOf(name);
  return i >= 0 && i + 1 < process.argv.length ? process.argv[i + 1] : dflt;
}
const PORT = parseInt(argVal("--port", process.env.PIGUI_AGENT_PORT || "8765"), 10);
const BIND = argVal("--bind", process.env.PIGUI_AGENT_BIND || "127.0.0.1");
const TOKEN = argVal("--token", process.env.PIGUI_AGENT_TOKEN || "");
if (!TOKEN || !String(TOKEN).trim()) {
  console.error(
    "pigui-agent: --token / PIGUI_AGENT_TOKEN is required (connections must authenticate and encrypt)"
  );
  process.exit(1);
}
const LOG_FILE = process.env.PIGUI_AGENT_LOG || "";
const TRASH_DIR = argVal("--trash-dir", process.env.PIGUI_AGENT_TRASH_DIR || "");
const MDNS_ENABLED = process.env.PIGUI_AGENT_MDNS !== "0" && !process.argv.includes("--no-mdns");
const RELAY_ENABLED = process.env.PIGUI_AGENT_NO_RELAY !== "1" && !process.argv.includes("--no-relay");
const RELAY_LIST_TIMEOUT_MS =
  parseInt(process.env.PIGUI_RELAY_TIMEOUT_MS || "2500", 10) || 2500;
const MDNS_PORT = parseInt(argVal("--mdns-port", process.env.PIGUI_MDNS_PORT || "5353"), 10) || 5353;
const MDNS_GROUP = "224.0.0.251";
const MDNS_SERVICE = "_pigui-agent._tcp.local";
const MAX_SESSIONS_PER_PROJECT = 40;
const HEAD_BYTES = 96 * 1024;
const TAIL_BYTES = 64 * 1024;

function logLine(s) {
  if (!LOG_FILE) {
    try {
      process.stderr.write(`[hub] ${s}\n`);
    } catch (e) {
      /* ignore */
    }
    return;
  }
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
  if (TRASH_DIR && String(TRASH_DIR).trim()) return path.resolve(expandHome(String(TRASH_DIR).trim()));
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

async function moveFileWithRetry(src, dst) {
  let lastErr = null;
  for (let attempt = 0; attempt < 4; attempt++) {
    try {
      moveFileSync(src, dst);
      return;
    } catch (e) {
      lastErr = e;
      const code = e && e.code;
      if ((code === "EPERM" || code === "EBUSY" || code === "EACCES") && attempt < 3) {
        await new Promise((r) => setTimeout(r, 50 * (attempt + 1)));
        continue;
      }
      throw e;
    }
  }
  throw lastErr;
}

async function deleteSessionAsync(reqPath) {
  if (!reqPath) return { ok: false, error: "session path is empty" };
  const root = sessionsRoot();
  const target = path.resolve(expandHome(String(reqPath)));
  if (!target.toLowerCase().endsWith(".jsonl")) {
    return { ok: false, error: "not a session file" };
  }
  const check = checkExistingInside(root, target);
  if (!check.ok) return check;
  const realTarget = check.real;
  /* 若该会话正有共享 Hub 进程运行，必须先停止并等待子进程退出再移走文件，
   * 避免 Windows 文件占用或 pi 退出前写回导致残缺文件复活。 */
  const stopRes = await hubStopForPathAsync(
    target !== realTarget ? [realTarget, target] : [realTarget],
    4000
  );
  if (!stopRes.ok) {
    return { ok: false, error: stopRes.error || "failed to stop active session process" };
  }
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
    await moveFileWithRetry(realTarget, dst);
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
  const info = { id: null, cwd: null, title: null, customName: null, hasHeader: false, agentKind: null };
  let fd = -1;
  try {
    fd = fs.openSync(filePath, "r");
    const st = fs.fstatSync(fd);
    const headLen = Math.min(st.size, HEAD_BYTES);
    const head = Buffer.alloc(headLen);
    fs.readSync(fd, head, 0, headLen, 0);
    let gotHeader = false;
    let gotTitle = false;
    for (const line of head.toString("utf8").split("\n")) {
      if (!line.startsWith("{")) continue;
      let rec;
      try {
        rec = JSON.parse(line);
      } catch (e) {
        continue;
      }
      if (!gotHeader && rec.type === "session") {
        if (typeof rec.id === "string") info.id = rec.id;
        if (typeof rec.cwd === "string") info.cwd = rec.cwd;
        if (typeof rec.agentKind === "string" && rec.agentKind) info.agentKind = rec.agentKind;
        gotHeader = true;
        info.hasHeader = true;
      } else if (!gotTitle && rec.type === "message") {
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
          gotTitle = true;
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
    let siblingCwd = "";
    const parsedEntries = [];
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
      if (parsed.cwd && !siblingCwd) siblingCwd = parsed.cwd;
      parsedEntries.push({ full, mtime: Math.floor(st.mtimeMs), parsed });
    }
    for (const item of parsedEntries) {
      const dir = item.parsed.cwd || siblingCwd || projDir;
      const key = normKey(dir).toLowerCase();
      let proj = projectsByDir.get(key);
      if (!proj) {
        proj = { dir, name: path.basename(normKey(dir)) || dir, mtime_ms: 0, sessions: [] };
        projectsByDir.set(key, proj);
      }
      if (item.mtime > proj.mtime_ms) proj.mtime_ms = item.mtime;
      proj.sessions.push({
        path: item.full,
        id: item.parsed.id || "",
        cwd: dir,
        title: item.parsed.title || "",
        mtime_ms: item.mtime,
        damaged: !item.parsed.hasHeader,
        agent_kind: item.parsed.agentKind || "pi",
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

function buildPiSpawnArgs(cwd, sessionPath, hub) {
  const extra = ["--mode", "rpc"];
  if (sessionPath) extra.push("--session", sessionPath);
  if (hub && hub.model) extra.push("--model", String(hub.model));
  if (hub && hub.thinkingLevel) extra.push("--thinking", String(hub.thinkingLevel));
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

/* ==================== Runner 能力探测（多 Agent 后端） ==================== */

const KNOWN_RUNNER_KINDS = ["pi", "codex", "antigravity", "hermes"];
const RUNNER_ENV_CMDS = {
  pi: "PIGUI_PI_CMD",
  codex: "PIGUI_CODEX_CMD",
  antigravity: "PIGUI_AGY_CMD",
  hermes: "PIGUI_HERMES_CMD",
};
const RUNNER_BIN_NAMES = {
  pi: "pi",
  codex: "codex",
  antigravity: "agy",
  hermes: "hermes",
};

function isExecutableFile(p) {
  try {
    return fs.statSync(p).isFile();
  } catch (e) {
    return false;
  }
}

/* 在 PATH 中查找可执行文件（Windows 下按 PATHEXT 依次尝试 .EXE/.CMD/.BAT/.COM）。 */
function which(cmdName) {
  if (!cmdName) return null;
  const dirs = (process.env.PATH || "").split(path.delimiter).filter(Boolean);
  const exts =
    process.platform === "win32"
      ? (process.env.PATHEXT || ".EXE;.CMD;.BAT;.COM").split(";").filter(Boolean)
      : [""];
  for (const dir of dirs) {
    for (const ext of exts) {
      const full = path.join(dir, cmdName + ext);
      if (isExecutableFile(full)) return full;
    }
  }
  return null;
}

/* 探测单个 Agent 后端的可用性（pi 走 launcher/命令，其余走 PATH 或环境变量覆盖）。 */
function probeRunner(kind) {
  const envCmd = RUNNER_ENV_CMDS[kind] && process.env[RUNNER_ENV_CMDS[kind]];
  if (envCmd && String(envCmd).trim()) {
    const parts = splitCommandLine(String(envCmd).trim());
    return {
      kind,
      available: true,
      cmd: parts.length > 0 ? parts[0] : String(envCmd).trim(),
      modes: ["review", "edit"],
    };
  }
  if (kind === "pi") {
    const home = os.homedir();
    const launcher = path.join(home, ".pi", "agent", "bin", "pi-launcher.js");
    if (fs.existsSync(launcher)) return { kind, available: true, modes: ["review", "edit"] };
    if (which("pi") || which("pi.cmd")) return { kind, available: true, modes: ["review", "edit"] };
    return { kind, available: false, modes: ["review", "edit"] };
  }
  if (!KNOWN_RUNNER_KINDS.includes(kind)) return { kind, available: false, modes: [] };
  const bin = RUNNER_BIN_NAMES[kind] || kind;
  const found = which(bin) || which(bin + ".cmd");
  return {
    kind,
    available: !!found,
    cmd: found || bin,
    modes: ["review", "edit"],
  };
}

function probeRunners() {
  return KNOWN_RUNNER_KINDS.map(probeRunner);
}

/* 聚合本机当前在线 Runner 能力与活跃房间（供 ping / list_agents 返回）。 */
function localAgents() {
  const hubsList = [];
  for (const [k, hub] of hubs.entries()) {
    if (!hub) continue;
    hubsList.push({
      sessionPath: hub.sessionPath || "",
      agentKind: hub.agentKind || "pi",
      running: !!hub.running,
      seq: hub.seq || 0,
    });
  }
  return { runners: probeRunners(), hubs: hubsList };
}

/* ==================== 只读回源工作区（rt_ls / rt_read + workspaceId） ==================== */

const WORKSPACE_TTL_MS =
  parseInt(process.env.PIGUI_WORKSPACE_TTL_MS || String(60 * 60 * 1000), 10) || 60 * 60 * 1000;
const WORKSPACE_QUOTA_BYTES =
  parseInt(process.env.PIGUI_WORKSPACE_QUOTA || String(16 * 1024 * 1024), 10) || 16 * 1024 * 1024;
const WORKSPACE_MAX_COUNT = 200;
const RT_LS_DEFAULT_DEPTH = 1;
const RT_LS_MAX_DEPTH = 3;
const RT_LS_MAX_ENTRIES = 5000;
const RT_READ_DEFAULT_LIMIT = 400;
const RT_READ_MAX_LIMIT = 2000;
const RT_READ_DEFAULT_MAX_BYTES = 128 * 1024;
const RT_READ_MAX_BYTES = 256 * 1024;
const SENSITIVE_NAME_RE = /(^|\/)(\.env(\.|$)|id_rsa|id_ed25519|id_dsa|id_ecdsa|.*\.pem$|.*\.key$|.*\.p12$|.*\.pfx$)/i;
const ALLOWED_TEXT_EXTS = new Set([
  ".c", ".h", ".cc", ".cpp", ".hpp", ".cxx", ".hxx", ".m", ".mm", ".js", ".mjs", ".cjs", ".ts",
  ".tsx", ".jsx", ".py", ".rb", ".go", ".rs", ".java", ".kt", ".swift", ".cs", ".php", ".sh",
  ".bat", ".ps1", ".md", ".txt", ".json", ".yaml", ".yml", ".toml", ".ini", ".cfg", ".xml",
  ".html", ".css", ".scss", ".less", ".vue", ".sql", ".cmake", ".mk", ".gradle", ".dockerfile",
  ".gitignore", ".gitattributes", ".env", ".npmrc", ".editorconfig", ".eslintrc", ".prettierrc",
  ".babelrc", ".browserslistrc", ".dockerignore", "makefile", "dockerfile", "cmakelists.txt", ".rc", ".in",
]);

const workspaces = new Map(); /* workspaceId -> { root, repoRoot, commit, treeDigest, mode, sessionPath, createdAt, quotaLeft, fileSet } */

function gitCmd(cwd, args, timeoutMs) {
  try {
    return spawnSync("git", args, {
      cwd,
      encoding: "utf8",
      maxBuffer: 64 * 1024 * 1024,
      windowsHide: true,
      timeout: timeoutMs || 10000,
    });
  } catch (e) {
    return null;
  }
}

/* 源仓库快照：HEAD commit + 未提交改动摘要（treeDigest，对文件级改动敏感）。 */
function gitSnapshot(cwd) {
  const snap = { isRepo: false, commit: "", treeDigest: "", dirty: false };
  const head = gitCmd(cwd, ["rev-parse", "HEAD"], 5000);
  if (!head || head.status !== 0 || !head.stdout || !String(head.stdout).trim()) return snap;
  snap.isRepo = true;
  snap.commit = String(head.stdout).trim();
  const h = crypto.createHash("sha256");
  h.update("commit=" + snap.commit + "\n");
  const st = gitCmd(cwd, ["status", "--porcelain=v1"], 10000);
  const raw = (st && st.stdout) ? String(st.stdout) : "";
  if (raw.trim()) snap.dirty = true;
  h.update(raw);
  for (const line of raw.split("\n")) {
    const p = line.slice(3).trim().split(" -> ").pop().trim();
    if (!p) continue;
    try {
      const fp = path.join(cwd, p);
      const s = fs.statSync(fp);
      if (s.isFile() && s.size <= 8 * 1024 * 1024) {
        const buf = fs.readFileSync(fp);
        const ch = crypto.createHash("sha256").update(buf).digest("hex");
        h.update(p + ":file:" + s.size + ":" + ch + "\n");
      } else {
        h.update(p + ":meta:" + s.size + ":" + Math.floor(s.mtimeMs) + "\n");
      }
    } catch (e) {
      h.update(p + ":gone\n");
    }
  }
  snap.treeDigest = h.digest("hex");
  return snap;
}

/* FR7.1：远端 mode=review 派发时必须确认能访问与编写方相同 commit 的仓库。
 * - 无 workspace：纯本地评审，无跨机一致性要求；
 * - repoAccess=rt：走只读回源，无需本地同 commit checkout；
 * - repoAccess=local：本地必须同 commit（且 treeDigest 一致），否则失败；
 * - repoAccess=auto：优先本地同 commit，否则回源。 */
function verifyReviewRepo(cwd, workspace, repoAccess) {
  const wa = workspace && typeof workspace === "object" ? workspace : null;
  if (!wa) return { ok: true };
  const access = repoAccess === "local" || repoAccess === "rt" ? repoAccess : "auto";
  if (access === "rt") return { ok: true, useRt: true };
  if (!wa.commit) {
    return access === "local" ? { ok: false, code: "REPO_NOT_AVAILABLE" } : { ok: true, useRt: true };
  }
  const snap = gitSnapshot(cwd);
  if (!snap.isRepo) {
    return access === "local"
      ? { ok: false, code: "REPO_NOT_AVAILABLE" }
      : { ok: true, useRt: true };
  }
  const commitMismatch = snap.commit !== wa.commit;
  const treeMismatch = wa.treeDigest && snap.treeDigest !== wa.treeDigest;
  if (commitMismatch || treeMismatch) {
    return access === "local"
      ? { ok: false, code: "COMMIT_MISMATCH" }
      : { ok: true, useRt: true };
  }
  return { ok: true };
}

/* 签发 workspaceId：绑定 源仓库路径 + commit + treeDigest + 访问范围 + 会话，只读句柄不可伪造。 */
function createWorkspace(req) {
  const rawCwd = String(req.cwd || "").trim();
  if (!rawCwd || rawCwd.includes("\0")) return { ok: false, error: "invalid cwd" };
  const repoRoot = path.resolve(expandHome(rawCwd));
  let st;
  try {
    st = fs.statSync(repoRoot);
  } catch (e) {
    return { ok: false, error: "cwd not found" };
  }
  if (!st.isDirectory()) return { ok: false, error: "cwd is not a directory" };

  const snap = gitSnapshot(repoRoot);
  if (!snap.isRepo) return { ok: false, error: "not a git repository" };

  /* 访问范围：默认仓库根；scope 给子目录时必须在仓库内。 */
  let root = repoRoot;
  const rawScope = String(req.scope || "").trim();
  if (rawScope && rawScope !== "." && rawScope !== "/") {
    const s = path.resolve(repoRoot, rawScope);
    const rel = path.relative(repoRoot, s);
    if (rel === ".." || rel.startsWith(".." + path.sep) || path.isAbsolute(rel)) {
      return { ok: false, error: "scope escapes repository root" };
    }
    root = s;
  }

  const workspaceId = "ws_" + crypto.randomBytes(18).toString("hex");
  const rtToken = "rt_" + crypto.randomBytes(24).toString("hex");
  const ws = {
    workspaceId,
    rtToken,
    repoRoot,
    root,
    commit: snap.commit,
    treeDigest: snap.treeDigest,
    mode: req.mode === "review" ? "review" : "edit",
    sessionPath: typeof req.sessionPath === "string" ? req.sessionPath : "",
    createdAt: Date.now(),
    quotaLeft: WORKSPACE_QUOTA_BYTES,
    fileSet: null,
  };
  workspaces.set(workspaceId, ws);
  if (workspaces.size > WORKSPACE_MAX_COUNT) {
    let oldest = null;
    for (const [k, v] of workspaces.entries()) {
      if (!oldest || v.createdAt < oldest.createdAt) oldest = { k, v };
    }
    if (oldest) workspaces.delete(oldest.k);
  }
  logLine(`open_workspace id=${workspaceId} root=${root} commit=${snap.commit.slice(0, 8)}`);
  return {
    ok: true,
    workspace: {
      workspaceId,
      rtToken,
      commit: snap.commit,
      treeDigest: snap.treeDigest,
      root,
      scope: path.relative(repoRoot, root).split(path.sep).join("/") || ".",
    },
  };
}

/* 校验 workspaceId 并确认源仓库 commit/treeDigest 未变化（变化即失效）。 */
function resolveWorkspace(workspaceId) {
  const id = String(workspaceId || "").trim();
  if (!id) return { ok: false, code: "WORKSPACE_NOT_FOUND" };
  const ws = workspaces.get(id);
  if (!ws) return { ok: false, code: "WORKSPACE_NOT_FOUND" };
  if (Date.now() - ws.createdAt > WORKSPACE_TTL_MS) {
    workspaces.delete(id);
    return { ok: false, code: "WORKSPACE_EXPIRED" };
  }
  if (ws.mode !== "review") return { ok: false, code: "READONLY_MODE_ONLY" };
  const snap = gitSnapshot(ws.repoRoot);
  if (snap.commit !== ws.commit || snap.treeDigest !== ws.treeDigest) {
    workspaces.delete(id);
    return { ok: false, code: "COMMIT_MISMATCH" };
  }
  return { ok: true, ws };
}

/* ==================== 工作区外访问的用户授权（approvalId 单次有效 + 审计） ==================== */

const APPROVAL_TTL_MS =
  parseInt(process.env.PIGUI_APPROVAL_TTL_MS || String(5 * 60 * 1000), 10) || 5 * 60 * 1000;
const pendingApprovals = new Map(); /* approvalId -> { workspaceId, op, absPath, relPath, sessionPath, reason, createdAt, expiresAt, granted, used, decision } */

function auditLogLine(s) {
  const auditFile = process.env.PIGUI_AGENT_AUDIT_LOG || LOG_FILE;
  const line = "[" + new Date().toISOString() + "] " + s;
  if (auditFile) {
    try {
      fs.appendFileSync(auditFile, line + "\n");
      return;
    } catch (e) {
      /* ignore */
    }
  }
  logLine("audit " + s);
}

/* 向所有在线订阅者（各房间）广播授权询问，供源主机 piGui 展示授权卡片。 */
function broadcastApprovalRequest(approval) {
  const packet = { type: "__hub", op: "approval_request", approval };
  for (const hub of hubs.values()) {
    if (!hub) continue;
    for (const sub of hub.subscribers) {
      if (sub.ready && !sub.conn.closed) sub.conn.sendJson(packet);
    }
    for (const sub of hub.pendingSubscribers) {
      if (!sub.conn.closed) sub.conn.sendJson(packet);
    }
  }
}

function requestApproval(ws, op, absPath, relPath, reason) {
  /* 清出已过期/已用条目，避免长期运行内存增长 */
  {
    const now0 = Date.now();
    for (const [k, v] of pendingApprovals.entries()) {
      if (v.used || now0 > v.expiresAt) pendingApprovals.delete(k);
    }
  }
  const approvalId = "ap_" + crypto.randomBytes(8).toString("hex");
  const now = Date.now();
  const lexical = path.resolve(absPath);
  const resolved = realpathOrNull(lexical) || lexical;
  const approval = {
    approvalId,
    workspaceId: ws.workspaceId,
    op,
    absPath: resolved,
    requestedPath: resolved,
    relPath: relPath || "",
    sessionPath: ws.sessionPath || "",
    reason: reason || "",
    createdAt: now,
    expiresAt: now + APPROVAL_TTL_MS,
    granted: false,
    used: false,
    decision: "",
  };
  pendingApprovals.set(approvalId, approval);
  auditLogLine("approval_request " + approvalId + " " + op + " " + approval.absPath + " reason=" + reason);
  broadcastApprovalRequest(approval);
  return {
    ok: false,
    code: "NEED_USER_APPROVAL",
    approvalId,
    requestedPath: approval.absPath,
    expiresAt: approval.expiresAt,
  };
}

/* 校验并消费一次性授权：绑定 workspaceId + 操作 + 绝对路径（realpath），过期/未授权/已用/不匹配均拒绝。 */
function consumeApproval(approvalId, ws, op, absPath) {
  const id = String(approvalId || "").trim();
  if (!id) return { ok: false, code: "APPROVAL_DENIED" };
  const a = pendingApprovals.get(id);
  if (!a) return { ok: false, code: "APPROVAL_DENIED" };
  if (Date.now() > a.expiresAt) {
    pendingApprovals.delete(id);
    return { ok: false, code: "APPROVAL_EXPIRED" };
  }
  if (a.used) return { ok: false, code: "APPROVAL_EXPIRED" };
  if (!a.granted || a.decision !== "allow") return { ok: false, code: "APPROVAL_DENIED" };
  if (a.workspaceId !== ws.workspaceId || a.op !== op) return { ok: false, code: "APPROVAL_DENIED" };
  const lexical = path.resolve(absPath);
  const candidate = realpathOrNull(lexical) || lexical;
  const cmp = (x, y) =>
    process.platform === "win32" ? x.toLowerCase() === y.toLowerCase() : x === y;
  if (!cmp(path.resolve(a.absPath), path.resolve(candidate))) return { ok: false, code: "APPROVAL_DENIED" };
  a.used = true;
  auditLogLine("approval_consume " + id + " " + op + " " + a.absPath);
  return { ok: true, absPath: a.absPath, relPath: a.relPath };
}

/* 仅拒绍路径分段中的 .git 目录/文件（避免误杀 .github / foo.gitignore）。 */
function hasGitSegment(p) {
  const parts = String(p || "").split(/[\\/]+/);
  for (const seg of parts) {
    const s = process.platform === "win32" ? seg.toLowerCase() : seg;
    if (s === ".git") return true;
  }
  return false;
}

/* 相对 ws.root 的路径解析 + 词法/realpath 双重校验，拒绝越界与 symlink 逃逸。 */
function workspaceSafePath(ws, relPath) {
  const raw = String(relPath || "").trim();
  if (!raw || raw.includes("\0")) return { ok: false, code: "NOT_FOUND" };
  if (path.isAbsolute(raw)) return { ok: false, code: "OUT_OF_WORKSPACE" };
  if (hasGitSegment(raw)) return { ok: false, code: "OUT_OF_WORKSPACE" };
  const rootResolved = path.resolve(ws.root);
  const target = path.resolve(rootResolved, raw);
  const rel = path.relative(rootResolved, target);
  if (rel === ".." || rel.startsWith(".." + path.sep) || path.isAbsolute(rel)) {
    return { ok: false, code: "OUT_OF_WORKSPACE" };
  }
  if (fs.existsSync(target)) {
    const targetReal = realpathOrNull(target);
    const rootReal = realpathOrNull(rootResolved);
    if (!targetReal || !rootReal) return { ok: false, code: "NOT_FOUND" };
    const rrel = path.relative(rootReal, targetReal);
    if (rrel === ".." || rrel.startsWith(".." + path.sep) || path.isAbsolute(rrel)) {
      return { ok: false, code: "OUT_OF_WORKSPACE" };
    }
  } else {
    const parentCheck = checkDestinationInside(rootResolved, target);
    if (!parentCheck.ok) return { ok: false, code: "OUT_OF_WORKSPACE" };
  }
  return { ok: true, target, relPath: rel.split(path.sep).join("/") };
}

/* 受控文件集：git 跟踪文件 + 未跟踪文件，裁剪到 ws.root 内（相对 ws.root 的 POSIX 路径）。 */
function workspaceFileSet(ws) {
  if (ws.fileSet) return ws.fileSet;
  const set = new Set();
  const prefix = (() => {
    const r = path.relative(ws.repoRoot, ws.root).split(path.sep).join("/");
    return r && r !== "." ? r.replace(/\/+$/, "") + "/" : "";
  })();
  const tracked = gitCmd(ws.repoRoot, ["ls-files", "--"], 10000);
  const untracked = gitCmd(ws.repoRoot, ["ls-files", "--others", "--exclude-standard", "--"], 10000);
  const all = ((tracked && tracked.stdout) || "") + "\n" + ((untracked && untracked.stdout) || "");
  for (const line of all.split("\n")) {
    const rel = line.trim().replace(/\\/g, "/");
    if (!rel) continue;
    if (prefix && !rel.startsWith(prefix)) continue;
    const within = prefix ? rel.slice(prefix.length) : rel;
    if (!within || within === "." || within.includes("..")) continue;
    set.add(within);
  }
  ws.fileSet = set;
  return set;
}

function isSensitivePath(p) {
  return SENSITIVE_NAME_RE.test(String(p || ""));
}

function isTextFilePath(p) {
  const base = path.basename(String(p || "")).toLowerCase();
  const ext = path.extname(base).toLowerCase();
  if (ext && ALLOWED_TEXT_EXTS.has(ext)) return true;
  return ALLOWED_TEXT_EXTS.has(base);
}

function rtLs(ws, req) {
  let absDir;
  let relPath;
  let approved = false;
  if (req.approvalId) {
    const cand = path.resolve(ws.root, req.path || ".");
    const ap = consumeApproval(req.approvalId, ws, "rt_ls", cand);
    if (!ap.ok) return { ok: false, code: ap.code };
    absDir = ap.absPath;
    relPath = ap.relPath || String(req.path || "");
    approved = true;
  } else {
    const sp = workspaceSafePath(ws, req.path || ".");
    if (!sp.ok) {
      if (sp.code === "OUT_OF_WORKSPACE") {
        if (hasGitSegment(req.path)) return { ok: false, code: "OUT_OF_WORKSPACE" };
        return requestApproval(ws, "rt_ls", path.resolve(ws.root, String(req.path || "")), String(req.path || ""), "out-of-workspace ls");
      }
      return { ok: false, code: sp.code };
    }
    relPath = sp.relPath;
    if (isSensitivePath(relPath)) {
      return requestApproval(ws, "rt_ls", sp.target, relPath, "sensitive path");
    }
    absDir = sp.target;
  }
  let depth = Number.isFinite(Number(req.depth)) ? Math.floor(Number(req.depth)) : RT_LS_DEFAULT_DEPTH;
  if (depth < 1) depth = 1;
  if (depth > RT_LS_MAX_DEPTH) depth = RT_LS_MAX_DEPTH;
  const maxEntries = Math.min(RT_LS_MAX_ENTRIES, Number.isFinite(Number(req.maxEntries)) ? Math.floor(Number(req.maxEntries)) : RT_LS_MAX_ENTRIES);

  const rootReal = realpathOrNull(path.resolve(ws.root)) || path.resolve(ws.root);
  const absReal = realpathOrNull(absDir) || absDir;
  const inside = absReal === rootReal || isSubpath(rootReal, absReal);
  if (inside && !approved) {
    const fileSet = workspaceFileSet(ws);
    const base = relPath;
    const prefix = base && base !== "." ? base.replace(/\/+$/, "") + "/" : "";
    const dirs = new Set();
    const entries = [];
    for (const f of fileSet) {
      if (prefix && !f.startsWith(prefix)) continue;
      const rel = prefix ? f.slice(prefix.length) : f;
      if (!rel) continue;
      const parts = rel.split("/");
      if (parts.length > depth) {
        dirs.add(parts[0]);
        continue;
      }
      const full = path.join(ws.root, f.split("/").join(path.sep));
      let size;
      try {
        size = fs.statSync(full).size;
      } catch (e) {
        size = 0;
      }
      entries.push({ path: f, type: "file", size });
      for (let i = 1; i < parts.length; i++) dirs.add(parts.slice(0, i).join("/"));
      if (entries.length >= maxEntries) break;
    }
    const dirEntries = Array.from(dirs).sort().map((d) => ({ path: d, type: "dir" }));
    const merged = dirEntries.concat(entries).sort((a, b) => a.path.localeCompare(b.path));
    const truncated = entries.length >= maxEntries;
    return { ok: true, workspaceId: ws.workspaceId, commit: ws.commit, entries: merged.slice(0, maxEntries), truncated };
  }

  /* 已授权的工作区外/敏感目录：按文件系统列举（仍拒绝 .git）。 */
  let st;
  try {
    st = fs.statSync(absDir);
  } catch (e) {
    return { ok: false, code: "NOT_FOUND" };
  }
  if (!st.isDirectory()) {
    return {
      ok: true,
      workspaceId: ws.workspaceId,
      commit: ws.commit,
      entries: [{ path: path.basename(absDir), type: "file", size: st.size }],
      truncated: false,
    };
  }
  const entries = [];
  let truncated = false;
  const walk = (dir, relBase, d) => {
    if (entries.length >= maxEntries) {
      truncated = true;
      return;
    }
    let ents;
    try {
      ents = fs.readdirSync(dir, { withFileTypes: true });
    } catch (e) {
      return;
    }
    for (const ent of ents) {
      if (entries.length >= maxEntries) {
        truncated = true;
        break;
      }
      if (ent.name === ".git") continue;
      const childRel = relBase ? relBase + "/" + ent.name : ent.name;
      const full = path.join(dir, ent.name);
      if (ent.isDirectory()) {
        entries.push({ path: childRel, type: "dir" });
        if (d < depth) walk(full, childRel, d + 1);
      } else if (ent.isFile()) {
        let size = 0;
        try {
          size = fs.statSync(full).size;
        } catch (e) {
          /* ignore */
        }
        entries.push({ path: childRel, type: "file", size });
      }
    }
  };
  walk(absDir, "", 1);
  entries.sort((a, b) => a.path.localeCompare(b.path));
  return { ok: true, workspaceId: ws.workspaceId, commit: ws.commit, entries, truncated };
}

function rtRead(ws, req) {
  let absPath;
  let relPath;
  if (req.approvalId) {
    /* 带授权重试：读取已批准的文件（可能是工作区外或敏感文件）。 */
    const target = path.resolve(ws.root, req.path || ".");
    const ap = consumeApproval(req.approvalId, ws, "rt_read", target);
    if (!ap.ok) return { ok: false, code: ap.code };
    absPath = ap.absPath;
    relPath = ap.relPath || String(req.path || "");
  } else {
    const sp = workspaceSafePath(ws, req.path || ".");
    if (!sp.ok) {
      if (sp.code === "OUT_OF_WORKSPACE") {
        /* .git 内部永远拒绝，不进入授权流程；其余越界/逃逸走用户授权（报 realpath）。 */
        if (hasGitSegment(req.path)) return { ok: false, code: "OUT_OF_WORKSPACE" };
        {
          const lexical = path.resolve(ws.root, String(req.path || ""));
          const real = realpathOrNull(lexical) || lexical;
          return requestApproval(ws, "rt_read", real, String(req.path || ""), "out-of-workspace path");
        }
      }
      return { ok: false, code: sp.code };
    }
    relPath = sp.relPath;
    if (isSensitivePath(relPath)) {
      return requestApproval(ws, "rt_read", sp.target, relPath, "sensitive file");
    }
    const fileSet = workspaceFileSet(ws);
    if (!fileSet.has(relPath)) return { ok: false, code: "OUT_OF_WORKSPACE" };
    absPath = sp.target;
  }

  if (!isTextFilePath(absPath)) return { ok: false, code: "NOT_TEXT" };
  let st;
  try {
    st = fs.statSync(absPath);
  } catch (e) {
    return { ok: false, code: "NOT_FOUND" };
  }
  if (!st.isFile()) return { ok: false, code: "NOT_FOUND" };
  const maxBytes = Math.min(RT_READ_MAX_BYTES, Number.isFinite(Number(req.maxBytes)) ? Math.floor(Number(req.maxBytes)) : RT_READ_DEFAULT_MAX_BYTES);
  if (st.size > maxBytes) return { ok: false, code: "TOO_LARGE" };
  let offset = Number.isFinite(Number(req.offset)) ? Math.floor(Number(req.offset)) : 1;
  if (offset < 1) offset = 1;
  let limit = Number.isFinite(Number(req.limit)) ? Math.floor(Number(req.limit)) : RT_READ_DEFAULT_LIMIT;
  if (limit < 1) limit = 1;
  if (limit > RT_READ_MAX_LIMIT) limit = RT_READ_MAX_LIMIT;

  let content = "";
  try {
    content = fs.readFileSync(absPath, "utf8");
  } catch (e) {
    return { ok: false, code: "NOT_TEXT" };
  }
  if (ws.quotaLeft < st.size) return { ok: false, code: "QUOTA_EXCEEDED" };
  ws.quotaLeft -= st.size;
  const lines = content.split("\n");
  let totalLines = lines.length;
  if (totalLines > 0 && lines[totalLines - 1] === "") totalLines -= 1;
  const end = Math.min(totalLines, offset - 1 + limit);
  const sliced = lines.slice(offset - 1, end).join("\n");
  return {
    ok: true,
    workspaceId: ws.workspaceId,
    commit: ws.commit,
    path: relPath,
    content: sliced,
    offset,
    lines: end - (offset - 1),
    totalLines,
    truncated: end < totalLines,
  };
}

const SECURE_MASTER_LABEL = "piGui-agent-v2";
const SECURE_MAX_FRAME = 16 * 1024 * 1024;
const SECURE_CHUNK_SIZE = 4 * 1024 * 1024;
const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
const WS_MAX_FRAME = SECURE_MAX_FRAME + 4096;
const HUB_RING_MAX_ITEMS = parseInt(process.env.PIGUI_HUB_RING_MAX || "5000", 10) || 5000;
const HUB_RING_MAX_BYTES =
  parseInt(process.env.PIGUI_HUB_RING_BYTES || String(32 * 1024 * 1024), 10) || 32 * 1024 * 1024;
const HUB_IDLE_MS = (() => {
  const v = parseInt(process.env.PIGUI_AGENT_IDLE_MS || String(5 * 60 * 1000), 10);
  return Number.isFinite(v) && v >= 0 ? v : 5 * 60 * 1000;
})();
const HUB_MAX_STDOUT_LINE = 128 * 1024 * 1024;
const UI_NONCE =
  process.env.PIGUI_UI_NONCE && process.env.PIGUI_UI_NONCE.trim()
    ? process.env.PIGUI_UI_NONCE.trim()
    : crypto.randomBytes(16).toString("hex");

function uiNoncePath() {
  if (process.env.PIGUI_UI_NONCE_FILE && String(process.env.PIGUI_UI_NONCE_FILE).trim()) {
    return path.resolve(String(process.env.PIGUI_UI_NONCE_FILE).trim());
  }
  const fileName = "agent-ui-nonce-" + PORT;
  if (process.platform === "win32") {
    const base = process.env.LOCALAPPDATA || path.join(os.homedir(), "AppData", "Local");
    return path.join(base, "piGui", fileName);
  }
  if (process.platform === "darwin") {
    return path.join(os.homedir(), "Library", "Application Support", "piGui", fileName);
  }
  const xdg = process.env.XDG_DATA_HOME || path.join(os.homedir(), ".local", "share");
  return path.join(xdg, "piGui", fileName);
}

function writeUiNonceFile() {
  if (process.env.PIGUI_UI_NONCE) return;
  try {
    const p = uiNoncePath();
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.writeFileSync(p, UI_NONCE, { encoding: "utf8", mode: 0o600 });
  } catch (e) {
    /* ignore */
  }
}

const MAX_DISPATCH_DEPTH = (() => {
  const v = parseInt(process.env.PIGUI_MAX_DISPATCH_DEPTH || "1", 10);
  return Number.isFinite(v) && v >= 0 ? v : 1;
})();

/* FR4：深度守卫与 reviewer 只读/回源提示注入（拼接到给子 Agent 的实际 prompt 前缀）。 */
function decoratePrompt(hub, promptText) {
  const parts = [];
  const depth =
    hub.origin && Number.isFinite(Number(hub.origin.depth)) ? Number(hub.origin.depth) : 0;
  if (depth >= MAX_DISPATCH_DEPTH) {
    parts.push(
      "[委派约束] 你是被委派的执行/评审节点，请直接完成本轮任务并返回结果，禁止再次调用 dispatch_task 委派其他 Agent。"
    );
  }
  if (hub.mode === "review") {
    parts.push("[只读评审] 本轮为只读评审模式，禁止修改工作区文件；请输出结构化评审结论。");
  }
  if (hub.workspace && hub.workspace.workspaceId) {
    parts.push(
      "[只读回源] 只读回源文件位于源主机，必须通过 rt_ls / rt_read 访问（workspaceId=" +
        hub.workspace.workspaceId +
        "）；不得凭 diff 文本臆测。"
    );
    if (hub.rt && hub.rt.workspaceId) {
      const helper = findRtHelperPath();
      if (helper) {
        parts.push(
          "[回源命令] 可用命令：node \"" + helper + "\" ls <相对路径> ；node \"" + helper + "\" read <相对路径> [offset] [limit]（环境变量已配置 workspace/token）。"
        );
      }
    }
  }
  if (parts.length === 0) return promptText;
  return parts.join("\n") + "\n\n" + promptText;
}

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

/* ==================== 最小 RFC6455 WebSocket 服务端 ==================== */

function wsEncodeFrame(opcode, payloadBuf) {
  const payload = Buffer.isBuffer(payloadBuf) ? payloadBuf : Buffer.from(payloadBuf || "");
  const len = payload.length;
  let hdr;
  if (len < 126) {
    hdr = Buffer.allocUnsafe(2);
    hdr[0] = 0x80 | (opcode & 0x0f);
    hdr[1] = len;
  } else if (len < 65536) {
    hdr = Buffer.allocUnsafe(4);
    hdr[0] = 0x80 | (opcode & 0x0f);
    hdr[1] = 126;
    hdr.writeUInt16BE(len, 2);
  } else {
    hdr = Buffer.allocUnsafe(10);
    hdr[0] = 0x80 | (opcode & 0x0f);
    hdr[1] = 127;
    hdr.writeBigUInt64BE(BigInt(len), 2);
  }
  return len > 0 ? Buffer.concat([hdr, payload]) : hdr;
}

function createWsConn(socket, head) {
  const ws = {
    socket,
    closed: false,
    closeSent: false,
    rawBuf: head && head.length > 0 ? Buffer.from(head) : Buffer.alloc(0),
    fragOpcode: 0,
    fragChunks: [],
    fragTotal: 0,
    onMessage: null,
    onClose: null,
  };

  function emitClose() {
    if (ws.closed) return;
    ws.closed = true;
    ws.rawBuf = Buffer.alloc(0);
    ws.fragChunks = [];
    if (ws.onClose) {
      const cb = ws.onClose;
      ws.onClose = null;
      try {
        cb();
      } catch (e) {
        /* ignore */
      }
    }
  }

  function destroy(reason) {
    if (reason) logLine("ws error " + reason);
    try {
      socket.destroy();
    } catch (e) {
      /* ignore */
    }
    emitClose();
  }

  function sendFrame(opcode, payload) {
    if (ws.closed || socket.destroyed) return false;
    try {
      socket.write(wsEncodeFrame(opcode, payload));
      return true;
    } catch (e) {
      destroy("write failed: " + (e && e.message ? e.message : String(e)));
      return false;
    }
  }

  function sendText(str) {
    return sendFrame(0x1, Buffer.from(String(str), "utf8"));
  }

  function sendBinary(buf) {
    return sendFrame(0x2, buf);
  }

  function close(code) {
    if (ws.closed) return;
    if (!ws.closeSent) {
      ws.closeSent = true;
      let body = Buffer.alloc(0);
      if (typeof code === "number" && code >= 1000 && code <= 4999) {
        body = Buffer.alloc(2);
        body.writeUInt16BE(code, 0);
      }
      try {
        if (!socket.destroyed) socket.write(wsEncodeFrame(0x8, body));
      } catch (e) {
        /* ignore */
      }
    }
    try {
      socket.end();
    } catch (e) {
      /* ignore */
    }
    emitClose();
  }

  function processFrames() {
    while (!ws.closed && ws.rawBuf.length >= 2) {
      const b0 = ws.rawBuf[0];
      const b1 = ws.rawBuf[1];
      const fin = (b0 & 0x80) !== 0;
      const rsv = b0 & 0x70;
      const opcode = b0 & 0x0f;
      const masked = (b1 & 0x80) !== 0;
      const len7 = b1 & 0x7f;

      if (rsv !== 0) {
        destroy("non-zero rsv bits");
        return;
      }
      if (!masked) {
        destroy("unmasked client frame");
        return;
      }

      let off = 2;
      let plen = len7;
      if (len7 === 126) {
        if (ws.rawBuf.length < 4) return;
        plen = ws.rawBuf.readUInt16BE(2);
        off = 4;
      } else if (len7 === 127) {
        if (ws.rawBuf.length < 10) return;
        const hi = ws.rawBuf.readUInt32BE(2);
        const lo = ws.rawBuf.readUInt32BE(6);
        if (hi > 0x001fffff) {
          destroy("frame length overflow");
          return;
        }
        plen = hi * 4294967296 + lo;
        off = 10;
      }

      if (plen > WS_MAX_FRAME) {
        destroy("frame too large: " + plen);
        return;
      }
      if (opcode >= 0x8 && (!fin || plen > 125)) {
        destroy("invalid control frame");
        return;
      }
      if (ws.rawBuf.length < off + 4 + plen) return;

      const mask0 = ws.rawBuf[off];
      const mask1 = ws.rawBuf[off + 1];
      const mask2 = ws.rawBuf[off + 2];
      const mask3 = ws.rawBuf[off + 3];
      const mask = [mask0, mask1, mask2, mask3];
      const payload = Buffer.allocUnsafe(plen);
      const pStart = off + 4;
      for (let i = 0; i < plen; i++) {
        payload[i] = ws.rawBuf[pStart + i] ^ mask[i & 3];
      }
      ws.rawBuf = ws.rawBuf.subarray(pStart + plen);

      if (opcode === 0x8) {
        close(1000);
        return;
      }
      if (opcode === 0x9) {
        sendFrame(0xA, payload);
        continue;
      }
      if (opcode === 0xA) {
        continue;
      }
      if (opcode === 0x1 || opcode === 0x2) {
        if (ws.fragOpcode !== 0) {
          destroy("unexpected data frame during fragmentation");
          return;
        }
        if (fin) {
          if (ws.onMessage) ws.onMessage(opcode, payload);
        } else {
          ws.fragOpcode = opcode;
          ws.fragChunks = [payload];
          ws.fragTotal = payload.length;
        }
        continue;
      }
      if (opcode === 0x0) {
        if (ws.fragOpcode === 0) {
          destroy("unexpected continuation frame");
          return;
        }
        ws.fragTotal += payload.length;
        if (ws.fragTotal > WS_MAX_FRAME) {
          destroy("fragmented message too large");
          return;
        }
        ws.fragChunks.push(payload);
        if (fin) {
          const full = Buffer.concat(ws.fragChunks, ws.fragTotal);
          const op = ws.fragOpcode;
          ws.fragOpcode = 0;
          ws.fragChunks = [];
          ws.fragTotal = 0;
          if (ws.onMessage) ws.onMessage(op, full);
        }
        continue;
      }
      destroy("unsupported opcode " + opcode);
      return;
    }
  }

  socket.on("data", (chunk) => {
    if (ws.closed) return;
    ws.rawBuf = ws.rawBuf.length > 0 ? Buffer.concat([ws.rawBuf, chunk]) : Buffer.from(chunk);
    processFrames();
  });
  socket.on("end", () => {
    try {
      socket.end();
    } catch (e) {
      /* ignore */
    }
    emitClose();
  });
  socket.on("error", (err) => destroy("socket error: " + (err && err.message ? err.message : String(err))));
  socket.on("close", () => emitClose());

  ws.sendText = sendText;
  ws.sendBinary = sendBinary;
  ws.close = close;
  ws.destroy = destroy;
  ws.start = () => {
    if (ws.rawBuf.length > 0) processFrames();
  };
  return ws;
}

/* ==================== WebSocket 之上的 PIGUI2 加密层 ====================
 * 握手阶段使用 WS text 帧（HMAC 证明双方持有同一 token，token 不经网络传输）；
 * 握手完成后所有业务 JSONL 均经 WS binary 帧承载 AES-256-GCM 加密帧。 */
function createSecureConn(ws, opts) {
  const state = {
    ws,
    established: false,
    closed: false,
    scopedWorkspaceId: null,
    sendKey: null,
    recvKey: null,
    sendSeq: 0,
    recvSeq: 0,
    onData: null,
    onReady: null,
    onClose: null,
  };
  let master = secureMasterKey();
  let phase = 0;
  let cnonce = "";
  let snonce = "";
  let handshakeTimer = setTimeout(() => fail("handshake timeout"), 15000);

  function notifyClose() {
    if (state.closed) return;
    state.closed = true;
    if (handshakeTimer) {
      clearTimeout(handshakeTimer);
      handshakeTimer = null;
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

  function fail(reason) {
    if (state.closed) return;
    logLine("secure error " + reason);
    notifyClose();
    ws.destroy();
  }

  function sendFrameChunk(chunk) {
    try {
      const clen = chunk.length + 16;
      const hdr = Buffer.alloc(4);
      hdr.writeUInt32BE(clen, 0);
      const nonce = secureNonce(state.sendSeq++);
      const cipher = crypto.createCipheriv("aes-256-gcm", state.sendKey, nonce, {
        authTagLength: 16,
      });
      cipher.setAAD(hdr);
      const ct = Buffer.concat([cipher.update(chunk), cipher.final()]);
      const tag = cipher.getAuthTag();
      return ws.sendBinary(Buffer.concat([hdr, ct, tag]));
    } catch (e) {
      fail("encrypt failed: " + (e && e.message ? e.message : String(e)));
      return false;
    }
  }

  function sendPlain(plainBuf) {
    if (state.closed || !state.established) return false;
    const data = Buffer.isBuffer(plainBuf) ? plainBuf : Buffer.from(String(plainBuf), "utf8");
    if (data.length <= SECURE_MAX_FRAME - 16) {
      return sendFrameChunk(data);
    }
    for (let off = 0; off < data.length; off += SECURE_CHUNK_SIZE) {
      const end = Math.min(off + SECURE_CHUNK_SIZE, data.length);
      if (!sendFrameChunk(data.subarray(off, end))) return false;
    }
    return true;
  }

  function sendJson(obj) {
    return sendPlain(JSON.stringify(obj) + "\n");
  }

  function end() {
    if (state.closed) return;
    ws.close(1000);
    notifyClose();
  }

  function handleEncryptedMessage(msg) {
    if (msg.length < 4) {
      fail("truncated encrypted frame");
      return;
    }
    const clen = msg.readUInt32BE(0);
    if (clen < 16 || clen > SECURE_MAX_FRAME || msg.length !== 4 + clen) {
      fail("invalid frame length");
      return;
    }
    const hdr = msg.subarray(0, 4);
    const body = msg.subarray(4, 4 + clen);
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

  function handleHandshakeMessage(msg) {
    if (msg.length > 1024) {
      fail("handshake too long");
      return;
    }
    const line = msg.toString("utf8").trim();
    if (phase === 0) {
      let helloNonce = null;
      const m = /^PIGUI2 ([0-9a-f]{32})$/.exec(line);
      if (m) {
        helloNonce = m[1];
      } else {
        const mrt = /^PIGUI2-RT (\S+) ([0-9a-f]{32})$/.exec(line);
        if (mrt && opts && typeof opts.resolveRtToken === "function") {
          const tok = opts.resolveRtToken(mrt[1]);
          if (!tok) {
            ws.sendText("PIGUI2-ERR unauthorized");
            ws.close(1008);
            fail("bad rt hello");
            return;
          }
          master = crypto
            .createHmac("sha256", SECURE_MASTER_LABEL)
            .update(String(tok), "utf8")
            .digest();
          state.scopedWorkspaceId = mrt[1];
          helloNonce = mrt[2];
        }
      }
      if (!helloNonce) {
        ws.sendText("PIGUI2-ERR protocol");
        ws.close(1008);
        fail("bad hello");
        return;
      }
      cnonce = helloNonce;
      snonce = crypto.randomBytes(16).toString("hex");
      const proof = secureHmacHex(master, "piGui-v2-server", cnonce, snonce);
      if (!ws.sendText("PIGUI2-OK " + snonce + " " + proof)) {
        fail("write hello failed");
        return;
      }
      phase = 1;
    } else if (phase === 1) {
      const m = /^PIGUI2-AUTH ([0-9a-f]{64})$/.exec(line);
      const expected = secureHmacHex(master, "piGui-v2-client", cnonce, snonce);
      if (!m || !timingSafeHexEqual(m[1], expected)) {
        ws.sendText("PIGUI2-ERR unauthorized");
        ws.close(1008);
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

  ws.onMessage = (opcode, payload) => {
    if (state.closed) return;
    if (!state.established) {
      if (opcode !== 0x1) {
        fail("binary frame before handshake");
        return;
      }
      handleHandshakeMessage(payload);
    } else {
      if (opcode !== 0x2) {
        fail("plaintext frame after handshake");
        return;
      }
      handleEncryptedMessage(payload);
    }
  };
  ws.onClose = () => notifyClose();

  state.send = sendPlain;
  state.sendJson = sendJson;
  state.end = end;
  state.fail = fail;
  return state;
}

/* ==================== Session Hub ==================== */

const hubs = new Map();
const delegateTokens = new Map(); /* delegateToken -> hub depth（Hub 侧强制维护调用链深度） */
let ephemeralSeq = 0;

function normalizeSessionKey(sessionPath) {
  const abs = path.resolve(expandHome(String(sessionPath)));
  const unified = abs.replace(/\\/g, "/");
  return process.platform === "win32" ? unified.toLowerCase() : unified;
}

function extractMessageText(content) {
  if (typeof content === "string") return content;
  if (Array.isArray(content)) {
    let out = "";
    for (const item of content) {
      if (item && item.type === "text" && typeof item.text === "string") {
        out += item.text;
      }
    }
    return out;
  }
  return "";
}

function hubTrackTurn(hub, eventObj, seq) {
  if (!eventObj || typeof eventObj !== "object") return;
  const t = eventObj.type;
  if (t === "agent_start") {
    hub.running = true;
  } else if (t === "agent_end") {
    hub.running = false;
  } else if (t === "agent_settled") {
    hub.running = false;
    hub.turnCount += 1;
    hub.lastTurnEndSeq = seq;
  }
}

function hubAttachCallerMeta(ev, origin) {
  if (!ev || typeof ev !== "object") return ev;
  if (ev.type !== "message_start" || !ev.message || ev.message.role !== "user") return ev;
  if (!origin) return ev;
  const caller = typeof origin.caller === "string" ? origin.caller : undefined;
  const clientKind = typeof origin.clientKind === "string" ? origin.clientKind : undefined;
  const depth = Number.isFinite(Number(origin.depth)) ? Number(origin.depth) : 0;
  if (!caller && !clientKind) return ev;
  const existing = ev.message.meta && typeof ev.message.meta === "object" ? ev.message.meta : {};
  ev.message.meta = Object.assign({}, existing, {
    caller: caller || existing.caller,
    clientKind: clientKind || existing.clientKind,
    depth,
  });
  const emeta = ev.meta && typeof ev.meta === "object" ? ev.meta : {};
  ev.meta = Object.assign({}, emeta, {
    caller: ev.message.meta.caller,
    clientKind: ev.message.meta.clientKind,
    depth,
  });
  return ev;
}

function hubEmitOnEvent(hub, eventObj, seq) {
  if (!hub) return;
  if (typeof hub.onEvent === "function") {
    try {
      hub.onEvent(eventObj, seq);
    } catch (e) {
      logLine("hub onEvent error: " + (e && e.message ? e.message : String(e)));
    }
  }
  if (Array.isArray(hub.onEvents)) {
    for (const fn of hub.onEvents.slice()) {
      if (typeof fn !== "function") continue;
      try {
        fn(eventObj, seq);
      } catch (e2) {
        logLine("hub onEvents error: " + (e2 && e2.message ? e2.message : String(e2)));
      }
    }
  }
}

function hubBroadcast(hub, eventObj) {
  const seq = ++hub.seq;
  hubTrackTurn(hub, eventObj, seq);
  hubEmitOnEvent(hub, eventObj, seq);
  let bytes = 0;
  try {
    bytes = JSON.stringify(eventObj).length;
  } catch (e) {
    bytes = 256;
  }
  hub.ring.push({ seq, event: eventObj, bytes });
  hub.ringBytes += bytes;
  while (
    hub.ring.length > HUB_RING_MAX_ITEMS ||
    (hub.ring.length > 1 && hub.ringBytes > HUB_RING_MAX_BYTES)
  ) {
    const dropped = hub.ring.shift();
    hub.ringBytes -= dropped.bytes;
  }
  hub.oldestSeq = hub.ring.length > 0 ? hub.ring[0].seq : hub.seq + 1;
  const packet = { type: "__hub", op: "event", seq, event: eventObj };
  for (const sub of hub.subscribers) {
    if (sub.ready && !sub.conn.closed) {
      sub.conn.sendJson(packet);
    }
  }
  return seq;
}

function hubScheduleIdle(hub) {
  if (hub.idleTimer) {
    clearTimeout(hub.idleTimer);
    hub.idleTimer = null;
  }
  if (hub.exited || hub.subscribers.size > 0 || hub.pendingSubscribers.length > 0 || hub.groupActive > 0) return;
  hub.idleTimer = setTimeout(() => {
    hub.idleTimer = null;
    if (hub.exited || hub.subscribers.size > 0 || hub.pendingSubscribers.length > 0 || hub.groupActive > 0) return;
    logLine(`hub idle recycle key=${hub.key}`);
    hub.exited = true;
    if (hubs.get(hub.key) === hub) hubs.delete(hub.key);
    if (hub.delegateToken) delegateTokens.delete(hub.delegateToken);
    if (hub.tempCwd) {
      try {
        fs.rmSync(hub.tempCwd, { recursive: true, force: true });
      } catch (e) {
        /* ignore */
      }
      hub.tempCwd = null;
    }
    if (typeof hub.runner === "object" && hub.runner && typeof hub.runner.cleanup === "function") {
      try { hub.runner.cleanup(); } catch (e) {
        /* ignore */
      }
    }
    try {
      if (hub.child && hub.child.stdin) hub.child.stdin.end();
    } catch (e) {
      /* ignore */
    }
    const killTimer = setTimeout(() => {
      try {
        if (hub.child && hub.child.exitCode === null && !hub.child.killed) hub.child.kill();
      } catch (e) {
        /* ignore */
      }
    }, 300);
    if (killTimer.unref) killTimer.unref();
  }, HUB_IDLE_MS);
  if (hub.idleTimer.unref) hub.idleTimer.unref();
}

function hubRemoveSubscriber(hub, sub) {
  if (!hub || !sub) return;
  hub.subscribers.delete(sub);
  const pidx = hub.pendingSubscribers.indexOf(sub);
  if (pidx >= 0) hub.pendingSubscribers.splice(pidx, 1);
  for (const [reqId, owner] of hub.reqOwner.entries()) {
    if (owner.sub === sub) hub.reqOwner.delete(reqId);
  }
  if (hub.subscribers.size === 0 && hub.pendingSubscribers.length === 0) {
    hubScheduleIdle(hub);
  }
}

function hubTotalSubscribers(hub) {
  if (!hub) return 0;
  return hub.subscribers.size + hub.pendingSubscribers.length;
}

function hubUnregister(hub) {
  if (!hub) return;
  if (hub.delegateToken) delegateTokens.delete(hub.delegateToken);
  for (const [k, v] of hubs.entries()) {
    if (v === hub) hubs.delete(k);
  }
}

function hubRebindSessionPath(hub, newPath) {
  if (!hub || typeof newPath !== "string") return false;
  const trimmed = newPath.trim();
  if (!trimmed) return false;
  const newKey = normalizeSessionKey(trimmed);
  const oldKey = hub.key;
  if (!hub.aliases) hub.aliases = new Set();
  if (newKey === oldKey) {
    hub.sessionPath = trimmed;
    hub.aliases.clear();
    hub.aliases.add(newKey);
    return true;
  }
  const existing = hubs.get(newKey);
  if (existing && existing !== hub && (!existing.exited || existing.stopping || existing.stuck)) {
    /* 目标 key 已有别的活跃/停机中 Hub：不覆盖对方注册表项、不污染当前 hub.sessionPath，
     * 仅在冲突分支把 newKey 记入 hub.aliases，确保后续 stop_session / delete_session 能一并停掉它。 */
    hub.aliases.add(newKey);
    logLine(`hub rebind skipped (conflict, alias recorded) ${oldKey} -> ${newKey}`);
    return false;
  }
  if (hubs.get(oldKey) === hub) hubs.delete(oldKey);
  hub.key = newKey;
  hub.sessionPath = trimmed;
  /* 成功迁移到新会话后清空旧 key 别名，避免后续删旧会话时误停已切到新会话的 Hub。 */
  hub.aliases.clear();
  hub.aliases.add(newKey);
  hubs.set(newKey, hub);
  logLine(`hub rebind ${oldKey} -> ${newKey}`);
  return true;
}

function hubFindBlockedForKey(key) {
  if (!key) return null;
  for (const [k, hub] of hubs.entries()) {
    if (!hub || (!hub.stopping && !hub.stuck)) continue;
    if (k === key) return hub;
    if (hub.sessionPath && normalizeSessionKey(hub.sessionPath) === key) return hub;
    if (hub.aliases && hub.aliases.has(key)) return hub;
  }
  return null;
}

function hubStopOneAsync(hub, timeoutMs) {
  if (!hub) return Promise.resolve({ ok: true, stopped: false });
  logLine(`hub stop for deleted session key=${hub.key}`);
  if (hub.idleTimer) {
    clearTimeout(hub.idleTimer);
    hub.idleTimer = null;
  }
  hub.stopping = true;
  if (!hub.exited) {
    hub.exited = true;
    hub.exitCode = 0;
    const waiting = hub.pendingSubscribers.slice();
    hub.pendingSubscribers = [];
    for (const s of waiting) {
      if (!s.conn.closed) {
        s.conn.sendJson({
          type: "__hub",
          op: "hello",
          ok: false,
          error: "session deleted",
        });
        s.conn.end();
      }
    }
    hubBroadcast(hub, { type: "__process_exit", exitCode: 0, reason: "deleted" });
    for (const s of hub.subscribers) {
      try {
        s.conn.end();
      } catch (e) {
        /* ignore */
      }
    }
    hub.subscribers.clear();
    hub.reqOwner.clear();
    hub.pendingInputs = [];
    hub.pendingUsers = [];
  }
  const child = hub.child;
  if (!child || child.exitCode !== null || child.signalCode !== null) {
    hub.stopping = false;
    hub.stuck = false;
    hubUnregister(hub);
    return Promise.resolve({ ok: true, stopped: true });
  }
  const stopper =
    hub.runner && typeof hub.runner.stop === "function"
      ? hub.runner.stop(timeoutMs)
      : stopChildProcess(child, timeoutMs);
  return stopper.then((r) => {
    if (r && r.ok) {
      hub.stopping = false;
      hub.stuck = false;
      hubUnregister(hub);
      return { ok: true, stopped: true };
    }
    /* 超时仍未退出：保留注册表中的停机/僵尸占位（stuck=true），阻止新订阅重复 spawn 第二个进程；
     * 等子进程后续真正 close/exit 时由 finishExit 自动摘除。 */
    hub.stuck = true;
    logLine(`hub stop timeout (stuck) key=${hub.key}`);
    return { ok: false, stopped: false, error: (r && r.error) || "timeout waiting for active process to exit" };
  });
}

/* 停止一个子进程（stdin end → kill → 平台差异强杀 → 超时判定），Runner 复用。 */
function stopChildProcess(child, timeoutMs) {
  return new Promise((resolve) => {
    if (!child || child.exitCode !== null || child.signalCode !== null) {
      resolve({ ok: true });
      return;
    }
    let settled = false;
    let escTimer = null;
    let hardTimer = null;
    const finish = (ok, err) => {
      if (settled) return;
      settled = true;
      if (escTimer) clearTimeout(escTimer);
      if (hardTimer) clearTimeout(hardTimer);
      child.removeListener("close", onExit);
      child.removeListener("exit", onExit);
      resolve(ok ? { ok: true } : { ok: false, error: err });
    };
    const onExit = () => finish(true);
    child.once("close", onExit);
    child.once("exit", onExit);

    try {
      if (child.stdin && !child.stdin.destroyed) child.stdin.end();
    } catch (e) {
      /* ignore */
    }
    try {
      if (child.exitCode === null && child.signalCode === null) child.kill();
    } catch (e) {
      /* ignore */
    }
    if (child.exitCode !== null || child.signalCode !== null) {
      finish(true);
      return;
    }

    const totalMs = Math.max(500, timeoutMs || 4000);
    const escMs = Math.min(1500, Math.floor(totalMs / 2));
    escTimer = setTimeout(() => {
      if (settled || child.exitCode !== null || child.signalCode !== null) return;
      try {
        if (process.platform === "win32" && child.pid) {
          spawn("taskkill", ["/PID", String(child.pid), "/T", "/F"], {
            stdio: "ignore",
            windowsHide: true,
          });
        } else {
          child.kill("SIGKILL");
        }
      } catch (e) {
        /* ignore */
      }
    }, escMs);
    if (escTimer.unref) escTimer.unref();

    hardTimer = setTimeout(() => {
      if (child.exitCode !== null || child.signalCode !== null) {
        finish(true);
      } else {
        finish(false, "timeout waiting for active process to exit");
      }
    }, totalMs);
    if (hardTimer.unref) hardTimer.unref();
  });
}

async function hubStopForPathAsync(sessionPaths, timeoutMs) {
  const list = Array.isArray(sessionPaths) ? sessionPaths : [sessionPaths];
  const keys = new Set();
  for (const p of list) {
    if (p && String(p).trim()) keys.add(normalizeSessionKey(String(p).trim()));
  }
  if (keys.size === 0) return { ok: true, stopped: false };
  const matched = new Set();
  for (const [k, hub] of hubs.entries()) {
    if (keys.has(k)) {
      matched.add(hub);
      continue;
    }
    if (hub && hub.sessionPath && keys.has(normalizeSessionKey(hub.sessionPath))) {
      matched.add(hub);
      continue;
    }
    if (hub && hub.aliases) {
      for (const ak of hub.aliases) {
        if (keys.has(ak)) {
          matched.add(hub);
          break;
        }
      }
    }
  }
  if (matched.size === 0) return { ok: true, stopped: false };
  const results = await Promise.all(
    Array.from(matched).map((h) => hubStopOneAsync(h, timeoutMs || 4000))
  );
  for (const r of results) {
    if (!r.ok) return { ok: false, stopped: false, error: r.error || "failed to stop hub" };
  }
  return { ok: true, stopped: true };
}

function hubWriteStdin(hub, line) {
  if (hub.exited) return false;
  if (hub.starting) {
    hub.pendingInputs.push(line);
    return true;
  }
  if (hub.runner && typeof hub.runner.sendInput === "function") {
    return hub.runner.sendInput(line);
  }
  if (!hub.child || !hub.child.stdin || !hub.child.stdin.writable) return false;
  try {
    hub.child.stdin.write(line);
    return true;
  } catch (e) {
    return false;
  }
}

function hubHandleClientInput(hub, sub, payload) {
  if (!payload || typeof payload !== "object") return;
  if (hub.exited) {
    sub.conn.sendJson({
      type: "__hub",
      op: "event",
      seq: hub.seq,
      event: { type: "__process_exit", exitCode: hub.exitCode },
    });
    return;
  }
  /* extension_ui_response 不是 RPC 命令，其 id 必须原样保留以匹配 pi 发出的 extension_ui_request.id */
  if (payload.type === "extension_ui_response") {
    hubWriteStdin(hub, JSON.stringify(payload) + "\n");
    return;
  }
  /* 深度守卫：send_message 等客户端带 depth 时，Hub 侧按 max(调用方深度, 会话 origin 深度) 强制校验。 */
  if (payload.depth !== undefined && payload.depth !== null) {
    const rawD = Number(payload.depth);
    const inD = Number.isFinite(rawD) ? Math.max(0, Math.floor(rawD)) : 0;
    const hubD =
      hub.origin && Number.isFinite(Number(hub.origin.depth)) ? Number(hub.origin.depth) : 0;
    const eff = Math.max(inD, hubD);
    if (eff > MAX_DISPATCH_DEPTH) {
      const hadIdD = Object.prototype.hasOwnProperty.call(payload, "id") && payload.id !== undefined;
      const originalIdD = hadIdD ? payload.id : null;
      const replyD = {
        type: "response",
        command: payload.type,
        success: false,
        error: "dispatch depth exceeded (depth=" + eff + " > max=" + MAX_DISPATCH_DEPTH + ")",
        code: "DEPTH_EXCEEDED",
      };
      if (hadIdD) replyD.id = originalIdD;
      if (!sub.conn.closed) {
        sub.conn.sendJson({ type: "__hub", op: "reply", requestId: originalIdD, payload: replyD });
      }
      return;
    }
  }
  /* 多订阅者（含等待就绪的 pendingSubscribers）共享同一 pi 进程时，
   * 禁止原地 switch_session / new_session / fork / clone，避免把其他在线端的共享进程切走串台；
   * 客户端应通过新 subscribe 订阅目标/新建会话。 */
  if (
    (payload.type === "switch_session" ||
      payload.type === "new_session" ||
      payload.type === "fork" ||
      payload.type === "clone") &&
    hubTotalSubscribers(hub) > 1
  ) {
    const hadId = Object.prototype.hasOwnProperty.call(payload, "id") && payload.id !== undefined;
    const originalId = hadId ? payload.id : null;
    const replyPayload = {
      type: "response",
      command: payload.type,
      success: false,
      error:
        "cannot switch, fork, or start new session on a shared multi-subscriber hub; open a new subscription instead",
    };
    if (hadId) replyPayload.id = originalId;
    if (!sub.conn.closed) {
      sub.conn.sendJson({
        type: "__hub",
        op: "reply",
        requestId: originalId,
        payload: replyPayload,
      });
    }
    return;
  }
  const outPayload = Object.assign({}, payload);
  const hadId = Object.prototype.hasOwnProperty.call(payload, "id") && payload.id !== undefined;
  const originalId = hadId ? payload.id : null;
  /* 为所有请求（包括无 id 的简单命令如 get_state / get_messages）分配唯一内部 id，
   * 确保 pi 的 response 只单播回发起方，不广播污染其他订阅者。 */
  const hubReqId = `${sub.clientId}:${originalId !== null ? String(originalId) : "noid"}:${++hub.reqSeq}`;
  outPayload.id = hubReqId;
  const switchTarget =
    payload.type === "switch_session" && typeof payload.sessionPath === "string" && payload.sessionPath.trim()
      ? payload.sessionPath.trim()
      : null;
  const isPromptCmd =
    payload.type === "prompt" || payload.type === "steer" || payload.type === "follow_up";
  const promptText = isPromptCmd && typeof payload.message === "string" ? payload.message : null;
  hub.reqOwner.set(hubReqId, {
    sub,
    originalId,
    hadId,
    switchTarget,
    promptText,
    origin: sub.origin || null,
    sawRealUserMsg: false,
  });

  const ok = hubWriteStdin(hub, JSON.stringify(outPayload) + "\n");
  if (!ok) {
    hub.reqOwner.delete(hubReqId);
    sub.conn.sendJson({
      type: "__hub",
      op: "event",
      seq: hub.seq,
      event: { type: "__process_exit", exitCode: hub.exitCode },
    });
  }
  return ok;
}

function hubHandleClientLine(hub, sub, line) {
  const trimmed = line.trim();
  if (!trimmed) return;
  let msg;
  try {
    msg = JSON.parse(trimmed);
  } catch (e) {
    logLine("hub invalid client json: " + trimmed.slice(0, 120));
    return;
  }
  if (!msg || typeof msg !== "object") return;
  if (msg.type === "__hub") {
    if (msg.op === "input") {
      hubHandleClientInput(hub, sub, msg.payload);
    }
    return;
  }
  logLine("hub warn raw non-hub message type=" + String(msg.type || ""));
  hubHandleClientInput(hub, sub, msg);
}

function piRunnerHandleLine(hub, line) {
  const trimmed = line.trim();
  if (!trimmed) return;
  let ev;
  try {
    ev = JSON.parse(trimmed);
  } catch (e) {
    logLine("hub non-json stdout: " + trimmed.slice(0, 200));
    return;
  }
  if (!ev || typeof ev !== "object") return;

  if (ev.type === "message_start" && ev.message && ev.message.role === "user") {
    const text = extractMessageText(ev.message.content);
    if (hub.pendingUsers.length > 0) {
      let idx = hub.pendingUsers.findIndex((p) => p.msgText === text);
      if (idx < 0) idx = 0;
      hub.pendingUsers.splice(idx, 1);
      return;
    }
    let matchedOwner = null;
    for (const owner of hub.reqOwner.values()) {
      if (owner.promptText !== null && !owner.sawRealUserMsg && owner.promptText === text) {
        owner.sawRealUserMsg = true;
        matchedOwner = owner;
        break;
      }
    }
    if (matchedOwner && matchedOwner.origin) hubAttachCallerMeta(ev, matchedOwner.origin);
    hubBroadcast(hub, ev);
    return;
  }

  if (ev.type === "response") {
    const owner = ev.id !== undefined && ev.id !== null ? hub.reqOwner.get(ev.id) : null;
    if (owner) {
      hub.reqOwner.delete(ev.id);
      const replyPayload = Object.assign({}, ev);
      if (owner.hadId) replyPayload.id = owner.originalId;
      else delete replyPayload.id;

      /* 仅当 pi 确认该消息立即开跑（非 queued / handled）且尚未收到真实 message_start 时，
       * 才由 Hub 合成广播 user message_start；排队中的消息等 pi 真正出队开跑再由事件流上屏。 */
      if (owner.promptText !== null && ev.success === true && !owner.sawRealUserMsg) {
        const disp = ev.data && typeof ev.data.disposition === "string" ? ev.data.disposition : "";
        if (disp !== "queued" && disp !== "handled") {
          const uev = {
            type: "message_start",
            message: {
              role: "user",
              content: [{ type: "text", text: owner.promptText }],
            },
          };
          hubAttachCallerMeta(uev, owner.origin || null);
          hubBroadcast(hub, uev);
          hub.pendingUsers.push({
            msgText: owner.promptText,
            hubId: ev.id,
            clientId: owner.sub.clientId,
          });
        }
      }

      if (ev.success === true && !(ev.data && ev.data.cancelled)) {
        const respFile =
          ev.data && typeof ev.data.sessionFile === "string" && ev.data.sessionFile.trim()
            ? ev.data.sessionFile.trim()
            : null;
        let targetPath = null;
        if (ev.command === "switch_session") {
          targetPath = respFile || owner.switchTarget;
        } else if (
          ev.command === "get_state" ||
          ev.command === "new_session" ||
          ev.command === "fork" ||
          ev.command === "clone"
        ) {
          targetPath = respFile;
        }
        /* ephemeral:* 首次获得真实 sessionFile，或单订阅者下发生会话切换/新建/分叉时，
         * 将 Hub 注册表重绑定到最新路径，确保 delete_session 与其它端订阅能命中同一 Hub。 */
        if (
          targetPath &&
          (String(hub.key || "").startsWith("ephemeral:") || hubTotalSubscribers(hub) <= 1)
        ) {
          hubRebindSessionPath(hub, targetPath);
        }
      }

      if (!owner.sub.conn.closed) {
        owner.sub.conn.sendJson({
          type: "__hub",
          op: "reply",
          requestId: owner.originalId,
          payload: replyPayload,
        });
      }
      return;
    }
    hubBroadcast(hub, ev);
    return;
  }

  hubBroadcast(hub, ev);
}

function hubCompleteSubscribe(hub, sub) {
  if (sub.conn.closed) return;
  const fromSeq = sub.fromSeq;
  let needResync = false;
  let replay = [];

  if (hub.seq === 0) {
    needResync = fromSeq > 0;
  } else if (fromSeq === 0) {
    needResync = true;
  } else if (fromSeq === hub.seq) {
    needResync = false;
  } else if (fromSeq > hub.seq) {
    needResync = true;
  } else if (hub.ring.length > 0 && fromSeq + 1 >= hub.oldestSeq) {
    needResync = false;
    replay = hub.ring.filter((item) => item.seq > fromSeq);
  } else {
    needResync = true;
  }

  sub.conn.sendJson({
    type: "__hub",
    op: "hello",
    ok: true,
    seq: hub.seq,
    fromSeq,
    clientId: sub.clientId,
    sessionPath: hub.sessionPath,
    needResync,
    agentKind: hub.agentKind || "pi",
    running: !!hub.running,
    lastTurnEndSeq: hub.lastTurnEndSeq || 0,
    mode: hub.mode || "edit",
    model: hub.model || "",
    thinkingLevel: hub.thinkingLevel || "",
    origin: hub.origin || null,
    workspace: hub.workspace || null,
    repoAccess: hub.repoAccess || "auto",
    useRt: !!hub.useRt,
    rt: hub.rt ? { workspaceId: hub.rt.workspaceId } : null,
    controller: null,
  });

  for (const item of replay) {
    if (sub.conn.closed) return;
    sub.conn.sendJson({
      type: "__hub",
      op: "event",
      seq: item.seq,
      event: item.event,
    });
  }
  sub.ready = true;

  if (sub.leftover) {
    const text = sub.leftover;
    sub.leftover = "";
    sub.inBuf += text;
    let idx;
    while (!sub.conn.closed && (idx = sub.inBuf.indexOf("\n")) >= 0) {
      const line = sub.inBuf.slice(0, idx);
      sub.inBuf = sub.inBuf.slice(idx + 1);
      hubHandleClientLine(hub, sub, line);
    }
  }
}

function hubSpawn(key, cwd, sessionPath, opts) {
  const o = opts || {};
  const agentKind = KNOWN_RUNNER_KINDS.includes(o.agentKind) ? o.agentKind : "pi";
  const mode = o.mode === "review" ? "review" : "edit";
  const hub = {
    key,
    cwd,
    sessionPath,
    aliases: new Set(sessionPath ? [normalizeSessionKey(sessionPath)] : []),
    agentKind,
    mode,
    model: typeof o.model === "string" ? o.model : "",
    thinkingLevel: typeof o.thinkingLevel === "string" ? o.thinkingLevel : "",
    origin: o.origin && typeof o.origin === "object" ? o.origin : null,
    workspace: o.workspace && typeof o.workspace === "object" ? o.workspace : null,
    repoAccess: o.repoAccess === "local" || o.repoAccess === "rt" ? o.repoAccess : "auto",
    useRt: !!o.useRt,
    rt: o.rt && typeof o.rt === "object" ? o.rt : null,
    tempCwd: typeof o.tempCwd === "string" && o.tempCwd ? o.tempCwd : null,
    delegateToken: "dlg_" + crypto.randomBytes(12).toString("hex"),
    groupActive: o.groupActive ? 1 : 0,
    onEvent: null,
    onEvents: [],
    running: false,
    lastTurnEndSeq: 0,
    turnCount: 0,
    runner: null,
    child: null,
    starting: true,
    stopping: false,
    stuck: false,
    exited: false,
    exitCode: 0,
    seq: 0,
    oldestSeq: 1,
    ring: [],
    ringBytes: 0,
    subscribers: new Set(),
    pendingSubscribers: [],
    pendingInputs: [],
    pendingUsers: [],
    reqSeq: 0,
    reqOwner: new Map(),
    idleTimer: null,
    stdoutBuf: "",
    stdoutTooLong: false,
    stderrTail: "",
  };
  hubs.set(key, hub);
  delegateTokens.set(
    hub.delegateToken,
    hub.origin && Number.isFinite(Number(hub.origin.depth)) ? Number(hub.origin.depth) : 0
  );

  /* 房间级收尾：进程退出（含启动前退出）时广播 __process_exit 并清理请求映射。 */
  hub.finishExit = (code) => {
    hub.stopping = false;
    hub.stuck = false;
    hubUnregister(hub);
    if (hub.exited) return;
    hub.exited = true;
    hub.running = false;
    hub.exitCode = typeof code === "number" ? code : -1;
    if (hub.tempCwd) {
      try {
        fs.rmSync(hub.tempCwd, { recursive: true, force: true });
      } catch (e) {
        /* ignore */
      }
      hub.tempCwd = null;
    }
    if (typeof hub.runner === "object" && hub.runner && typeof hub.runner.cleanup === "function") {
      try { hub.runner.cleanup(); } catch (e) {
        /* ignore */
      }
    }
    const errTail = (hub.stderrTail || "").trim();
    if (hub.idleTimer) {
      clearTimeout(hub.idleTimer);
      hub.idleTimer = null;
    }
    if (hub.starting) {
      const waiting = hub.pendingSubscribers.slice();
      hub.pendingSubscribers = [];
      for (const s of waiting) {
        if (!s.conn.closed) {
          s.conn.sendJson({
            type: "__hub",
            op: "hello",
            ok: false,
            error:
              (hub.agentKind === "pi" ? "pi" : hub.agentKind) +
              " exited before ready (code " +
              hub.exitCode +
              (errTail ? "): " + errTail : ")"),
          });
          s.conn.end();
        }
      }
      {
        const ev0 = { type: "__process_exit", exitCode: hub.exitCode };
        if (errTail) ev0.stderr = errTail;
        hubEmitOnEvent(hub, ev0, hub.seq);
      }
    } else {
      const ev = { type: "__process_exit", exitCode: hub.exitCode };
      if (errTail) ev.stderr = errTail;
      hubBroadcast(hub, ev);
    }
    hub.reqOwner.clear();
    hub.pendingInputs = [];
    hub.pendingUsers = [];
  };

  const runner = createRunner(agentKind, hub, o);
  if (!runner) {
    hubs.delete(key);
    hub.starting = false;
    hub.exited = true;
    hub.exitCode = -1;
    return null;
  }
  hub.runner = runner;
  runner.start();
  return hub;
}

/* Runner 工厂：按 agentKind 选择后端驱动。 */
function createRunner(kind, hub, opts) {
  if (kind === "pi") return createPiRunner(hub, opts);
  if (kind === "codex") return createCodexRunner(hub, opts);
  if (kind === "antigravity") return createAntigravityRunner(hub, opts);
  if (kind === "hermes") return createAcpRunner(hub, opts);
  return null;
}

function createPiRunner(hub, opts) {
  const runner = {
    kind: "pi",
    start() {
      const spec = buildPiSpawnArgs(hub.cwd, hub.sessionPath, hub);
      const childEnv = Object.assign(childBaseEnv(), runtimeEnvForHub(hub), {
        PYTHONIOENCODING: "utf-8",
        PYTHONUTF8: "1",
      });
      const child = spawn(spec.cmd, spec.args, {
        cwd: hub.cwd,
        env: childEnv,
        shell: spec.shell === true,
        windowsHide: true,
        stdio: ["pipe", "pipe", "pipe"],
      });
      hub.child = child;
      logLine(`subscribe cwd=${hub.cwd} session=${hub.sessionPath || ""} agentKind=pi cmd=${spec.cmd}`);

  child.on("error", (err) => {
    logLine("hub spawn error: " + (err && err.message ? err.message : String(err)));
    if (hub.exited) return;
    hub.exited = true;
    if (hub.idleTimer) {
      clearTimeout(hub.idleTimer);
      hub.idleTimer = null;
    }
    if (hubs.get(hub.key) === hub) hubs.delete(hub.key);
    const waiting = hub.pendingSubscribers.slice();
    hub.pendingSubscribers = [];
    for (const s of waiting) {
      if (!s.conn.closed) {
        s.conn.sendJson({
          type: "__hub",
          op: "hello",
          ok: false,
          error: "failed to start pi: " + err.message,
        });
        s.conn.end();
      }
    }
    hubBroadcast(hub, { type: "__process_exit", exitCode: -1 });
    hub.reqOwner.clear();
    hub.pendingInputs = [];
    hub.pendingUsers = [];
  });

  child.on("spawn", () => {
    if (hub.exited) return;
    hub.starting = false;
    const waiting = hub.pendingSubscribers.slice();
    hub.pendingSubscribers = [];
    for (const s of waiting) {
      if (s.conn.closed) continue;
      hub.subscribers.add(s);
      hubCompleteSubscribe(hub, s);
    }
    const inputs = hub.pendingInputs.slice();
    hub.pendingInputs = [];
    for (const line of inputs) {
      hubWriteStdin(hub, line);
    }
    if (hub.subscribers.size === 0) hubScheduleIdle(hub);
  });

  child.stdout.setEncoding("utf8");
  child.stdout.on("data", (chunk) => {
    if (hub.stdoutTooLong) {
      const nl = chunk.indexOf("\n");
      if (nl < 0) return;
      chunk = chunk.slice(nl + 1);
      hub.stdoutTooLong = false;
    }
    hub.stdoutBuf += chunk;
    let idx;
    while ((idx = hub.stdoutBuf.indexOf("\n")) >= 0) {
      const line = hub.stdoutBuf.slice(0, idx);
      hub.stdoutBuf = hub.stdoutBuf.slice(idx + 1);
      piRunnerHandleLine(hub, line);
    }
    if (hub.stdoutBuf.length > HUB_MAX_STDOUT_LINE) {
      logLine("hub drop oversized stdout line");
      hub.stdoutBuf = "";
      hub.stdoutTooLong = true;
    }
  });

  child.stderr.on("data", (chunk) => {
    const s = chunk.toString("utf8");
    if (s) {
      hub.stderrTail = (hub.stderrTail + s).slice(-1024);
      logLine(`stderr ${s.trim()}`);
    }
  });

  child.on("exit", (code, signal) => {
    logLine(`exit code=${code} signal=${signal || ""}`);
    hub.exitCode = typeof code === "number" ? code : -1;
  });

      child.on("close", (code) => {
        if (hub.stdoutBuf.trim()) {
          piRunnerHandleLine(hub, hub.stdoutBuf);
          hub.stdoutBuf = "";
        }
        hub.finishExit(typeof code === "number" ? code : hub.exitCode);
      });
    },
    sendInput(line) {
      if (!hub.child || !hub.child.stdin || !hub.child.stdin.writable) return false;
      try {
        hub.child.stdin.write(line);
        return true;
      } catch (e) {
        return false;
      }
    },
    stop(timeoutMs) {
      return stopChildProcess(hub.child, timeoutMs);
    },
    handleLine(line) {
      return piRunnerHandleLine(hub, line);
    },
  };
  return runner;
}

/* ==================== M2：多后端 Runner 公共辅助（.jsonl 落盘 + 事件归一化） ==================== */

function ensureSessionHeader(sessionPath, agentKind, cwd) {
  if (!sessionPath) return;
  try {
    if (fs.existsSync(sessionPath) && fs.statSync(sessionPath).size > 0) return;
    fs.mkdirSync(path.dirname(sessionPath), { recursive: true });
    const header = {
      type: "session",
      version: 3,
      id: "sess-" + crypto.randomBytes(6).toString("hex"),
      cwd: cwd || "",
      agentKind: agentKind || "pi",
    };
    fs.writeFileSync(sessionPath, JSON.stringify(header) + "\n", "utf8");
  } catch (e) {
    logLine("ensureSessionHeader failed: " + (e && e.message ? e.message : String(e)));
  }
}

let sessionMsgSeq = 0;
function appendSessionMessage(sessionPath, message) {
  if (!sessionPath || !message) return;
  try {
    const rec = {
      type: "message",
      id: "msg-" + Date.now().toString(36) + "-" + ++sessionMsgSeq,
      parentId: null,
      message,
    };
    fs.appendFileSync(sessionPath, JSON.stringify(rec) + "\n", "utf8");
  } catch (e) {
    logLine("appendSessionMessage failed: " + (e && e.message ? e.message : String(e)));
  }
}

function runnerRespond(hub, req, data, opts) {
  const o = opts || {};
  const payload = {
    type: "response",
    id: req.id,
    command: req.type,
    success: o.success !== false,
    data: data || {},
  };
  if (o.error) payload.error = o.error;
  piRunnerHandleLine(hub, JSON.stringify(payload));
}

/* 向 piRunnerHandleLine 发一条真实 user message_start：若 Hub 刚合成了 user 消息，
 * 会被 pendingUsers 匹配并抑制，从而保持与 pi 完全一致的单条用户消息去重语义。 */
function runnerEmitUserMessage(hub, text) {
  piRunnerHandleLine(
    hub,
    JSON.stringify({
      type: "message_start",
      message: { role: "user", content: [{ type: "text", text }] },
    })
  );
}

/* 非 Pi Runner 的 assistant 流式文本累积器（统一输出 pi 兼容事件）。 */
function createStreamState(hub) {
  return {
    started: false,
    text: "",
    start() {
      if (this.started) return;
      this.started = true;
      hubBroadcast(hub, { type: "message_start", message: { role: "assistant", content: [] } });
    },
    delta(d) {
      if (!d) return;
      this.start();
      this.text += d;
      hubBroadcast(hub, {
        type: "message_update",
        message: { role: "assistant", content: [] },
        assistantMessageEvent: { type: "text_delta", contentIndex: 0, delta: d },
      });
    },
    end() {
      if (!this.started && !this.text) return null;
      this.start();
      const asst = { role: "assistant", content: [{ type: "text", text: this.text }] };
      hubBroadcast(hub, { type: "message_end", message: asst });
      this.started = false;
      this.text = "";
      return asst;
    },
  };
}

function findRtHelperPath() {
  if (process.env.PIGUI_RT_HELPER) {
    try {
      if (fs.existsSync(process.env.PIGUI_RT_HELPER)) return process.env.PIGUI_RT_HELPER;
    } catch (e) {
      /* ignore */
    }
  }
  const cands = [
    path.resolve(__dirname, "pigui-rt.js"),
    path.resolve(__dirname, "tools/pigui-rt.js"),
    path.resolve(__dirname, "../../../../../tools/pigui-rt.js"),
    path.resolve(__dirname, "../../../../tools/pigui-rt.js"),
    path.resolve(process.cwd(), "tools/pigui-rt.js"),
  ];
  for (const c of cands) {
    try {
      if (fs.existsSync(c)) return c;
    } catch (e) {
      /* ignore */
    }
  }
  return "";
}

/* 将 review 只读标志、深度与远端回源桥（受限 rtToken + helper 路径）注入 Runner 子进程环境。 */
function runtimeEnvForHub(hub) {
  const env = {};
  if (hub.mode === "review") env.PIGUI_REVIEW_READONLY = "1";
  if (hub.origin && Number.isFinite(Number(hub.origin.depth))) {
    env.PIGUI_DISPATCH_DEPTH = String(Number(hub.origin.depth));
  }
  if (hub.delegateToken) env.PIGUI_DISPATCH_TOKEN = hub.delegateToken;
  if (hub.rt && hub.rt.workspaceId) {
    env.PIGUI_RT_WORKSPACE_ID = hub.rt.workspaceId;
    if (hub.rt.host) env.PIGUI_RT_HUB_HOST = hub.rt.host;
    if (hub.rt.port) env.PIGUI_RT_HUB_PORT = String(hub.rt.port);
    if (hub.rt.rtToken) env.PIGUI_RT_HUB_TOKEN = hub.rt.rtToken;
    else if (hub.rt.token) env.PIGUI_RT_HUB_TOKEN = hub.rt.token;
    const helper = findRtHelperPath();
    if (helper) env.PIGUI_RT_HELPER = helper;
  }
  return env;
}

function childBaseEnv() {
  const e = Object.assign({}, process.env);
  /* 不向子 Agent 泄露本地 UI 审批 nonce */
  delete e.PIGUI_UI_NONCE;
  delete e.PIGUI_UI_NONCE_FILE;
  return e;
}

function spawnSpecEnv(specEnv, extraEnv) {
  return Object.assign(
    {},
    childBaseEnv(),
    { PYTHONIOENCODING: "utf-8", PYTHONUTF8: "1" },
    extraEnv || {},
    specEnv || {}
  );
}

/* 通用“按轮 spawn” Runner：Codex / Antigravity 复用。
 * cfg.buildCommand(hub, opts, promptText, state) -> { cmd, args, shell?, env?, stdin? }
 * cfg.onEvent(hub, ev, turnCtx, stream, state) -> void
 */
function createTurnBasedRunner(kind, hub, opts, cfg) {
  const stream = createStreamState(hub);
  const state = { child: null, threadId: null, turnActive: false, destroyed: false, queue: [] };

  function finishTurn(code) {
    if (!state.turnActive) return;
    state.turnActive = false;
    const asst = stream.end();
    if (asst) appendSessionMessage(hub.sessionPath, asst);
    hub.child = null;
    state.child = null;
    hubBroadcast(hub, { type: "agent_settled", aborted: false, exitCode: typeof code === "number" ? code : 0 });
    if (state.queue.length > 0) {
      const next = state.queue.shift();
      startTurn(next);
      return;
    }
    if (hub.subscribers.size === 0) hubScheduleIdle(hub);
  }

  function translateLine(line, turnCtx) {
    const trimmed = String(line || "").trim();
    if (!trimmed) return;
    let ev;
    try {
      ev = JSON.parse(trimmed);
    } catch (e) {
      return;
    }
    cfg.onEvent(hub, ev, turnCtx, stream, state);
  }

  function startTurn(req) {
    const promptText = typeof req.message === "string" ? req.message : "";
    runnerRespond(hub, req, { disposition: "started" });
    runnerEmitUserMessage(hub, promptText);
    appendSessionMessage(hub.sessionPath, { role: "user", content: [{ type: "text", text: promptText }] });
    hubBroadcast(hub, { type: "agent_start" });
    state.turnActive = true;

    const spec = cfg.buildCommand(hub, opts, decoratePrompt(hub, promptText), state);
    let child;
    try {
      child = spawn(spec.cmd, spec.args, {
        cwd: hub.cwd,
        env: spawnSpecEnv(spec.env, runtimeEnvForHub(hub)),
        shell: spec.shell === true,
        windowsHide: true,
        stdio: ["pipe", "pipe", "pipe"],
      });
    } catch (e) {
      stream.delta("failed to spawn " + kind + ": " + (e && e.message ? e.message : String(e)));
      finishTurn(-1);
      return;
    }
    state.child = child;
    hub.child = child;
    const turnCtx = { reqId: req.id, promptText };
    if (spec.stdin != null) {
      try {
        child.stdin.write(spec.stdin);
        child.stdin.end();
      } catch (e) {
        /* ignore */
      }
    } else {
      /* 关闭 stdin（EOF）：真实 codex exec 会等待 stdin 结束才开始本轮 */
      try {
        child.stdin.end();
      } catch (e) {
        /* ignore */
      }
    }
    let buf = "";
    child.stdout.setEncoding("utf8");
    child.stdout.on("data", (chunk) => {
      buf += chunk;
      let idx;
      while ((idx = buf.indexOf("\n")) >= 0) {
        const line = buf.slice(0, idx);
        buf = buf.slice(idx + 1);
        translateLine(line, turnCtx);
      }
    });
    child.stderr.setEncoding("utf8");
    child.stderr.on("data", (chunk) => {
      hub.stderrTail = (hub.stderrTail + String(chunk)).slice(-1024);
    });
    child.on("error", (err) => {
      stream.delta("\n[" + kind + " error] " + (err && err.message ? err.message : String(err)));
      finishTurn(-1);
    });
    child.on("close", (code) => {
      if (buf.trim()) translateLine(buf, turnCtx);
      finishTurn(typeof code === "number" ? code : 0);
    });
  }

  function abortTurn() {
    if (state.child && state.child.exitCode === null) {
      try {
        state.child.kill();
      } catch (e) {
        /* ignore */
      }
      if (state.child.stdin && !state.child.stdin.destroyed) {
        try {
          state.child.stdin.end();
        } catch (e) {
          /* ignore */
        }
      }
    }
    if (state.turnActive) {
      state.queue.length = 0;
      state.turnActive = false;
      const asst = stream.end();
      if (asst) appendSessionMessage(hub.sessionPath, asst);
      hub.child = null;
      state.child = null;
      hubBroadcast(hub, { type: "agent_settled", aborted: true });
    }
  }

  return {
    kind,
    start() {
      ensureSessionHeader(hub.sessionPath, kind, hub.cwd);
      hub.starting = false;
      const waiting = hub.pendingSubscribers.slice();
      hub.pendingSubscribers = [];
      for (const s of waiting) {
        if (s.conn.closed) continue;
        hub.subscribers.add(s);
        hubCompleteSubscribe(hub, s);
      }
      const inputs = hub.pendingInputs.slice();
      hub.pendingInputs = [];
      for (const line of inputs) hubWriteStdin(hub, line);
      if (hub.subscribers.size === 0) hubScheduleIdle(hub);
    },
    sendInput(line) {
      let req;
      try {
        req = JSON.parse(line);
      } catch (e) {
        return false;
      }
      if (!req || typeof req !== "object") return false;
      const t = req.type;
      if (t === "prompt" || t === "steer" || t === "follow_up") {
        if (state.turnActive) {
          state.queue.push(req);
          return true;
        }
        startTurn(req);
        return true;
      }
      if (t === "abort") {
        abortTurn();
        runnerRespond(hub, req, {});
        return true;
      }
      if (t === "get_state") {
        runnerRespond(hub, req, {
          sessionFile: hub.sessionPath || null,
          sessionId: agentKindSessionId(hub),
          isStreaming: state.turnActive,
          messageCount: 0,
        });
        return true;
      }
      if (t === "get_messages") {
        runnerRespond(hub, req, { messages: [] });
        return true;
      }
      runnerRespond(hub, req, {});
      return true;
    },
    stop(timeoutMs) {
      state.destroyed = true;
      if (state.codexHome) {
        try {
          fs.rmSync(state.codexHome, { recursive: true, force: true });
        } catch (e) {
          /* ignore */
        }
        codexTempHomes.delete(state.codexHome);
        state.codexHome = null;
      }
      if (state.child) return stopChildProcess(state.child, timeoutMs);
      return Promise.resolve({ ok: true });
    },
    cleanup() {
      if (state.codexHome) {
        try {
          fs.rmSync(state.codexHome, { recursive: true, force: true });
        } catch (e) {
          /* ignore */
        }
        codexTempHomes.delete(state.codexHome);
        state.codexHome = null;
      }
    },
    handleLine(line) {
      translateLine(line, null);
    },
  };
}

function agentKindSessionId(hub) {
  return (hub.agentKind || "pi") + "-" + (hub.sessionPath ? path.basename(hub.sessionPath) : hub.key);
}

/* ---------------- CodexRunner（codex exec --json，按轮 spawn + thread_id resume） ---------------- */

const codexTempHomes = new Set();
process.on("exit", () => {
  for (const d of codexTempHomes) {
    try {
      fs.rmSync(d, { recursive: true, force: true });
    } catch (e) {
      /* ignore */
    }
  }
});

function writeCodexRtHome(hub) {
  const helper = findRtHelperPath();
  if (!hub.rt || !hub.rt.workspaceId || !helper) return null;
  try {
    const baseHome =
      process.env.CODEX_HOME && String(process.env.CODEX_HOME).trim()
        ? String(process.env.CODEX_HOME).trim()
        : path.join(os.homedir(), ".codex");
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "pigui-codex-home-"));
    /* 保留原有认证/配置（auth.json、模型/供应商等），再增量写入 pigui-rt MCP。 */
    try {
      if (baseHome && fs.existsSync(baseHome)) {
        fs.cpSync(baseHome, dir, { recursive: true, force: true });
      }
    } catch (e) {
      /* ignore copy errors, still write minimal config */
    }
    const host = hub.rt.host || "127.0.0.1";
    const port = String(hub.rt.port || "");
    const tok = hub.rt.rtToken || hub.rt.token || "";
    const fwd = (s) => String(s).replace(/\\/g, "/");
    const cfgPath = path.join(dir, "config.toml");
    let prev = "";
    try {
      prev = fs.readFileSync(cfgPath, "utf8");
    } catch (e) {
      prev = "";
    }
    const add = [];
    if (!/mcp_optional_startup_grace_ms\s*=/.test(prev)) add.push("mcp_optional_startup_grace_ms = 0");
    const serverName = /\[mcp_servers\.pigui-rt\]/.test(prev) ? "pigui-rt-bridge" : "pigui-rt";
    add.push("");
    add.push("[mcp_servers." + serverName + "]");
    add.push('command = ' + JSON.stringify(process.execPath));
    add.push("args = [\"" + fwd(helper) + "\", \"mcp\"]");
    add.push("[mcp_servers." + serverName + ".env]");
    add.push("PIGUI_LOCAL_HUB_HOST = \"" + fwd(host) + "\"");
    add.push("PIGUI_LOCAL_HUB_PORT = \"" + fwd(port) + "\"");
    add.push("PIGUI_LOCAL_HUB_TOKEN = \"" + fwd(tok) + "\"");
    add.push("PIGUI_LOCAL_HUB_SCOPE = \"" + fwd(hub.rt.workspaceId) + "\"");
    add.push("");
    const sep = prev.length > 0 && !prev.endsWith("\n") ? "\n" : "";
    fs.writeFileSync(cfgPath, prev + sep + add.join("\n"), "utf8");
    codexTempHomes.add(dir);
    return dir;
  } catch (e) {
    return null;
  }
}

function buildCodexCmd(hub, opts, promptText, state) {
  const custom = process.env.PIGUI_CODEX_CMD;
  const base = custom && custom.trim() ? splitCommandLine(custom.trim()) : [process.platform === "win32" ? "codex.cmd" : "codex"];
  const args = base.slice();
  const review = hub.mode === "review";
  const extra = [];
  if (state.threadId) {
    extra.push("exec", "resume", state.threadId, "--json", "--skip-git-repo-check");
    if (review) extra.push("-c", 'sandbox_mode="read-only"');
  } else {
    extra.push("exec", "--json", "--skip-git-repo-check");
    if (review) extra.push("--sandbox", "read-only");
  }
  if (hub.model) extra.push("--model", String(hub.model));
  extra.push(promptText);
  let env;
  if (hub.rt && hub.rt.workspaceId) {
    if (!state.codexHome) state.codexHome = writeCodexRtHome(hub);
    if (state.codexHome) env = { CODEX_HOME: state.codexHome };
  }
  return {
    cmd: args[0],
    args: args.slice(1).concat(extra),
    env,
    shell: process.platform === "win32" && !(custom && custom.trim()),
  };
}

function codexOnEvent(hub, ev, ctx, stream, state) {
  if (!ev || typeof ev !== "object") return;
  const t = ev.type;
  if (t === "thread.started" || t === "thread_started") {
    const tid = ev.thread_id || ev.threadId;
    if (tid) state.threadId = tid;
    return;
  }
  if (t === "item.delta" || t === "agent_message_delta" || t === "message.delta" || t === "response.output_text.delta") {
    stream.delta(ev.delta || ev.text || "");
    return;
  }
  if (t === "item.completed" || t === "item.complete") {
    const item = ev.item || {};
    const itype = item.type || item.item_type || "";
    if (itype === "agent_message" || itype === "assistant_message" || itype === "message") {
      if (item.text) stream.delta(item.text);
      else if (item.content) stream.delta(extractMessageText(item.content));
      return;
    }
    if (itype === "command_execution" || itype === "tool_call") {
      const callId = item.id || item.call_id || "tc-" + ++state.toolSeq;
      const toolName = item.name || "command";
      hubBroadcast(hub, {
        type: "tool_execution_start",
        toolCallId: callId,
        toolName,
        args: item.command ? { command: item.command } : (item.arguments || {}),
      });
      hubBroadcast(hub, {
        type: "tool_execution_end",
        toolCallId: callId,
        toolName,
        result: { content: [{ type: "text", text: String(item.output != null ? item.output : item.aggregated_output != null ? item.aggregated_output : "") }] },
        isError: typeof item.exit_code === "number" && item.exit_code !== 0,
      });
      return;
    }
    return;
  }
  if (t === "turn.completed" || t === "turn_completed") {
    const asst = stream.end();
    if (asst) appendSessionMessage(hub.sessionPath, asst);
    return;
  }
  if (t === "turn.failed" || t === "error") {
    const msg =
      (ev.error && (ev.error.message || ev.error)) || ev.message || ev.error || "codex error";
    stream.delta("\n[codex error] " + String(msg));
    return;
  }
  /* 透传 pi 兼容事件（message_start/update/end、tool_execution_*、agent_settled 等） */
  if (
    t === "message_start" ||
    t === "message_update" ||
    t === "message_end" ||
    t === "tool_execution_start" ||
    t === "tool_execution_end" ||
    t === "agent_start" ||
    t === "agent_end" ||
    t === "agent_settled"
  ) {
    piRunnerHandleLine(hub, JSON.stringify(ev));
    return;
  }
}

function createCodexRunner(hub, opts) {
  const runner = createTurnBasedRunner("codex", hub, opts, {
    buildCommand: buildCodexCmd,
    onEvent: codexOnEvent,
  });
  return runner;
}

/* ---------------- AntigravityRunner（agy -p --output-format json，按轮 spawn） ---------------- */

function buildAgyCmd(hub, opts, promptText, state) {
  const custom = process.env.PIGUI_AGY_CMD;
  const base = custom && custom.trim() ? splitCommandLine(custom.trim()) : [process.platform === "win32" ? "agy.exe" : "agy"];
  const args = base.slice();
  const extra = ["--output-format", "json"];
  if (hub.model) extra.push("--model", String(hub.model));
  if (hub.thinkingLevel) {
    const m = { off: "low", minimal: "low", low: "low", medium: "medium", high: "high", xhigh: "xhigh", max: "max" };
    extra.push("--effort", m[String(hub.thinkingLevel).toLowerCase()] || String(hub.thinkingLevel));
  }
  if (hub.mode === "review") {
    extra.push("--mode", "plan");
    extra.push("--sandbox");
  }
  if (state.threadId) extra.push("--conversation", state.threadId);
  extra.push("-p", promptText);
  return { cmd: args[0], args: args.slice(1).concat(extra), shell: false };
}

function agyOnEvent(hub, ev, ctx, stream, state) {
  if (!ev || typeof ev !== "object") return;
  if (Array.isArray(ev)) {
    for (const item of ev) agyOnEvent(hub, item, ctx, stream, state);
    return;
  }
  const t = ev.type;
  if (ev.conversationId || ev.conversation_id) {
    state.threadId = ev.conversationId || ev.conversation_id;
  }
  if (t === "message.delta" || t === "text_delta" || t === "item.delta") {
    stream.delta(ev.delta || ev.text || "");
    return;
  }
  if (t === "tool_call" || t === "tool.started") {
    hubBroadcast(hub, {
      type: "tool_execution_start",
      toolCallId: ev.id || "tc-" + ++state.toolSeq,
      toolName: ev.name || ev.tool || "tool",
      args: ev.args || ev.arguments || {},
    });
    return;
  }
  if (t === "tool_result" || t === "tool.completed") {
    hubBroadcast(hub, {
      type: "tool_execution_end",
      toolCallId: ev.id || "tc-" + ++state.toolSeq,
      toolName: ev.tool || ev.name || "tool",
      result: { content: [{ type: "text", text: String(ev.output != null ? ev.output : ev.result != null ? ev.result : "") }] },
      isError: !!ev.isError || !!ev.error,
    });
    return;
  }
  if (t === "turn.completed" || t === "done" || t === "agent_end") {
    const asst = stream.end();
    if (asst) appendSessionMessage(hub.sessionPath, asst);
    return;
  }
  if (t === "error") {
    stream.delta("\n[antigravity error] " + String(ev.message || ev.error || "unknown"));
    return;
  }
  /* 单对象/最终结果形态：{text|response|content} 或 {message:{role,content}} */
  if (typeof ev.text === "string") {
    stream.delta(ev.text);
    return;
  }
  if (typeof ev.response === "string") {
    stream.delta(ev.response);
    return;
  }
  if (ev.message && typeof ev.message === "object") {
    if (ev.message.role === "assistant" || ev.message.role === "model") {
      const txt = extractMessageText(ev.message.content);
      if (txt) stream.delta(txt);
    }
    return;
  }
  if (Array.isArray(ev.tool_calls)) {
    for (const tc of ev.tool_calls) {
      hubBroadcast(hub, {
        type: "tool_execution_start",
        toolCallId: tc.id || "tc-" + ++state.toolSeq,
        toolName: tc.name || "tool",
        args: tc.arguments || tc.args || {},
      });
      hubBroadcast(hub, {
        type: "tool_execution_end",
        toolCallId: tc.id || "tc-" + state.toolSeq,
        toolName: tc.name || "tool",
        result: { content: [{ type: "text", text: String(tc.output || tc.result || "") }] },
        isError: !!tc.isError,
      });
    }
    return;
  }
  if (
    t === "message_start" ||
    t === "message_update" ||
    t === "message_end" ||
    t === "tool_execution_start" ||
    t === "tool_execution_end" ||
    t === "agent_start" ||
    t === "agent_end" ||
    t === "agent_settled"
  ) {
    piRunnerHandleLine(hub, JSON.stringify(ev));
  }
}

function createAntigravityRunner(hub, opts) {
  return createTurnBasedRunner("antigravity", hub, opts, {
    buildCommand: buildAgyCmd,
    onEvent: agyOnEvent,
  });
}

/* ---------------- AcpRunner（hermes acp，长驻 JSON-RPC 2.0 进程） ---------------- */

function createAcpRunner(hub, opts) {
  const stream = createStreamState(hub);
  const state = {
    child: null,
    sessionId: null,
    nextId: 1,
    pending: new Map(),
    ready: false,
    suppressHistory: false,
    turnActive: false,
    turnReq: null,
    queued: [],
    buf: "",
    toolSeq: 0,
  };

  function sendMsg(obj) {
    if (!state.child || !state.child.stdin || !state.child.stdin.writable) return false;
    try {
      state.child.stdin.write(JSON.stringify(obj) + "\n");
      return true;
    } catch (e) {
      return false;
    }
  }

  function rpc(method, params, onResult) {
    const id = state.nextId++;
    if (onResult) state.pending.set(id, onResult);
    sendMsg({ jsonrpc: "2.0", id, method, params: params || {} });
  }

  function finishAcpTurn(stopReason) {
    if (!state.turnActive) return;
    state.turnActive = false;
    const asst = stream.end();
    if (asst) appendSessionMessage(hub.sessionPath, asst);
    hubBroadcast(hub, { type: "agent_settled", aborted: stopReason === "cancelled", stopReason: stopReason || "end" });
    state.turnReq = null;
    /* 处理排队中的 prompt */
    if (state.queued.length > 0) {
      const next = state.queued.shift();
      sendPrompt(next);
    } else if (hub.subscribers.size === 0) {
      hubScheduleIdle(hub);
    }
  }

  function sendPrompt(req) {
    const text = typeof req.message === "string" ? req.message : "";
    runnerRespond(hub, req, { disposition: "started" });
    runnerEmitUserMessage(hub, text);
    appendSessionMessage(hub.sessionPath, { role: "user", content: [{ type: "text", text }] });
    hubBroadcast(hub, { type: "agent_start" });
    state.turnActive = true;
    state.turnReq = req;
    const decorated = decoratePrompt(hub, text);
    rpc("session/prompt", { sessionId: state.sessionId, prompt: [{ type: "text", text: decorated }] }, (resp) => {
      if (resp && resp.error) {
        stream.delta("\n[hermes error] " + (resp.error.message || JSON.stringify(resp.error)));
        finishAcpTurn("error");
        return;
      }
      const stopReason = resp && resp.result && resp.result.stopReason;
      finishAcpTurn(stopReason || "end");
    });
  }

  function handleAcpUpdate(params) {
    if (state.suppressHistory) return;
    const p = params || {};
    const upd = p.update || p;
    const kind = upd.sessionUpdate || upd.type || "";
    if (kind === "agent_message_chunk" || kind === "agent_message" || kind === "message_chunk") {
      const content = upd.content || upd;
      const txt = extractMessageText(content) || content.text || "";
      if (txt) stream.delta(txt);
      return;
    }
    if (kind === "agent_thought_chunk" || kind === "thought") {
      return; /* 思考块可按需扩展；当前统一忽略 */
    }
    if (kind === "tool_call") {
      const callId = upd.toolCallId || upd.id || "tc-" + ++state.toolSeq;
      const toolName = upd.title || upd.name || upd.kind || "tool";
      hubBroadcast(hub, {
        type: "tool_execution_start",
        toolCallId: callId,
        toolName,
        args: upd.rawInput || upd.input || upd.args || {},
      });
      return;
    }
    if (kind === "tool_call_update" || kind === "tool_result") {
      const callId = upd.toolCallId || upd.id || "tc-" + state.toolSeq;
      const toolName = upd.title || upd.name || "tool";
      hubBroadcast(hub, {
        type: "tool_execution_end",
        toolCallId: callId,
        toolName,
        result: { content: [{ type: "text", text: String(upd.rawOutput != null ? upd.rawOutput : upd.output != null ? upd.output : "") }] },
        isError: upd.status === "error" || !!upd.isError,
      });
      return;
    }
  }

  function handleLine(line) {
    const trimmed = String(line || "").trim();
    if (!trimmed) return;
    let msg;
    try {
      msg = JSON.parse(trimmed);
    } catch (e) {
      return;
    }
    if (!msg || typeof msg !== "object") return;
    /* 响应（有 id 且 result/error） */
    if (msg.id !== undefined && (msg.result !== undefined || msg.error !== undefined) && msg.method === undefined) {
      const cb = state.pending.get(msg.id);
      if (cb) {
        state.pending.delete(msg.id);
        cb(msg);
      }
      return;
    }
    /* 服务端发起的请求（有 id + method） */
    if (msg.id !== undefined && msg.method !== undefined) {
      if (msg.method === "session/request_permission") {
        /* review 模式：默认拒绝，仅显式只读类工具放行（避免未知/本地化标题误判为只读） */
        let outcome = "allow_once";
        if (hub.mode === "review") {
          const tc = (msg.params && msg.params.toolCall) || {};
          const kind = String(tc.kind || "").trim().toLowerCase();
          const title = String(tc.title || tc.name || tc.toolCallId || "").toLowerCase();
          const readKinds = new Set(["read", "search", "think"]);
          if (kind) {
            outcome = readKinds.has(kind) ? "allow_once" : "reject_once";
          } else {
            const readonlyTitle = /(read|view|cat|list|grep|search|find|stat|show|open_file|get_)/;
            const writeTitle = /(write|edit|delete|remove|create|mkdir|exec|run|shell|bash|command|terminal|apply|patch|move|rename|upload|chmod|network|fetch)/;
            outcome = readonlyTitle.test(title) && !writeTitle.test(title) ? "allow_once" : "reject_once";
          }
        }
        sendMsg({ jsonrpc: "2.0", id: msg.id, result: { outcome: { outcome } } });
      } else {
        sendMsg({ jsonrpc: "2.0", id: msg.id, result: {} });
      }
      return;
    }
    /* 通知 */
    if (msg.method === "session/update") {
      handleAcpUpdate(msg.params);
      return;
    }
    if (msg.method === "session/load" || msg.method === "session/resume") {
      /* 历史回放阶段：屏蔽重复更新（在响应回调里解除） */
      return;
    }
  }

  function markReadyAndFlush() {
    if (hub.exited) return;
    hub.starting = false;
    const waiting = hub.pendingSubscribers.slice();
    hub.pendingSubscribers = [];
    for (const s of waiting) {
      if (s.conn.closed) continue;
      hub.subscribers.add(s);
      hubCompleteSubscribe(hub, s);
    }
    const inputs = hub.pendingInputs.slice();
    hub.pendingInputs = [];
    for (const line of inputs) hubWriteStdin(hub, line);
    if (hub.subscribers.size === 0) hubScheduleIdle(hub);
  }

  const runner = {
    kind: "hermes",
    start() {
      ensureSessionHeader(hub.sessionPath, "hermes", hub.cwd);
      const custom = process.env.PIGUI_HERMES_CMD;
      const base = custom && custom.trim() ? splitCommandLine(custom.trim()) : [process.platform === "win32" ? "hermes.cmd" : "hermes"];
      const args = base.slice(1).concat(["acp"]);
      let child;
      try {
        child = spawn(base[0], args, {
          cwd: hub.cwd,
          env: spawnSpecEnv(null, runtimeEnvForHub(hub)),
          shell: process.platform === "win32" && !(custom && custom.trim()),
          windowsHide: true,
          stdio: ["pipe", "pipe", "pipe"],
        });
      } catch (e) {
        logLine("hermes spawn failed: " + (e && e.message ? e.message : String(e)));
        markReadyAndFlush();
        return;
      }
      state.child = child;
      hub.child = child;
      logLine(`subscribe cwd=${hub.cwd} session=${hub.sessionPath || ""} agentKind=hermes cmd=${base[0]}`);

      child.on("error", (err) => {
        logLine("hermes spawn error: " + (err && err.message ? err.message : String(err)));
        if (hub.exited) return;
        hub.finishExit(-1);
      });

      child.on("spawn", () => {
        if (hub.exited) return;
        markReadyAndFlush();
        rpc("initialize", { protocolVersion: 1, clientCapabilities: {} }, (resp) => {
          const rtEnv = runtimeEnvForHub(hub);
          const mcpServers = [];
          if (hub.rt && hub.rt.workspaceId && rtEnv.PIGUI_RT_HELPER) {
            const envArr = [
              { name: "PIGUI_RT_WORKSPACE_ID", value: hub.rt.workspaceId },
              { name: "PIGUI_RT_HUB_HOST", value: hub.rt.host || "127.0.0.1" },
              { name: "PIGUI_RT_HUB_PORT", value: String(hub.rt.port || "") },
              { name: "PIGUI_RT_HUB_TOKEN", value: hub.rt.rtToken || hub.rt.token || "" },
            ];
            mcpServers.push({
              name: "pigui-rt",
              command: process.execPath,
              args: [rtEnv.PIGUI_RT_HELPER, "mcp"],
              env: envArr,
            });
          }
          rpc("session/new", { cwd: hub.cwd, mcpServers }, (r2) => {
            if (r2 && r2.result && r2.result.sessionId) {
              state.sessionId = r2.result.sessionId;
            } else {
              state.sessionId = "acp-session";
            }
            state.ready = true;
            if (state.queued.length > 0 && !state.turnActive) {
              const next = state.queued.shift();
              sendPrompt(next);
            }
          });
        });
      });

      child.stdout.setEncoding("utf8");
      child.stdout.on("data", (chunk) => {
        state.buf += chunk;
        let idx;
        while ((idx = state.buf.indexOf("\n")) >= 0) {
          const line = state.buf.slice(0, idx);
          state.buf = state.buf.slice(idx + 1);
          handleLine(line);
        }
      });
      child.stderr.setEncoding("utf8");
      child.stderr.on("data", (chunk) => {
        hub.stderrTail = (hub.stderrTail + String(chunk)).slice(-1024);
      });
      child.on("exit", (code) => {
        hub.exitCode = typeof code === "number" ? code : -1;
      });
      child.on("close", (code) => {
        if (state.buf.trim()) handleLine(state.buf);
        state.buf = "";
        hub.finishExit(typeof code === "number" ? code : hub.exitCode);
      });
    },
    sendInput(line) {
      let req;
      try {
        req = JSON.parse(line);
      } catch (e) {
        return false;
      }
      if (!req || typeof req !== "object") return false;
      const t = req.type;
      if (t === "prompt" || t === "steer" || t === "follow_up") {
        if (!state.ready || !state.sessionId || state.turnActive) {
          state.queued.push(req);
          return true;
        }
        sendPrompt(req);
        return true;
      }
      if (t === "abort") {
        state.queued.length = 0;
        if (state.sessionId) {
          rpc("session/cancel", { sessionId: state.sessionId });
        }
        finishAcpTurn("cancelled");
        runnerRespond(hub, req, {});
        return true;
      }
      if (t === "get_state") {
        runnerRespond(hub, req, {
          sessionFile: hub.sessionPath || null,
          sessionId: state.sessionId || agentKindSessionId(hub),
          isStreaming: state.turnActive,
          messageCount: 0,
        });
        return true;
      }
      if (t === "get_messages") {
        runnerRespond(hub, req, { messages: [] });
        return true;
      }
      runnerRespond(hub, req, {});
      return true;
    },
    stop(timeoutMs) {
      return stopChildProcess(state.child, timeoutMs);
    },
    handleLine(line) {
      handleLine(line);
    },
  };
  return runner;
}

function autoSessionPathFor(cwd, agentKind) {
  const root = sessionsRoot();
  const proj = path.basename(String(cwd || "project").replace(/[\\/]+$/, "")) || "project";
  const safeProj = proj.replace(/[^A-Za-z0-9._-]/g, "_") || "project";
  const dir = path.join(root, safeProj);
  fs.mkdirSync(dir, { recursive: true });
  const stamp = new Date().toISOString().replace(/[:.]/g, "-") + "-" + crypto.randomBytes(3).toString("hex");
  const sp = path.join(dir, "dispatch-" + stamp + ".jsonl");
  ensureSessionHeader(sp, agentKind, cwd);
  return sp;
}

function handleSubscribe(conn, req, leftover) {
  const agentKind =
    typeof req.agentKind === "string" && KNOWN_RUNNER_KINDS.includes(req.agentKind.trim())
      ? req.agentKind.trim()
      : "pi";
  const mode = req.mode === "review" ? "review" : "edit";
  const modeProvided = req.mode === "review" || req.mode === "edit";
  const origin =
    req.origin && typeof req.origin === "object"
      ? {
          clientKind: typeof req.origin.clientKind === "string" ? req.origin.clientKind : undefined,
          caller: typeof req.origin.caller === "string" ? req.origin.caller : undefined,
          depth: Number.isFinite(Number(req.origin.depth))
            ? Math.max(0, Math.floor(Number(req.origin.depth)))
            : 0,
        }
      : null;

  let cwd = req.cwd;
  let cwdMissing = !cwd || !fs.existsSync(cwd) || !fs.statSync(cwd).isDirectory();
  let tempCwd = null;
  const hasWorkspace = !!(req.workspace && typeof req.workspace === "object");
  if (cwdMissing) {
    /* 跨机路径不可用时，若携带只读回源 workspace，则落到远端临时工作目录。 */
    if (hasWorkspace) {
      try {
        cwd = fs.mkdtempSync(path.join(os.tmpdir(), "pigui-agent-cwd-"));
        tempCwd = cwd;
        cwdMissing = false;
      } catch (e) {
        /* ignore */
      }
    }
    if (cwdMissing) {
      conn.sendJson({
        type: "__hub",
        op: "hello",
        ok: false,
        error: "remote cwd does not exist: " + (req.cwd || ""),
      });
      conn.end();
      return;
    }
  }

  const rawSession = req.sessionPath;
  let sessionPath =
    typeof rawSession === "string" && rawSession.trim() ? rawSession.trim() : null;
  if (!sessionPath && req.autoSession === true) {
    sessionPath = autoSessionPathFor(cwd, agentKind);
  } else if (sessionPath && req.autoSession === true) {
    ensureSessionHeader(sessionPath, agentKind, cwd);
  }

  const fromSeq = Number.isFinite(Number(req.fromSeq)) ? Math.max(0, Math.floor(Number(req.fromSeq))) : 0;
  const clientId =
    typeof req.clientId === "string" && req.clientId.trim()
      ? req.clientId.trim()
      : "client-" + crypto.randomBytes(6).toString("hex");
  const key = sessionPath ? normalizeSessionKey(sessionPath) : "ephemeral:" + ++ephemeralSeq;

  /* Hub 侧根据父会话 delegateToken 强制维护真实调用链深度（不信任客户端自报值）。 */
  if (origin && req.origin && typeof req.origin.delegateToken === "string") {
    const tk = req.origin.delegateToken;
    if (delegateTokens.has(tk)) {
      const parentDepth = delegateTokens.get(tk);
      origin.depth = Math.max(origin.depth, parentDepth + 1);
    } else {
      conn.sendJson({
        type: "__hub",
        op: "hello",
        ok: false,
        error: "invalid delegate token",
        code: "INVALID_DELEGATE_TOKEN",
      });
      conn.end();
      return;
    }
  }
  const model = typeof req.model === "string" && req.model.trim() ? req.model.trim() : "";
  const thinkingLevel =
    typeof req.thinkingLevel === "string" && req.thinkingLevel.trim() ? req.thinkingLevel.trim() : "";
  const subscribeOpts = { agentKind, mode, origin, model, thinkingLevel };
  if (tempCwd) subscribeOpts.tempCwd = tempCwd;

  if (origin && origin.depth > MAX_DISPATCH_DEPTH) {
    conn.sendJson({
      type: "__hub",
      op: "hello",
      ok: false,
      error: "dispatch depth exceeded (depth=" + origin.depth + " > max=" + MAX_DISPATCH_DEPTH + ")",
      code: "DEPTH_EXCEEDED",
    });
    conn.end();
    return;
  }

  /* 请求了非 Pi 后端但本机不可用时快速失败，不静默降级为 pi。 */
  if (agentKind !== "pi") {
    const probe = probeRunner(agentKind);
    if (!probe || !probe.available) {
      conn.sendJson({
        type: "__hub",
        op: "hello",
        ok: false,
        error: "runner not available for agentKind=" + agentKind,
      });
      conn.end();
      return;
    }
  }

  /* FR7.1：review 派发携带 workspace 时，必须确认远端能访问相同 commit 仓库（本地同 commit 或 rt 回源）。 */
  const workspace =
    req.workspace && typeof req.workspace === "object"
      ? {
          workspaceId: typeof req.workspace.workspaceId === "string" ? req.workspace.workspaceId : "",
          commit: typeof req.workspace.commit === "string" ? req.workspace.commit : "",
          treeDigest: typeof req.workspace.treeDigest === "string" ? req.workspace.treeDigest : "",
          rootLabel: typeof req.workspace.rootLabel === "string" ? req.workspace.rootLabel : "",
        }
      : null;
  const repoAccess = req.repoAccess === "local" || req.repoAccess === "rt" || req.repoAccess === "auto"
    ? req.repoAccess
    : "auto";
  if (mode === "review" && req.viaRelay && !workspace) {
    conn.sendJson({
      type: "__hub",
      op: "hello",
      ok: false,
      error: "remote review requires same-commit repo or rt backsource access",
      code: "REPO_NOT_AVAILABLE",
    });
    conn.end();
    return;
  }
  if (mode === "review" && workspace) {
    const check = verifyReviewRepo(cwd, workspace, repoAccess);
    if (!check.ok) {
      conn.sendJson({
        type: "__hub",
        op: "hello",
        ok: false,
        error: check.code === "REPO_NOT_AVAILABLE"
          ? "remote review requires same-commit repo or rt backsource access"
          : "remote review repo commit/treeDigest mismatch",
        code: check.code,
      });
      conn.end();
      return;
    }
    subscribeOpts.workspace = workspace;
    subscribeOpts.repoAccess = repoAccess;
    subscribeOpts.useRt = !!check.useRt;
  } else if (workspace) {
    subscribeOpts.workspace = workspace;
    subscribeOpts.repoAccess = repoAccess;
    subscribeOpts.useRt = repoAccess === "rt";
  }

  /* 远端回源桥信息（仅当 workspace 与 rt 启用时）：供远端 Runner 回调源 Hub 的 rt_ls/rt_read。 */
  if (workspace && workspace.workspaceId && req.rt && typeof req.rt === "object") {
    if (req.rt.workspaceId === workspace.workspaceId) {
      subscribeOpts.rt = {
        workspaceId: workspace.workspaceId,
        host: typeof req.rt.host === "string" ? req.rt.host : "127.0.0.1",
        port: Number.isFinite(Number(req.rt.port)) ? Number(req.rt.port) : 0,
        rtToken: typeof req.rt.rtToken === "string" ? req.rt.rtToken : "",
        token: typeof req.rt.token === "string" ? req.rt.token : "",
      };
    }
  }

  const blockedHub = hubFindBlockedForKey(key);
  if (blockedHub) {
    conn.sendJson({
      type: "__hub",
      op: "hello",
      ok: false,
      error: blockedHub.stuck
        ? "previous pi process for this session did not exit; retry or restart agent"
        : "session is currently stopping; please retry shortly",
    });
    conn.end();
    return;
  }
  let hub = hubs.get(key);
  if (!hub || hub.exited) {
    hub = hubSpawn(key, cwd, sessionPath, subscribeOpts);
    if (!hub) {
      conn.sendJson({
        type: "__hub",
        op: "hello",
        ok: false,
        error: "runner not available for agentKind=" + agentKind,
      });
      conn.end();
      return;
    }
  } else {
    if (subscribeOpts.origin) hub.origin = subscribeOpts.origin;
    if (modeProvided) hub.mode = mode;
    if (subscribeOpts.model) hub.model = subscribeOpts.model;
    if (subscribeOpts.thinkingLevel) hub.thinkingLevel = subscribeOpts.thinkingLevel;
    if (subscribeOpts.rt && !hub.rt) hub.rt = subscribeOpts.rt;
    logLine(`subscribe reuse cwd=${cwd} session=${sessionPath || ""} subscribers=${hub.subscribers.size}`);
  }
  if (hub.idleTimer) {
    clearTimeout(hub.idleTimer);
    hub.idleTimer = null;
  }

  const sub = {
    conn,
    clientId,
    fromSeq,
    origin: subscribeOpts.origin || null,
    ready: false,
    inBuf: "",
    leftover: leftover || "",
  };

  conn.onClose = () => hubRemoveSubscriber(hub, sub);
  const subDecoder = new StringDecoder("utf8");
  conn.onData = (chunk) => {
    const text = subDecoder.write(chunk);
    if (!sub.ready) {
      sub.leftover += text;
      return;
    }
    sub.inBuf += text;
    let idx;
    while (!conn.closed && (idx = sub.inBuf.indexOf("\n")) >= 0) {
      const line = sub.inBuf.slice(0, idx);
      sub.inBuf = sub.inBuf.slice(idx + 1);
      hubHandleClientLine(hub, sub, line);
    }
  };

  if (hub.starting) {
    hub.pendingSubscribers.push(sub);
  } else {
    hub.subscribers.add(sub);
    hubCompleteSubscribe(hub, sub);
  }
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

/* ==================== 1 跳网关中继（读取本机 hosts.json，代理手机/WASM 管理多台已登记远端主机） ==================== */

function hostsConfigPath() {
  const env = process.env.PIGUI_REMOTE_HOSTS;
  if (env && String(env).trim()) return path.resolve(expandHome(String(env).trim()));
  if (process.platform === "win32") {
    const base = process.env.LOCALAPPDATA || path.join(os.homedir(), "AppData", "Local");
    return path.join(base, "piGui", "hosts.json");
  }
  if (process.platform === "darwin") {
    return path.join(os.homedir(), "Library", "Application Support", "piGui", "hosts.json");
  }
  const xdg = process.env.XDG_DATA_HOME || path.join(os.homedir(), ".local", "share");
  return path.join(xdg, "piGui", "hosts.json");
}

function hostNetAddr(host) {
  const s = String(host || "").trim();
  const at = s.lastIndexOf("@");
  return at >= 0 && at + 1 < s.length ? s.slice(at + 1) : s;
}

function isSelfHostPort(host, port) {
  if (port !== PORT) return false;
  const h = hostNetAddr(host).toLowerCase();
  if (!h || h === "127.0.0.1" || h === "localhost" || h === "::1") return true;
  if (h === os.hostname().toLowerCase()) return true;
  try {
    const ifs = os.networkInterfaces();
    for (const name of Object.keys(ifs)) {
      for (const info of ifs[name] || []) {
        if (info && info.address && info.address.toLowerCase() === h) return true;
      }
    }
  } catch (e) {
    /* ignore */
  }
  return false;
}

function loadRegisteredHosts() {
  const p = hostsConfigPath();
  let text = "";
  try {
    text = fs.readFileSync(p, "utf8");
  } catch (e) {
    return [];
  }
  let root;
  try {
    root = JSON.parse(text);
  } catch (e) {
    return [];
  }
  const arr = Array.isArray(root) ? root : root && Array.isArray(root.hosts) ? root.hosts : [];
  const out = [];
  const seen = new Set();
  for (const item of arr) {
    if (!item || typeof item !== "object") continue;
    const rawHost = String(item.host || "").trim();
    if (!rawHost) continue;
    const netHost = hostNetAddr(rawHost);
    const port = parseInt(item.port, 10) > 0 ? parseInt(item.port, 10) : 8765;
    const name = String(item.name || rawHost).trim();
    const token = String(item.token || "");
    if (!name || seen.has(name)) continue;
    if (isSelfHostPort(netHost, port)) continue;
    seen.add(name);
    out.push({ name, host: netHost, port, token });
  }
  return out;
}

function findRegisteredHost(hostId) {
  const target = String(hostId || "").trim();
  if (!target) return null;
  for (const h of loadRegisteredHosts()) {
    if (h.name === target) return h;
  }
  return null;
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
    const master = crypto
      .createHmac("sha256", SECURE_MASTER_LABEL)
      .update(String(hostCfg.token || ""), "utf8")
      .digest();

    const up = {
      onData: null,
      onClose: null,
      sendPlain: null,
      sendJson: null,
      close: null,
    };

    const timer = setTimeout(() => {
      fail("connect timeout");
    }, timeoutMs || 5000);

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
        if (!sendChunk(data.subarray(off, Math.min(off + SECURE_CHUNK_SIZE, data.length)))) {
          return false;
        }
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
        if (!/^HTTP\/1\.[01] 101\b/i.test(headText)) {
          return fail("upstream ws upgrade failed");
        }
        const expectedAccept = crypto
          .createHash("sha1")
          .update(wsKey + WS_GUID)
          .digest("base64");
        if (!headText.includes(expectedAccept)) {
          return fail("upstream ws accept mismatch");
        }
        upgraded = true;
        sock.write(wsEncodeClientFrame(0x1, Buffer.from("PIGUI2 " + cnonce, "utf8")));
      }
      processServerFrames();
    });

    sock.on("error", (err) => fail(err && err.message ? err.message : String(err)));
    sock.on("close", () => emitClose("upstream disconnected"));
  });
}

function upstreamRequest(hostCfg, reqObj, timeoutMs) {
  return new Promise((resolve, reject) => {
    let up = null;
    let done = false;
    let buf = Buffer.alloc(0);
    const timer = setTimeout(() => {
      if (done) return;
      done = true;
      if (up) up.close();
      reject(new Error("upstream request timeout"));
    }, timeoutMs || 5000);

    function finish(err, val) {
      if (done) return;
      done = true;
      clearTimeout(timer);
      if (up) up.close();
      if (err) reject(err);
      else resolve(val);
    }

    connectUpstream(hostCfg, timeoutMs || 5000)
      .then((client) => {
        if (done) {
          client.close();
          return;
        }
        up = client;
        up.onData = (chunk) => {
          /* 大响应可能被拆成多个 4MB 加密帧，必须先按字节拼接再按 UTF-8 解码，
           * 否则多字节字符正好跨帧时会被破坏。 */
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

function handleRelaySubscribe(conn, hostCfg, req, leftover) {
  let up = null;
  let pendingClientBuf = leftover || "";
  const clientDecoder = new StringDecoder("utf8");
  logLine(`relay subscribe host=${hostCfg.name} (${hostCfg.host}:${hostCfg.port}) session=${req.sessionPath || "(new)"}`);

  conn.onData = (chunk) => {
    if (up) {
      up.sendPlain(chunk);
    } else {
      pendingClientBuf += clientDecoder.write(chunk);
    }
  };
  conn.onClose = () => {
    if (up) {
      const u = up;
      up = null;
      u.close();
    }
  };

  connectUpstream(hostCfg, 8000)
    .then((client) => {
      if (conn.closed) {
        client.close();
        return;
      }
      up = client;
      up.onData = (chunk) => {
        if (!conn.closed) conn.send(chunk);
      };
      up.onClose = () => {
        up = null;
        if (!conn.closed) conn.end();
      };
      const fwd = {
        type: "__agent",
        action: "subscribe",
        cwd: req.cwd || "",
        fromSeq: req.fromSeq || 0,
        clientId: req.clientId || "",
      };
      if (req.sessionPath) fwd.sessionPath = req.sessionPath;
      if (req.agentKind) fwd.agentKind = req.agentKind;
      if (req.mode === "review" || req.mode === "edit") fwd.mode = req.mode;
      if (req.origin && typeof req.origin === "object") fwd.origin = req.origin;
      if (req.workspace && typeof req.workspace === "object") fwd.workspace = req.workspace;
      if (req.repoAccess === "local" || req.repoAccess === "rt" || req.repoAccess === "auto") fwd.repoAccess = req.repoAccess;
      if (req.rt && typeof req.rt === "object") fwd.rt = req.rt;
      if (req.model) fwd.model = req.model;
      if (req.thinkingLevel) fwd.thinkingLevel = req.thinkingLevel;
      fwd.viaRelay = true;
      up.sendJson(fwd);
      if (pendingClientBuf) {
        up.sendPlain(pendingClientBuf);
        pendingClientBuf = "";
      }
    })
    .catch((err) => {
      if (!conn.closed) {
        conn.sendJson({
          type: "__hub",
          op: "hello",
          ok: false,
          error: `relay connect ${hostCfg.name} failed: ${err && err.message ? err.message : String(err)}`,
        });
        conn.end();
      }
    });
}

function isLoopbackAddr(addr) {
  const a = String(addr || "").trim().toLowerCase();
  return a === "127.0.0.1" || a === "::1" || a === "::ffff:127.0.0.1";
}

function gracefulShutdown(reason) {
  logLine("shutdown: " + String(reason || "requested"));
  try {
    for (const hub of hubs.values()) {
      hub.exited = true;
      if (hub.idleTimer) {
        clearTimeout(hub.idleTimer);
        hub.idleTimer = null;
      }
      for (const sub of hub.subscribers) {
        try {
          sub.conn.end();
        } catch (e) {
          /* ignore */
        }
      }
      hub.subscribers.clear();
      try {
        if (hub.child && hub.child.exitCode === null && !hub.child.killed) hub.child.kill();
      } catch (e) {
        /* ignore */
      }
    }
    hubs.clear();
  } catch (e) {
    /* ignore */
  }
  if (mdnsSocket) {
    try {
      mdnsSocket.close();
    } catch (e) {
      /* ignore */
    }
    mdnsSocket = null;
  }
  try {
    server.close(() => process.exit(0));
  } catch (e) {
    process.exit(0);
  }
  const force = setTimeout(() => process.exit(0), 400);
  if (force.unref) force.unref();
}

/* ==================== 群组功能最小可执行版本（Group MVP-0） ==================== */

const GROUP_MSG_MAX_BYTES = 128 * 1024;
const GROUP_SUMMARY_RECENT = 12;
const GROUPS_MAP = new Map(); /* groupId -> group state */

function groupsDir() {
  const env = process.env.PIGUI_AGENT_GROUPS_DIR;
  if (env && String(env).trim()) return path.resolve(expandHome(String(env).trim()));
  return path.join(agentHome(), ".pi", "agent", "groups");
}

function groupDir(groupId) {
  const safe = String(groupId || "").replace(/[^A-Za-z0-9._-]/g, "_");
  return path.join(groupsDir(), safe);
}

function groupAtomicWriteJson(filePath, obj) {
  try {
    fs.mkdirSync(path.dirname(filePath), { recursive: true });
    const tmp = filePath + ".tmp." + process.pid + "." + crypto.randomBytes(3).toString("hex");
    fs.writeFileSync(tmp, JSON.stringify(obj, null, 2), "utf8");
    try {
      fs.renameSync(tmp, filePath);
    } catch (e) {
      try {
        fs.rmSync(filePath, { force: true });
      } catch (e2) {
        /* ignore */
      }
      fs.renameSync(tmp, filePath);
    }
    return true;
  } catch (e) {
    logLine("group persist failed " + filePath + ": " + (e && e.message ? e.message : e));
    return false;
  }
}

function groupSerialize(g) {
  const o = {
    version: 1,
    groupId: g.groupId,
    name: g.name,
    cwd: g.cwd,
    state: g.state,
    lastGseq: g.lastGseq,
    createdAt: g.createdAt,
    updatedAt: g.updatedAt,
    policy: g.policy,
    budgetUsed: g.budgetUsed,
    members: g.members.map((m) => Object.assign({}, m)),
  };
  if (g.restartReason) o.restartReason = g.restartReason;
  if (g.pendingGate) o.pendingGate = g.pendingGate;
  return o;
}

function groupSave(g) {
  if (!g) return false;
  g.updatedAt = Date.now();
  return groupAtomicWriteJson(path.join(groupDir(g.groupId), "group.json"), groupSerialize(g));
}

function groupMessagesPath(groupId) {
  return path.join(groupDir(groupId), "messages.jsonl");
}

function groupAppendMessageFile(groupId, msg) {
  try {
    const p = groupMessagesPath(groupId);
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.appendFileSync(p, JSON.stringify(msg) + "\n", "utf8");
  } catch (e) {
    logLine("group append message failed: " + (e && e.message ? e.message : e));
  }
}

function groupLoadMessages(groupId) {
  const out = [];
  const p = groupMessagesPath(groupId);
  let text = "";
  try {
    text = fs.readFileSync(p, "utf8");
  } catch (e) {
    return out;
  }
  let dirty = false;
  for (const line of text.split("\n")) {
    const t = line.trim();
    if (!t) continue;
    let rec;
    try {
      rec = JSON.parse(t);
    } catch (e) {
      dirty = true;
      continue; /* 损坏行 */
    }
    if (!rec || typeof rec !== "object" || !Number.isFinite(Number(rec.gseq))) {
      dirty = true;
      continue;
    }
    out.push(rec);
  }
  out.sort((a, b) => Number(a.gseq) - Number(b.gseq));
  if (dirty) {
    try {
      const tmp = p + ".tmp." + process.pid + "." + crypto.randomBytes(3).toString("hex");
      const cleaned = out.map((r) => JSON.stringify(r)).join("\n") + (out.length ? "\n" : "");
      fs.writeFileSync(tmp, cleaned, "utf8");
      try {
        fs.renameSync(tmp, p);
      } catch (e) {
        try { fs.rmSync(p, { force: true }); } catch (e2) { /* ignore */ }
        fs.renameSync(tmp, p);
      }
      logLine("group messages repaired (removed invalid lines) " + p);
    } catch (e) {
      logLine("group messages repair failed: " + (e && e.message ? e.message : e));
    }
  }
  return out;
}

function groupSummary(g) {
  const o = {
    groupId: g.groupId,
    name: g.name,
    cwd: g.cwd,
    state: g.state,
    lastGseq: g.lastGseq,
    createdAt: g.createdAt,
    updatedAt: g.updatedAt,
    policy: g.policy,
    budgetUsed: g.budgetUsed,
    members: g.members.map((m) => Object.assign({}, m)),
  };
  if (g.restartReason) o.restartReason = g.restartReason;
  if (g.pendingGate) o.pendingGate = g.pendingGate;
  return o;
}

function groupResp(action, ok, extra) {
  return Object.assign({ type: "__group_response", action, ok }, extra || {});
}

function groupErr(action, code, error) {
  return { type: "__group_response", action, ok: false, code, error: error || code };
}

function groupPeer(ws) {
  return ws && ws.socket ? ws.socket.remoteAddress : "";
}

function groupUiToken(req) {
  if (!req || typeof req !== "object") return "";
  if (typeof req.authToken === "string" && req.authToken) return req.authToken;
  if (typeof req.uiNonce === "string" && req.uiNonce) return req.uiNonce;
  if (typeof req.uiControlToken === "string" && req.uiControlToken) return req.uiControlToken;
  return "";
}

function groupTokenEqual(a, b) {
  if (typeof a !== "string" || typeof b !== "string") return false;
  if (a.length !== b.length) return false;
  try {
    return crypto.timingSafeEqual(Buffer.from(a, "utf8"), Buffer.from(b, "utf8"));
  } catch (e) {
    return false;
  }
}

function groupIsOwner(ws, req) {
  return isLoopbackAddr(groupPeer(ws)) && groupTokenEqual(groupUiToken(req), UI_NONCE);
}

function groupRequireOwner(ws, req) {
  if (groupIsOwner(ws, req)) return null;
  return { code: "ERR_FORBIDDEN", error: "forbidden: loopback + UI token required" };
}

const GROUP_ROLE_FORCE_REVIEW = new Set(["reviewer", "researcher", "coordinator"]);
const GROUP_ROLE_FORCE_EDIT = new Set(["writer", "fixer"]);

function groupModeForRole(role, requested) {
  if (GROUP_ROLE_FORCE_REVIEW.has(role)) return "review";
  if (GROUP_ROLE_FORCE_EDIT.has(role)) return "edit";
  return requested === "edit" ? "edit" : "review";
}

function groupNormPolicy(raw) {
  const p = raw && typeof raw === "object" ? raw : {};
  const maxAutoHops = Number.isFinite(Number(p.maxAutoHops))
    ? Math.max(0, Math.floor(Number(p.maxAutoHops)))
    : 2;
  const maxTotalTurns = Number.isFinite(Number(p.maxTotalTurns))
    ? Math.max(0, Math.floor(Number(p.maxTotalTurns)))
    : 20;
  const maxMessages = Number.isFinite(Number(p.maxMessages))
    ? Math.max(1, Math.floor(Number(p.maxMessages)))
    : 5000;
  return { maxAutoHops, maxTotalTurns, maxMessages };
}

function groupNormalizeMemberInit(g, raw) {
  if (!raw || typeof raw !== "object") return { ok: false, code: "INVALID_MEMBER", error: "invalid member" };
  let role = typeof raw.role === "string" && raw.role.trim() ? raw.role.trim().toLowerCase() : "custom";
  let handle = String(raw.handle || raw.displayName || role || "member").trim();
  if (handle.startsWith("@")) handle = handle.slice(1);
  if (!handle || !/^[A-Za-z0-9_.-]{1,40}$/.test(handle)) {
    return { ok: false, code: "INVALID_MEMBER", error: "invalid handle" };
  }
  const lower = handle.toLowerCase();
  if (g.members.some((m) => String(m.handle || "").toLowerCase() === lower)) {
    return { ok: false, code: "HANDLE_CONFLICT", error: "handle conflict: " + handle };
  }
  const hostRaw = typeof raw.hostId === "string" ? raw.hostId.trim() : "";
  const hostId = !hostRaw || hostRaw === "local" ? "local" : hostRaw;
  if (hostId !== "local") {
    return { ok: false, code: "ERR_FORBIDDEN", error: "only local hostId supported in MVP-0" };
  }
  const agentKind =
    typeof raw.agentKind === "string" && KNOWN_RUNNER_KINDS.includes(raw.agentKind.trim())
      ? raw.agentKind.trim()
      : "pi";
  const mode = groupModeForRole(role, raw.mode);
  let sessionPath =
    typeof raw.sessionPath === "string" && raw.sessionPath.trim() ? raw.sessionPath.trim() : "";
  if (!sessionPath) sessionPath = autoSessionPathFor(g.cwd, agentKind);
  else ensureSessionHeader(sessionPath, agentKind, g.cwd);
  let memberId = "m_" + crypto.randomBytes(4).toString("hex");
  if (typeof raw.memberId === "string" && raw.memberId.trim() && !g.members.some((m) => m.memberId === raw.memberId.trim())) {
    memberId = raw.memberId.trim();
  }
  const member = {
    memberId,
    handle,
    displayName: typeof raw.displayName === "string" && raw.displayName.trim() ? raw.displayName.trim() : handle,
    role,
    mode,
    agentKind,
    hostId,
    sessionPath,
    model: typeof raw.model === "string" ? raw.model : "",
    thinkingLevel: typeof raw.thinkingLevel === "string" ? raw.thinkingLevel : "",
    enabled: raw.enabled === false ? false : true,
    status: "idle",
  };
  return { ok: true, member };
}

function parseGroupMentions(text) {
  let s = String(text == null ? "" : text);
  s = s.replace(/```[\s\S]*?```/g, " ");
  s = s.replace(/`[^`\n]*`/g, " ");
  const out = [];
  const re = /@([A-Za-z0-9_.-]+)/g;
  let m;
  while ((m = re.exec(s))) {
    const h = m[1].replace(/[.-]+$/, "");
    if (h && !out.includes(h)) out.push(h);
  }
  return out;
}

function truncateGroupText(text) {
  const s = String(text == null ? "" : text);
  if (Buffer.byteLength(s, "utf8") <= GROUP_MSG_MAX_BYTES) return s;
  const buf = Buffer.from(s, "utf8");
  let cut = GROUP_MSG_MAX_BYTES;
  if (cut < buf.length && (buf[cut] & 0xc0) === 0x80) {
    while (cut > 0 && (buf[cut] & 0xc0) === 0x80) cut--;
    /* cut 是跨界字符的首字节，丢弃该不完整字符 */
  }
  return buf.subarray(0, cut).toString("utf8");
}

function groupBroadcast(g, packet) {
  if (!g || !g.subscribers) return;
  for (const conn of Array.from(g.subscribers)) {
    if (!conn || conn.closed) {
      g.subscribers.delete(conn);
      continue;
    }
    try {
      conn.sendJson(packet);
    } catch (e) {
      g.subscribers.delete(conn);
    }
  }
}

function groupAddMessage(g, sender, text, hop, replyToGseq, opts) {
  const o = opts || {};
  const msgText = truncateGroupText(text);
  const msg = {
    gseq: ++g.lastGseq,
    ts: Date.now(),
    sender,
    text: msgText,
    mentions: o.mentions ? o.mentions : parseGroupMentions(msgText),
    hop: Number.isFinite(Number(hop)) ? Number(hop) : 0,
  };
  if (replyToGseq !== undefined && replyToGseq !== null && Number.isFinite(Number(replyToGseq))) {
    msg.replyToGseq = Number(replyToGseq);
  }
  g._messages.push(msg);
  const cap = Number.isFinite(Number(g.policy.maxMessages))
    ? Math.max(1, Math.floor(Number(g.policy.maxMessages)))
    : 5000;
  if (g._messages.length > cap) {
    g._messages.splice(0, g._messages.length - cap);
  }
  groupAppendMessageFile(g.groupId, msg);
  groupSave(g);
  groupBroadcast(g, { type: "__group", op: "message", groupId: g.groupId, message: msg });
  return msg;
}

function groupFindMemberByHandle(g, token) {
  const lower = String(token || "").toLowerCase();
  return g.members.find((m) => m.enabled && String(m.handle || "").toLowerCase() === lower) || null;
}

function groupEnterBudgetGate(g) {
  if (g.state === "waiting_human" && g.pendingGate && g.pendingGate.gateType === "budget_exceeded") return;
  g.queue.length = 0;
  g.state = "waiting_human";
  g.pendingGate = { gateType: "budget_exceeded" };
  groupSave(g);
  logLine("group budget gate group=" + g.groupId);
  groupBroadcast(g, {
    type: "__group",
    op: "gate",
    groupId: g.groupId,
    gate: { gateType: "budget_exceeded" },
  });
}

function groupEnqueueMentions(g, parentMsg) {
  if (!g || !parentMsg) return;
  if (g.state === "paused" || g.state === "dissolved" || g.state === "waiting_human") return;
  const maxHops = Number.isFinite(Number(g.policy.maxAutoHops))
    ? Number(g.policy.maxAutoHops)
    : 2;
  if (Number(parentMsg.hop || 0) >= maxHops) return;
  const tokens = Array.isArray(parentMsg.mentions) ? parentMsg.mentions : [];
  const targets = [];
  const seen = new Set();
  for (const tok of tokens) {
    const lower = String(tok || "").toLowerCase();
    if (!lower || lower === "human") continue;
    if (lower === "all") {
      for (const m of g.members) {
        if (!m.enabled || seen.has(m.memberId)) continue;
        seen.add(m.memberId);
        targets.push(m);
      }
    } else {
      const m = groupFindMemberByHandle(g, lower);
      if (!m || seen.has(m.memberId)) continue;
      seen.add(m.memberId);
      targets.push(m);
    }
  }
  for (const m of targets) {
    if (parentMsg.sender && parentMsg.sender.type === "member" && parentMsg.sender.memberId === m.memberId) {
      continue; /* 防自回声 */
    }
    g.queue.push({ memberId: m.memberId, parentGseq: parentMsg.gseq });
  }
  groupPump(g);
}

function groupBuildMemberPrompt(g, member) {
  const recent = g._messages
    .slice(-GROUP_SUMMARY_RECENT)
    .map((msg) => {
      const who = msg.sender && msg.sender.type === "member" ? "@" + msg.sender.handle : "human";
      let t = String(msg.text || "");
      if (t.length > 1000) t = t.slice(0, 1000) + "…";
      return "#" + msg.gseq + " " + who + ": " + t;
    })
    .join("\n");
  const env =
    "[piGui Group | groupId=" + g.groupId + " | you=@" + member.handle +
    " | role=" + member.role + " | mode=" + member.mode + "]";
  const reqText =
    "请以 @" + member.handle +
    " 身份回复本轮群任务：直接输出本轮回复内容；如需 @其他成员接力可在回复中使用 @handle。不要重复已有消息。";
  return env + "\n--- 最近群消息 ---\n" + recent + "\n---\n" + reqText;
}

function groupFinishMemberTurn(g, member, replyText, reason, ev, hub, handler) {
  if (hub) {
    if (handler) {
      if (Array.isArray(hub.onEvents)) {
        const idx = hub.onEvents.indexOf(handler);
        if (idx >= 0) hub.onEvents.splice(idx, 1);
      }
      if (hub.onEvent === handler) hub.onEvent = null;
    }
    if (typeof hub.groupActive === "number" && hub.groupActive > 0) hub.groupActive -= 1;
    if ((hub.groupActive || 0) === 0) hubScheduleIdle(hub);
  }
  member.status = "idle";
  const active = g.active;
  g.active = null;
  const text = String(replyText == null ? "" : replyText).trim();
  if (g.state === "dissolved") {
    groupSave(g);
    groupPump(g);
    return;
  }
  const parentGseq = active && active.parentGseq ? active.parentGseq : null;
  const parentMsg = parentGseq ? g._messages.find((m) => m.gseq === parentGseq) || null : null;
  const aborted = !!(ev && ev.aborted === true);
  const badExit =
    reason === "__process_exit" ||
    !!(ev && ev.exitCode !== undefined && ev.exitCode !== null && Number(ev.exitCode) !== 0);
  const normal = (reason === "agent_settled" || reason === "agent_end") && !aborted && !badExit;
  let newMsg = null;
  if (text && normal) {
    const hop = parentMsg ? Number(parentMsg.hop || 0) + 1 : 1;
    newMsg = groupAddMessage(
      g,
      { type: "member", memberId: member.memberId, handle: member.handle },
      text,
      hop,
      parentMsg ? parentMsg.gseq : undefined
    );
  } else if (text) {
    logLine("group discard abnormal member reply group=" + g.groupId + " member=" + member.handle + " reason=" + reason);
  }
  if (g.state === "running") g.state = "idle";
  groupSave(g);
  const maxTurns = Number.isFinite(Number(g.policy.maxTotalTurns))
    ? Number(g.policy.maxTotalTurns)
    : 20;
  if (maxTurns > 0 && Number(g.budgetUsed.totalTurns || 0) >= maxTurns) {
    groupEnterBudgetGate(g);
    return;
  }
  if (newMsg) groupEnqueueMentions(g, newMsg);
  else groupPump(g);
}

function groupStartMemberTurn(g, member, parentMsg) {
  if (!g || !member) return;
  if (g.state === "paused" || g.state === "dissolved" || g.state === "waiting_human") return;
  g.active = { memberId: member.memberId, parentGseq: parentMsg ? parentMsg.gseq : 0 };
  g.state = "running";
  g.pendingGate = undefined;
  g.restartReason = undefined;
  member.status = "running";
  g.budgetUsed.totalTurns = Number(g.budgetUsed.totalTurns || 0) + 1;
  groupSave(g);

  const key = normalizeSessionKey(member.sessionPath);
  let hub = hubs.get(key);
  try {
    if (!hub || hub.exited) {
      hub = hubSpawn(key, g.cwd, member.sessionPath, {
        agentKind: member.agentKind,
        mode: member.mode,
        model: member.model,
        thinkingLevel: member.thinkingLevel,
        origin: { clientKind: "group", caller: "group:" + g.groupId, depth: 0 },
        groupActive: true,
      });
    } else {
      hub.groupActive = (hub.groupActive || 0) + 1;
      if (hub.idleTimer) {
        clearTimeout(hub.idleTimer);
        hub.idleTimer = null;
      }
    }
  } catch (e) {
    logLine("group hub spawn exception: " + (e && e.message ? e.message : e));
    hub = null;
  }
  if (!hub) {
    logLine("group member hub spawn failed group=" + g.groupId + " member=" + member.handle);
    groupFinishMemberTurn(g, member, "", "spawn_failed", null, null, null);
    return;
  }

  let acc = "";
  let finished = false;
  let endTimer = null;
  const finish = (reason, evObj) => {
    if (finished) return;
    finished = true;
    if (endTimer) {
      clearTimeout(endTimer);
      endTimer = null;
    }
    groupFinishMemberTurn(g, member, acc, reason, evObj, hub, handler);
  };
  const handler = (ev) => {
    if (!ev || typeof ev !== "object") return;
    if (ev.type === "message_end" && ev.message && ev.message.role === "assistant") {
      const t = extractMessageText(ev.message.content);
      if (t) {
        if (acc && !acc.endsWith("\n")) acc += "\n";
        acc += t;
      }
      return;
    }
    if (ev.type === "agent_settled" || ev.type === "__process_exit") {
      finish(ev.type, ev);
    } else if (ev.type === "agent_end") {
      if (!endTimer) {
        endTimer = setTimeout(() => {
          endTimer = null;
          finish("agent_end", ev);
        }, 100);
        if (endTimer.unref) endTimer.unref();
      }
    }
  };
  if (!Array.isArray(hub.onEvents)) hub.onEvents = [];
  hub.onEvents.push(handler);
  if (hub.exited) {
    finish("__process_exit", null);
    return;
  }
  const promptText = groupBuildMemberPrompt(g, member);
  const internalSub = {
    clientId: "group-" + g.groupId + "-" + member.memberId,
    origin: { clientKind: "group", caller: "group:" + g.groupId, depth: 0 },
    ready: true,
    conn: { closed: false, sendJson: () => {}, end: () => {} },
  };
  const sent = hubHandleClientInput(hub, internalSub, {
    type: "prompt",
    id: "gturn-" + g.groupId + "-" + member.memberId + "-" + Date.now(),
    message: promptText,
  });
  if (sent === false) finish("write_failed", null);
}

function groupPump(g) {
  if (!g) return;
  if (g.active) return;
  if (g.state === "paused" || g.state === "dissolved" || g.state === "waiting_human") return;
  if (!g.queue.length) return;
  const maxTurns = Number.isFinite(Number(g.policy.maxTotalTurns))
    ? Number(g.policy.maxTotalTurns)
    : 20;
  if (maxTurns > 0 && Number(g.budgetUsed.totalTurns || 0) >= maxTurns) {
    groupEnterBudgetGate(g);
    return;
  }
  const task = g.queue.shift();
  if (!task) return;
  const parentMsg = g._messages.find((m) => m.gseq === task.parentGseq) || null;
  const member = g.members.find((m) => m.memberId === task.memberId);
  if (!member || !member.enabled) {
    groupPump(g);
    return;
  }
  groupStartMemberTurn(g, member, parentMsg);
}

function groupFindActiveGroupBySessionPath(sessionPath, exceptGroupId) {
  if (!sessionPath) return null;
  const key = normalizeSessionKey(sessionPath);
  for (const g of GROUPS_MAP.values()) {
    if (g.groupId === exceptGroupId) continue;
    if (g.state === "dissolved") continue;
    for (const m of g.members) {
      if (m && m.sessionPath && normalizeSessionKey(m.sessionPath) === key) return g;
    }
  }
  return null;
}

function groupPrecheckMemberInit(g, raw, pendingHandles, pendingSessions) {
  if (!raw || typeof raw !== "object") {
    return { ok: false, code: "INVALID_MEMBER", error: "invalid member" };
  }
  let role = typeof raw.role === "string" && raw.role.trim() ? raw.role.trim().toLowerCase() : "custom";
  let handle = String(raw.handle || raw.displayName || role || "member").trim();
  if (handle.startsWith("@")) handle = handle.slice(1);
  if (!handle || !/^[A-Za-z0-9_.-]{1,40}$/.test(handle)) {
    return { ok: false, code: "INVALID_MEMBER", error: "invalid handle" };
  }
  const lower = handle.toLowerCase();
  if (
    g.members.some((m) => String(m.handle || "").toLowerCase() === lower) ||
    (pendingHandles && pendingHandles.has(lower))
  ) {
    return { ok: false, code: "HANDLE_CONFLICT", error: "handle conflict: " + handle };
  }
  if (pendingHandles) pendingHandles.add(lower);
  const hostRaw = typeof raw.hostId === "string" ? raw.hostId.trim() : "";
  const hostId = !hostRaw || hostRaw === "local" ? "local" : hostRaw;
  if (hostId !== "local") {
    return { ok: false, code: "ERR_FORBIDDEN", error: "only local hostId supported in MVP-0" };
  }
  if (typeof raw.sessionPath === "string" && raw.sessionPath.trim()) {
    const sp = raw.sessionPath.trim();
    const key = normalizeSessionKey(sp);
    if (pendingSessions && pendingSessions.has(key)) {
      return { ok: false, code: "SESSION_ALREADY_IN_GROUP", error: "session already selected in group" };
    }
    if (groupFindActiveGroupBySessionPath(sp, g.groupId)) {
      return { ok: false, code: "SESSION_ALREADY_IN_GROUP", error: "session already in an active group" };
    }
    if (pendingSessions) pendingSessions.add(key);
  }
  return { ok: true };
}

function groupHandleAction(action, req, ws) {
  if (action === "group_create") {
    const aerr = groupRequireOwner(ws, req);
    if (aerr) return groupErr(action, aerr.code, aerr.error);
    const name = String(req.name || "").trim() || "group";
    const cwdRaw = String(req.cwd || "").trim();
    const cwd = path.resolve(expandHome(cwdRaw || agentHome()));
    let st;
    try {
      st = fs.statSync(cwd);
    } catch (e) {
      return groupErr(action, "ERR_INVALID_ARG", "cwd not found: " + cwd);
    }
    if (!st.isDirectory()) return groupErr(action, "ERR_INVALID_ARG", "cwd is not a directory");
    let groupId = "grp_" + crypto.randomBytes(4).toString("hex");
    while (GROUPS_MAP.has(groupId)) groupId = "grp_" + crypto.randomBytes(4).toString("hex");
    const now = Date.now();
    const g = {
      groupId,
      name,
      cwd,
      state: "idle",
      lastGseq: 0,
      createdAt: now,
      updatedAt: now,
      policy: groupNormPolicy(req.policy),
      budgetUsed: { totalTurns: 0 },
      members: [],
      pendingGate: undefined,
      restartReason: "",
      _messages: [],
      queue: [],
      subscribers: new Set(),
      active: null,
    };
    const memberInits = Array.isArray(req.members) ? req.members : [];
    {
      const pendingHandles = new Set();
      const pendingSessions = new Set();
      for (const mi of memberInits) {
        const chk = groupPrecheckMemberInit(g, mi, pendingHandles, pendingSessions);
        if (!chk.ok) return groupErr(action, chk.code, chk.error);
      }
    }
    for (const mi of memberInits) {
      const r = groupNormalizeMemberInit(g, mi);
      if (!r.ok) return groupErr(action, r.code, r.error);
      g.members.push(r.member);
    }
    try {
      fs.mkdirSync(groupDir(groupId), { recursive: true });
      fs.writeFileSync(groupMessagesPath(groupId), "", { flag: "a" });
    } catch (e) {
      logLine("group create mkdir failed: " + (e && e.message ? e.message : e));
    }
    GROUPS_MAP.set(groupId, g);
    groupSave(g);
    logLine("group created id=" + groupId + " name=" + name + " members=" + g.members.length);
    return groupResp(action, true, { group: groupSummary(g) });
  }

  if (action === "group_list") {
    const owner = groupIsOwner(ws, req);
    const groups = [];
    for (const g of GROUPS_MAP.values()) {
      if (owner) groups.push(groupSummary(g));
      else groups.push({ groupId: g.groupId, name: g.name, state: g.state, lastGseq: g.lastGseq });
    }
    return groupResp(action, true, { groups });
  }

  if (action === "group_add_member") {
    const aerr = groupRequireOwner(ws, req);
    if (aerr) return groupErr(action, aerr.code, aerr.error);
    const g = GROUPS_MAP.get(String(req.groupId || ""));
    if (!g) return groupErr(action, "GROUP_NOT_FOUND", "group not found");
    if (g.state === "dissolved") return groupErr(action, "GROUP_DISSOLVED", "group dissolved");
    const chk = groupPrecheckMemberInit(g, req.member, null, null);
    if (!chk.ok) return groupErr(action, chk.code, chk.error);
    const r = groupNormalizeMemberInit(g, req.member);
    if (!r.ok) return groupErr(action, r.code, r.error);
    g.members.push(r.member);
    groupSave(g);
    logLine("group add member group=" + g.groupId + " handle=@" + r.member.handle);
    return groupResp(action, true, { member: r.member, group: groupSummary(g) });
  }

  if (action === "group_history") {
    const aerrH = groupRequireOwner(ws, req);
    if (aerrH) return groupErr(action, aerrH.code, aerrH.error);
    const g = GROUPS_MAP.get(String(req.groupId || ""));
    if (!g) return groupErr(action, "GROUP_NOT_FOUND", "group not found");
    const afterGseq = Number.isFinite(Number(req.afterGseq)) ? Math.max(0, Math.floor(Number(req.afterGseq))) : 0;
    let limit = Number.isFinite(Number(req.limit)) ? Math.floor(Number(req.limit)) : 100;
    limit = Math.min(500, Math.max(1, limit));
    const filtered = g._messages.filter((m) => Number(m.gseq) > afterGseq);
    const messages = filtered.slice(0, limit);
    return groupResp(action, true, {
      groupId: g.groupId,
      messages,
      lastGseq: g.lastGseq,
      hasMore: filtered.length > messages.length,
    });
  }

  if (action === "group_post") {
    const aerr = groupRequireOwner(ws, req);
    if (aerr) return groupErr(action, aerr.code, aerr.error);
    const g = GROUPS_MAP.get(String(req.groupId || ""));
    if (!g) return groupErr(action, "GROUP_NOT_FOUND", "group not found");
    if (g.state === "dissolved") return groupErr(action, "GROUP_DISSOLVED", "group dissolved");
    const msg = groupAddMessage(
      g,
      { type: "human", handle: "human" },
      String(req.text == null ? "" : req.text),
      0,
      req.replyToGseq
    );
    groupEnqueueMentions(g, msg);
    return groupResp(action, true, {
      groupId: g.groupId,
      gseq: msg.gseq,
      mentions: msg.mentions,
    });
  }

  if (action === "group_control") {
    const aerr = groupRequireOwner(ws, req);
    if (aerr) return groupErr(action, aerr.code, aerr.error);
    const g = GROUPS_MAP.get(String(req.groupId || ""));
    if (!g) return groupErr(action, "GROUP_NOT_FOUND", "group not found");
    const op = String(req.op || "").trim();
    if (op !== "pause" && op !== "resume" && op !== "dissolve") {
      return groupErr(action, "ERR_INVALID_ARG", "unsupported op: " + op);
    }
    if (op === "pause") {
      if (g.state === "dissolved") return groupErr(action, "GROUP_DISSOLVED", "group dissolved");
      g.state = "paused";
      g.queue.length = 0;
      groupSave(g);
      groupBroadcast(g, { type: "__group", op: "state", groupId: g.groupId, state: g.state });
      return groupResp(action, true, { groupId: g.groupId, state: g.state });
    }
    if (op === "resume") {
      if (g.state === "dissolved") return groupErr(action, "GROUP_DISSOLVED", "group dissolved");
      g.state = "idle";
      g.queue.length = 0;
      g.restartReason = undefined;
      g.pendingGate = undefined;
      groupSave(g);
      groupBroadcast(g, { type: "__group", op: "state", groupId: g.groupId, state: g.state });
      return groupResp(action, true, { groupId: g.groupId, state: g.state });
    }
    /* dissolve */
    g.state = "dissolved";
    g.queue.length = 0;
    g.pendingGate = undefined;
    g.restartReason = undefined;
    groupSave(g);
    groupBroadcast(g, { type: "__group", op: "state", groupId: g.groupId, state: g.state });
    return groupResp(action, true, { groupId: g.groupId, state: g.state });
  }

  return groupErr(action, "ERR_INVALID_ARG", "unknown group action");
}

function groupHandleSubscribe(conn, req, ws) {
  const action = "group_subscribe";
  const aerr = groupRequireOwner(ws, req);
  if (aerr) {
    conn.sendJson({
      type: "__group",
      op: "hello",
      action,
      ok: false,
      code: aerr.code,
      error: aerr.error,
    });
    conn.end();
    return;
  }
  const g = GROUPS_MAP.get(String(req.groupId || ""));
  if (!g) {
    conn.sendJson({
      type: "__group",
      op: "hello",
      action,
      ok: false,
      code: "GROUP_NOT_FOUND",
      error: "group not found",
    });
    conn.end();
    return;
  }
  const fromGseq = Number.isFinite(Number(req.fromGseq))
    ? Math.max(0, Math.floor(Number(req.fromGseq)))
    : 0;
  const oldestKept = g._messages.length ? Number(g._messages[0].gseq) : g.lastGseq + 1;
  const needResync =
    fromGseq > g.lastGseq || (g._messages.length > 0 && fromGseq > 0 && fromGseq < oldestKept - 1);
  conn.sendJson({
    type: "__group",
    op: "hello",
    action,
    ok: true,
    groupId: g.groupId,
    name: g.name,
    state: g.state,
    gseq: g.lastGseq,
    lastGseq: g.lastGseq,
    fromGseq,
    needResync,
  });
  for (const msg of g._messages) {
    if (Number(msg.gseq) > fromGseq) {
      conn.sendJson({ type: "__group", op: "message", groupId: g.groupId, message: msg });
    }
  }
  g.subscribers.add(conn);
  conn.onClose = () => {
    g.subscribers.delete(conn);
  };
  conn.onData = () => {};
}

function loadGroupsFromDisk() {
  const root = groupsDir();
  let ents = [];
  try {
    ents = fs.readdirSync(root, { withFileTypes: true });
  } catch (e) {
    return;
  }
  for (const ent of ents) {
    if (!ent.isDirectory()) continue;
    const gp = path.join(root, ent.name, "group.json");
    let obj;
    try {
      if (!fs.existsSync(gp)) continue;
      obj = JSON.parse(fs.readFileSync(gp, "utf8"));
    } catch (e) {
      logLine("group load skip corrupt " + gp);
      continue;
    }
    if (!obj || typeof obj !== "object" || !obj.groupId) continue;
    const g = {
      groupId: String(obj.groupId),
      name: String(obj.name || obj.groupId),
      cwd: String(obj.cwd || ""),
      state: typeof obj.state === "string" ? obj.state : "idle",
      lastGseq: Number.isFinite(Number(obj.lastGseq)) ? Number(obj.lastGseq) : 0,
      createdAt: Number(obj.createdAt) || Date.now(),
      updatedAt: Number(obj.updatedAt) || Date.now(),
      policy: groupNormPolicy(obj.policy),
      budgetUsed: Object.assign(
        { totalTurns: 0 },
        obj.budgetUsed && typeof obj.budgetUsed === "object" ? obj.budgetUsed : {}
      ),
      members: Array.isArray(obj.members)
        ? obj.members.map((m) =>
            Object.assign(
              {
                mode: "review",
                role: "custom",
                agentKind: "pi",
                hostId: "local",
                model: "",
                thinkingLevel: "",
                enabled: true,
                status: "idle",
              },
              m || {},
              { status: "idle" }
            )
          )
        : [],
      pendingGate: obj.pendingGate && typeof obj.pendingGate === "object" ? obj.pendingGate : undefined,
      restartReason: typeof obj.restartReason === "string" ? obj.restartReason : "",
      _messages: [],
      queue: [],
      subscribers: new Set(),
      active: null,
    };
    g._messages = groupLoadMessages(g.groupId);
    const maxValid = g._messages.reduce((mx, m) => Math.max(mx, Number(m.gseq) || 0), 0);
    g.lastGseq = Math.max(g.lastGseq, maxValid);
    {
      const cap = Number.isFinite(Number(g.policy.maxMessages))
        ? Math.max(1, Math.floor(Number(g.policy.maxMessages)))
        : 5000;
      if (g._messages.length > cap) {
        g._messages.splice(0, g._messages.length - cap);
      }
    }
    let changed = false;
    const savedLast = Number(obj.lastGseq) || 0;
    if (g.state === "running") {
      g.state = "waiting_human";
      g.restartReason = "hub_restarted";
      g.pendingGate = { gateType: "hub_restarted" };
      for (const m of g.members) m.status = "idle";
      changed = true;
    } else if (g.lastGseq > savedLast) {
      changed = true;
    }
    GROUPS_MAP.set(g.groupId, g);
    if (changed) groupSave(g);
    logLine("group loaded id=" + g.groupId + " state=" + g.state + " lastGseq=" + g.lastGseq);
  }
}


function handleWsConnection(ws) {
  const conn = createSecureConn(ws, {
    resolveRtToken: (wid) => {
      const w = workspaces.get(String(wid || ""));
      if (!w || !w.rtToken) return null;
      if (Date.now() - w.createdAt > WORKSPACE_TTL_MS) return null;
      return w.rtToken;
    },
  });
  let subscribed = false;
  let plainText = "";

  function processLines() {
    let idx;
    while (!subscribed && !conn.closed && (idx = plainText.indexOf("\n")) >= 0) {
      const line = plainText.slice(0, idx);
      plainText = plainText.slice(idx + 1);
      if (!line.trim()) continue;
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
      /* 受限回源连接（PIGUI2-RT）：仅允许对该 workspaceId 调用 rt_ls / rt_read */
      if (conn.scopedWorkspaceId) {
        const allowed = action === "rt_ls" || action === "rt_read";
        if (!allowed || String(req.workspaceId || "") !== conn.scopedWorkspaceId) {
          conn.sendJson({
            type: "__agent_response",
            action,
            ok: false,
            code: "READONLY_MODE_ONLY",
            error: "scoped rt connection may only call rt_ls/rt_read for its workspace",
          });
          conn.end();
          return;
        }
      }
      if (typeof action === "string" && action.indexOf("group_") === 0) {
        if (action === "group_subscribe") {
          groupHandleSubscribe(conn, req, ws);
          subscribed = true;
          plainText = "";
          return;
        }
        const gresp = groupHandleAction(action, req, ws);
        conn.sendJson(gresp);
        conn.end();
        return;
      }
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
          protocol: 2,
          capabilities: ["list_files", "upload_attachment", "shutdown", "stop_session", "list_agents"],
          runners: probeRunners(),
          os: process.platform,
          hostname: os.hostname(),
          user,
          session_root: sessionsRoot(),
        });
        conn.end();
        return;
      }
      if (action === "list_agents") {
        const self = localAgents();
        if (RELAY_ENABLED && req.includeRemote === true) {
          const hosts = loadRegisteredHosts();
          Promise.all(
            hosts.map((h) =>
              upstreamRequest(
                h,
                { type: "__agent", action: "list_agents", includeRemote: false },
                RELAY_LIST_TIMEOUT_MS
              )
                .then((resp) => ({ host: h, ok: !!(resp && resp.ok), resp }))
                .catch((err) => ({
                  host: h,
                  ok: false,
                  error: err && err.message ? err.message : String(err),
                }))
            )
          ).then((results) => {
            if (conn.closed) return;
            const remoteHosts = [];
            for (const r of results) {
              remoteHosts.push({
                hostId: r.host.name,
                name: r.host.name,
                online: !!(r.ok && r.resp),
                runners: r.resp && Array.isArray(r.resp.runners) ? r.resp.runners : [],
                hubs: r.resp && Array.isArray(r.resp.hubs) ? r.resp.hubs : [],
                error: r.ok ? undefined : r.error || (r.resp && r.resp.error) || "offline",
              });
            }
            conn.sendJson({
              type: "__agent_response",
              action: "list_agents",
              ok: true,
              hostId: "",
              hostname: os.hostname(),
              online: true,
              runners: self.runners,
              hubs: self.hubs,
              hosts: remoteHosts,
            });
            conn.end();
          });
          return;
        }
        conn.sendJson({
          type: "__agent_response",
          action: "list_agents",
          ok: true,
          hostId: "",
          hostname: os.hostname(),
          online: true,
          runners: self.runners,
          hubs: self.hubs,
        });
        conn.end();
        return;
      }
      if (action === "open_workspace") {
        const peerOw = ws.socket ? ws.socket.remoteAddress : "";
        let r;
        if (!isLoopbackAddr(peerOw)) {
          r = { ok: false, error: "open_workspace is only allowed from localhost" };
        } else if (!req.sessionPath || !String(req.sessionPath).trim()) {
          r = { ok: false, error: "open_workspace requires sessionPath (bound to the dispatch session)" };
        } else {
          try {
            r = createWorkspace(req);
          } catch (e) {
            r = { ok: false, error: String(e && e.message ? e.message : e) };
          }
        }
        conn.sendJson(Object.assign({ type: "__agent_response", action: "open_workspace" }, r));
        conn.end();
        return;
      }
      if (action === "rt_ls") {
        const rw = resolveWorkspace(req.workspaceId);
        const r = rw.ok ? rtLs(rw.ws, req) : { ok: false, code: rw.code };
        conn.sendJson(Object.assign({ type: "__agent_response", action: "rt_ls" }, r));
        conn.end();
        return;
      }
      if (action === "rt_read") {
        const rw = resolveWorkspace(req.workspaceId);
        const r = rw.ok ? rtRead(rw.ws, req) : { ok: false, code: rw.code };
        conn.sendJson(Object.assign({ type: "__agent_response", action: "rt_read" }, r));
        conn.end();
        return;
      }
      if (action === "approval_respond") {
        const peerAp = ws.socket ? ws.socket.remoteAddress : "";
        const nonce = typeof req.uiNonce === "string" ? req.uiNonce : "";
        if (!isLoopbackAddr(peerAp)) {
          conn.sendJson({ type: "__agent_response", action: "approval_respond", ok: false, error: "approval_respond is only allowed from localhost UI" });
          conn.end();
          return;
        }
        if (nonce !== UI_NONCE) {
          conn.sendJson({ type: "__agent_response", action: "approval_respond", ok: false, error: "approval_respond requires local UI nonce" });
          conn.end();
          return;
        }
        const id = String(req.approvalId || "").trim();
        const a = pendingApprovals.get(id);
        if (!a) {
          conn.sendJson({ type: "__agent_response", action: "approval_respond", ok: false, error: "unknown approval" });
        } else if (Date.now() > a.expiresAt) {
          pendingApprovals.delete(id);
          conn.sendJson({ type: "__agent_response", action: "approval_respond", ok: false, error: "approval expired" });
        } else {
          a.decision = req.allow === true ? "allow" : "deny";
          a.granted = req.allow === true;
          auditLogLine("approval_decision " + id + " " + a.decision + " " + a.absPath);
          conn.sendJson({ type: "__agent_response", action: "approval_respond", ok: true, approvalId: id, granted: a.granted });
        }
        conn.end();
        return;
      }
      if (action === "list_approvals") {
        const peerLa = ws.socket ? ws.socket.remoteAddress : "";
        const nonceLa = typeof req.uiNonce === "string" ? req.uiNonce : "";
        if (!isLoopbackAddr(peerLa) || nonceLa !== UI_NONCE) {
          conn.sendJson({ type: "__agent_response", action: "list_approvals", ok: false, error: "list_approvals requires local UI" });
          conn.end();
          return;
        }
        const nowLa = Date.now();
        const list = [];
        for (const [k, a] of pendingApprovals.entries()) {
          if (a.used || a.granted || a.decision || nowLa > a.expiresAt) {
            if (nowLa > a.expiresAt || a.used) pendingApprovals.delete(k);
            continue;
          }
          list.push({
            approvalId: a.approvalId,
            requestedPath: a.requestedPath,
            op: a.op,
            workspaceId: a.workspaceId,
            sessionPath: a.sessionPath,
            expiresAt: a.expiresAt,
          });
        }
        conn.sendJson({ type: "__agent_response", action: "list_approvals", ok: true, approvals: list });
        conn.end();
        return;
      }
      if (action === "shutdown") {
        const peer = ws.socket ? ws.socket.remoteAddress : "";
        if (!isLoopbackAddr(peer)) {
          conn.sendJson({
            type: "__agent_response",
            action: "shutdown",
            ok: false,
            error: "shutdown is only allowed from localhost",
          });
          conn.end();
          return;
        }
        conn.sendJson({
          type: "__agent_response",
          action: "shutdown",
          ok: true,
        });
        conn.end();
        setTimeout(() => gracefulShutdown("local rpc shutdown"), 40);
        return;
      }
      if (action === "list_sessions") {
        let projects = [];
        try {
          projects = scanSessions().map((p) =>
            Object.assign({}, p, {
              hostId: "",
              sessions: (p.sessions || []).map((s) => Object.assign({}, s, { hostId: "" })),
            })
          );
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
        if (RELAY_ENABLED && req.includeRemote === true) {
          const hosts = loadRegisteredHosts();
          Promise.all(
            hosts.map((h) =>
              upstreamRequest(
                h,
                { type: "__agent", action: "list_sessions", includeRemote: false },
                RELAY_LIST_TIMEOUT_MS
              )
                .then((resp) => ({ host: h, ok: !!(resp && resp.ok), resp }))
                .catch((err) => ({
                  host: h,
                  ok: false,
                  error: err && err.message ? err.message : String(err),
                }))
            )
          ).then((results) => {
            if (conn.closed) return;
            const remoteHosts = [];
            for (const r of results) {
              if (r.ok && r.resp && Array.isArray(r.resp.projects)) {
                remoteHosts.push({ name: r.host.name, online: true });
                for (const rp of r.resp.projects) {
                  projects.push(
                    Object.assign({}, rp, {
                      hostId: r.host.name,
                      sessions: (rp.sessions || []).map((s) =>
                        Object.assign({}, s, { hostId: r.host.name })
                      ),
                    })
                  );
                }
              } else {
                remoteHosts.push({
                  name: r.host.name,
                  online: false,
                  error: r.error || (r.resp && r.resp.error) || "offline",
                });
              }
            }
            conn.sendJson({
              type: "__agent_response",
              action: "list_sessions",
              ok: true,
              hostname: os.hostname(),
              session_root: sessionsRoot(),
              projects,
              remoteHosts,
            });
            conn.end();
          });
          return;
        }
        conn.sendJson({
          type: "__agent_response",
          action: "list_sessions",
          ok: true,
          hostname: os.hostname(),
          session_root: sessionsRoot(),
          projects,
        });
        conn.end();
        return;
      }
      if (req.hostId && String(req.hostId).trim() && action !== "subscribe") {
        const hid = String(req.hostId).trim();
        if (!RELAY_ENABLED) {
          conn.sendJson({ type: "__agent_response", action, ok: false, error: "relay disabled" });
          conn.end();
          return;
        }
        const hcfg = findRegisteredHost(hid);
        if (!hcfg) {
          conn.sendJson({
            type: "__agent_response",
            action,
            ok: false,
            error: "unknown remote host: " + hid,
          });
          conn.end();
          return;
        }
        const fwd = Object.assign({}, req);
        delete fwd.hostId;
        fwd.includeRemote = false;
        upstreamRequest(hcfg, fwd, 15000)
          .then((resp) => {
            if (!conn.closed) {
              conn.sendJson(resp);
              conn.end();
            }
          })
          .catch((err) => {
            if (!conn.closed) {
              conn.sendJson({
                type: "__agent_response",
                action,
                ok: false,
                error: err && err.message ? err.message : String(err),
              });
              conn.end();
            }
          });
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
      if (action === "stop_session") {
        const reqPath = req.path ? String(req.path).trim() : "";
        if (!reqPath) {
          conn.sendJson({
            type: "__agent_response",
            action: "stop_session",
            ok: false,
            error: "session path is empty",
          });
          conn.end();
          return;
        }
        const resolved = path.resolve(expandHome(reqPath));
        const real = realpathOrNull(resolved);
        const targets = real && real !== resolved ? [real, resolved] : [resolved];
        hubStopForPathAsync(targets, 4000)
          .then((r) => {
            if (!conn.closed) {
              conn.sendJson(Object.assign({ type: "__agent_response", action: "stop_session" }, r));
              conn.end();
            }
          })
          .catch((e) => {
            if (!conn.closed) {
              conn.sendJson({
                type: "__agent_response",
                action: "stop_session",
                ok: false,
                error: String(e && e.message ? e.message : e),
              });
              conn.end();
            }
          });
        return;
      }
      if (action === "delete_session") {
        deleteSessionAsync(req.path)
          .then((r) => {
            if (!conn.closed) {
              conn.sendJson(Object.assign({ type: "__agent_response", action: "delete_session" }, r));
              conn.end();
            }
          })
          .catch((e) => {
            if (!conn.closed) {
              conn.sendJson({
                type: "__agent_response",
                action: "delete_session",
                ok: false,
                error: String(e && e.message ? e.message : e),
              });
              conn.end();
            }
          });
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
      if (action === "read_image") {
        let r;
        try {
          r = readImageFile(req.path, req.cwd);
        } catch (e) {
          r = { ok: false, error: String(e && e.message ? e.message : e) };
        }
        conn.sendJson(Object.assign({ type: "__agent_response", action: "read_image" }, r));
        conn.end();
        return;
      }
      if (action === "list_files") {
        let r;
        try {
          r = listProjectFiles(req.cwd || req.path, req.maxItems);
        } catch (e) {
          r = { ok: false, error: String(e && e.message ? e.message : e) };
        }
        conn.sendJson(Object.assign({ type: "__agent_response", action: "list_files" }, r));
        conn.end();
        return;
      }
      if (action === "upload_attachment") {
        let r;
        try {
          r = uploadAttachmentFile(req);
        } catch (e) {
          r = { ok: false, error: String(e && e.message ? e.message : e) };
        }
        conn.sendJson(Object.assign({ type: "__agent_response", action: "upload_attachment" }, r));
        conn.end();
        return;
      }
      if (action === "subscribe") {
        subscribed = true;
        const leftover = plainText;
        plainText = "";
        if (req.hostId && String(req.hostId).trim()) {
          const hid = String(req.hostId).trim();
          if (!RELAY_ENABLED) {
            conn.sendJson({ type: "__hub", op: "hello", ok: false, error: "relay disabled" });
            conn.end();
            return;
          }
          const hcfg = findRegisteredHost(hid);
          if (!hcfg) {
            conn.sendJson({
              type: "__hub",
              op: "hello",
              ok: false,
              error: "unknown remote host: " + hid,
            });
            conn.end();
            return;
          }
          handleRelaySubscribe(conn, hcfg, req, leftover);
          return;
        }
        handleSubscribe(conn, req, leftover);
        return;
      }
      conn.sendJson({ type: "__agent_response", action, ok: false, error: "unknown action" });
      conn.end();
      return;
    }
  }

  const handshakeDecoder = new StringDecoder("utf8");
  conn.onData = (chunk) => {
    plainText += handshakeDecoder.write(chunk);
    if (!subscribed) processLines();
  };
  ws.start();
}

function resolveWebRoot() {
  if (process.env.PIGUI_AGENT_NO_WEB === "1") return null;
  const cands = [];
  if (process.env.PIGUI_WEB_DIR && String(process.env.PIGUI_WEB_DIR).trim()) {
    cands.push(path.resolve(expandHome(String(process.env.PIGUI_WEB_DIR).trim())));
  }
  cands.push(path.resolve(__dirname, "../web"));
  for (const dir of cands) {
    try {
      if (fs.existsSync(path.join(dir, "index.html"))) return dir;
    } catch (e) {
      /* ignore */
    }
  }
  return null;
}

function webMimeType(filePath) {
  const ext = path.extname(filePath).toLowerCase();
  if (ext === ".html") return "text/html; charset=utf-8";
  if (ext === ".js") return "application/javascript; charset=utf-8";
  if (ext === ".wasm") return "application/wasm";
  if (ext === ".css") return "text/css; charset=utf-8";
  if (ext === ".json") return "application/json; charset=utf-8";
  if (ext === ".png") return "image/png";
  if (ext === ".jpg" || ext === ".jpeg") return "image/jpeg";
  if (ext === ".gif") return "image/gif";
  if (ext === ".bmp") return "image/bmp";
  if (ext === ".webp") return "image/webp";
  if (ext === ".svg") return "image/svg+xml";
  if (ext === ".ico") return "image/x-icon";
  if (ext === ".data") return "application/octet-stream";
  return "application/octet-stream";
}

const MAX_READ_IMAGE_BYTES = 12 * 1024 * 1024;
const ALLOWED_IMAGE_EXTS = new Set([".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp"]);

function readImageFile(reqPath, reqCwd) {
  let raw = String(reqPath || "").trim();
  if (!raw || raw.includes("\0")) return { ok: false, error: "invalid image path" };
  if (/^file:\/\//i.test(raw)) raw = raw.slice(7);
  let target = expandHome(raw);
  if (!path.isAbsolute(target) && reqCwd && String(reqCwd).trim()) {
    target = path.resolve(expandHome(String(reqCwd).trim()), target);
  } else {
    target = path.resolve(target);
  }
  const ext = path.extname(target).toLowerCase();
  if (!ALLOWED_IMAGE_EXTS.has(ext)) {
    return { ok: false, error: "unsupported image type" };
  }
  let st;
  try {
    st = fs.statSync(target);
  } catch (e) {
    return { ok: false, error: "image not found" };
  }
  if (!st.isFile()) return { ok: false, error: "not a regular file" };
  if (st.size <= 0 || st.size > MAX_READ_IMAGE_BYTES) {
    return { ok: false, error: "image too large" };
  }
  const buf = fs.readFileSync(target);
  return {
    ok: true,
    path: String(reqPath || ""),
    mimeType: webMimeType(target),
    size: buf.length,
    data: buf.toString("base64"),
  };
}

const MENTION_IGNORED_DIRS = new Set([
  ".git",
  "node_modules",
  "dist",
  ".venv",
  "__pycache__",
  "target",
]);

function mentionDirIgnored(name) {
  if (!name) return true;
  if (MENTION_IGNORED_DIRS.has(name)) return true;
  if (name.startsWith("build")) {
    const c = name.charAt(5);
    if (!c || c === "_" || c === "-") return true;
  }
  return false;
}

function listProjectFiles(reqCwd, maxItemsRaw) {
  const raw = String(reqCwd || "").trim();
  if (!raw || raw.includes("\0")) return { ok: false, error: "invalid cwd" };
  const root = path.resolve(expandHome(raw));
  let st;
  try {
    st = fs.statSync(root);
  } catch (e) {
    return { ok: false, error: "cwd not found" };
  }
  if (!st.isDirectory()) return { ok: false, error: "cwd is not a directory" };
  const limit = Math.max(1, Math.min(8000, parseInt(maxItemsRaw, 10) || 4000));
  const items = [];
  let truncated = false;

  function walk(absDir, relPrefix, depth) {
    if (depth > 12 || items.length >= limit) {
      if (items.length >= limit) truncated = true;
      return;
    }
    let ents;
    try {
      ents = fs.readdirSync(absDir, { withFileTypes: true });
    } catch (e) {
      return;
    }
    for (const ent of ents) {
      if (items.length >= limit) {
        truncated = true;
        return;
      }
      const name = ent.name;
      if (!name || name === "." || name === "..") continue;
      const isDir = ent.isDirectory();
      const isSym = ent.isSymbolicLink();
      if (isDir && mentionDirIgnored(name)) continue;
      const rel = relPrefix ? `${relPrefix}/${name}` : name;
      items.push({ p: rel, d: isDir ? 1 : 0 });
      if (isDir && !isSym) {
        walk(path.join(absDir, name), rel, depth + 1);
      }
    }
  }

  walk(root, "", 0);
  return { ok: true, cwd: root, truncated, items };
}

function extFromMime(mime) {
  const m = String(mime || "").toLowerCase();
  if (m.includes("png")) return ".png";
  if (m.includes("jpeg") || m.includes("jpg")) return ".jpg";
  if (m.includes("webp")) return ".webp";
  if (m.includes("gif")) return ".gif";
  if (m.includes("bmp")) return ".bmp";
  if (m.includes("pdf")) return ".pdf";
  if (m.includes("json")) return ".json";
  if (m.includes("text/plain")) return ".txt";
  return "";
}

function uploadAttachmentFile(req) {
  const dataB64 = typeof req.data === "string" ? req.data : "";
  if (!dataB64) return { ok: false, error: "empty attachment data" };
  const buf = Buffer.from(dataB64, "base64");
  if (!buf.length || buf.length > MAX_READ_IMAGE_BYTES) {
    return { ok: false, error: "attachment size out of range (max 12MB)" };
  }
  let baseName = path.basename(String(req.name || "attachment").replace(/\\/g, "/"));
  baseName = baseName.replace(/[^A-Za-z0-9._\-\u4e00-\u9fff]/g, "_").replace(/^\.+/, "");
  if (!baseName) baseName = "attachment";
  if (!path.extname(baseName)) {
    const inferred = extFromMime(req.mimeType);
    if (inferred) baseName += inferred;
  }
  if (baseName.length > 80) {
    const ext = path.extname(baseName);
    baseName = baseName.slice(0, Math.max(1, 80 - ext.length)) + ext;
  }

  let attDir = "";
  if (req.sessionPath && String(req.sessionPath).trim()) {
    const sp = path.resolve(expandHome(String(req.sessionPath).trim()));
    attDir = path.join(path.dirname(sp), "attachments");
  } else {
    attDir = path.join(sessionsRoot(), "attachments");
  }
  fs.mkdirSync(attDir, { recursive: true });
  const now = new Date();
  const pad2 = (n) => String(n).padStart(2, "0");
  const stamp =
    `${now.getFullYear()}${pad2(now.getMonth() + 1)}${pad2(now.getDate())}-` +
    `${pad2(now.getHours())}${pad2(now.getMinutes())}${pad2(now.getSeconds())}`;
  const rnd = crypto.randomBytes(2).toString("hex");
  const finalName = `att-${stamp}-${rnd}-${baseName}`;
  const dst = path.join(attDir, finalName);
  fs.writeFileSync(dst, buf);
  logLine(`upload_attachment ${finalName} (${buf.length} bytes) -> ${dst}`);
  return { ok: true, path: dst, name: finalName, size: buf.length };
}

const server = http.createServer((req, res) => {
  const webRoot = resolveWebRoot();
  if (webRoot && (req.method === "GET" || req.method === "HEAD")) {
    let rawUrl = String(req.url || "/");
    const qidx = rawUrl.indexOf("?");
    if (qidx >= 0) rawUrl = rawUrl.slice(0, qidx);
    try {
      rawUrl = decodeURIComponent(rawUrl);
    } catch (e) {
      res.writeHead(400, { "Content-Type": "text/plain", Connection: "close" });
      res.end("Bad Request\n");
      return;
    }
    if (rawUrl === "/" || rawUrl === "/web" || rawUrl === "/web/") rawUrl = "/index.html";
    else if (rawUrl.startsWith("/web/")) rawUrl = rawUrl.slice(4);
    const rel = rawUrl.replace(/^\/+/, "");
    const target = path.resolve(webRoot, rel);
    const rootResolved = path.resolve(webRoot);
    if (target !== rootResolved && !target.startsWith(rootResolved + path.sep)) {
      res.writeHead(403, { "Content-Type": "text/plain", Connection: "close" });
      res.end("Forbidden\n");
      return;
    }
    let st;
    try {
      st = fs.statSync(target);
    } catch (e) {
      res.writeHead(404, { "Content-Type": "text/plain", Connection: "close" });
      res.end("Not Found\n");
      return;
    }
    if (!st.isFile()) {
      res.writeHead(404, { "Content-Type": "text/plain", Connection: "close" });
      res.end("Not Found\n");
      return;
    }
    const headers = {
      "Content-Type": webMimeType(target),
      "Content-Length": st.size,
      "Cache-Control": "no-cache",
    };
    res.writeHead(200, headers);
    if (req.method === "HEAD") {
      res.end();
      return;
    }
    fs.createReadStream(target).pipe(res);
    return;
  }
  res.writeHead(426, {
    "Content-Type": "text/plain",
    Upgrade: "websocket",
    Connection: "close",
  });
  res.end("WebSocket Upgrade Required\n");
});

server.on("clientError", (err, socket) => {
  logLine("http clientError " + (err && err.message ? err.message : String(err)));
  try {
    socket.destroy();
  } catch (e) {
    /* ignore */
  }
});

server.on("upgrade", (req, socket, head) => {
  socket.setNoDelay && socket.setNoDelay(true);
  const upgrade = String(req.headers.upgrade || "").toLowerCase();
  const key = req.headers["sec-websocket-key"];
  const version = String(req.headers["sec-websocket-version"] || "");
  if (upgrade !== "websocket" || typeof key !== "string" || !key.trim() || version !== "13") {
    try {
      socket.write("HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n");
    } catch (e) {
      /* ignore */
    }
    try {
      socket.destroy();
    } catch (e) {
      /* ignore */
    }
    return;
  }
  const accept = crypto
    .createHash("sha1")
    .update(key.trim() + WS_GUID)
    .digest("base64");
  const resp =
    "HTTP/1.1 101 Switching Protocols\r\n" +
    "Upgrade: websocket\r\n" +
    "Connection: Upgrade\r\n" +
    "Sec-WebSocket-Accept: " +
    accept +
    "\r\n\r\n";
  try {
    socket.write(resp);
  } catch (e) {
    try {
      socket.destroy();
    } catch (e2) {
      /* ignore */
    }
    return;
  }
  const ws = createWsConn(socket, head);
  handleWsConnection(ws);
});

loadGroupsFromDisk();

server.listen(PORT, BIND, () => {
  logLine(`listen ws://${BIND}:${PORT} sessions=${sessionsRoot()}`);
  writeUiNonceFile();
  console.log(`piGui agent listening on ws://${BIND}:${PORT}`);
  startMdns();
});
