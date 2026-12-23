// 测试用假 pi（会话切换 UI 自动化）：只实现 piGui 用到的 RPC，行为确定、不连模型。
// 用法（piGui 的 PIGUI_PI_CMD）：node tools/fakepi_switch.js [--session <path>]
// 环境变量：
//   FAKEPI_LOG=<file>           记录 start / switch / fail-switch，供自动化断言
//   FAKEPI_BUSY=1               所有进程都报 isStreaming=true（用来测“前台在跑 → 另起进程绑定”）
//   FAKEPI_FAIL_SUBSTR=<文本>   第一次切到路径含该文本的会话时返回 success:false（测失败回滚）
//   FAKEPI_AUTO_SESSION_ROOT=<目录> 启动时若没有 --session，则在该目录下自动建一条
//                                    会话文件并当成当前会话（测远程新建文件夹后会话出现）
//   FAKEPI_AUTO_SESSION_ON_PROMPT=1 配合 AUTO_SESSION_ROOT：启动时只返回会话路径、不写文件，
//                                    收到第一条 prompt 才真正写盘（模拟真实 pi 延迟落盘）
const fs = require("fs");
const path = require("path");

const args = process.argv.slice(2);
function argVal(name) {
  const i = args.indexOf(name);
  return i >= 0 && i + 1 < args.length ? args[i + 1] : null;
}
const sessionArg = argVal("--session");
const logFile = process.env.FAKEPI_LOG || "";
const busy = process.env.FAKEPI_BUSY === "1";
const failSubstr = (process.env.FAKEPI_FAIL_SUBSTR || "").toLowerCase();

let currentSession = sessionArg || null;
let autoPending = null;
let failedOnce = false;
let streaming = busy;

function logLine(s) {
  if (!logFile) return;
  try {
    fs.appendFileSync(logFile, s + "\n");
  } catch (e) {
    /* ignore */
  }
}
function writeAutoSession(info) {
  try {
    fs.mkdirSync(info.dir, { recursive: true });
    const ts = new Date().toISOString();
    const lines = [
      { type: "session", version: 3, id: info.id, timestamp: ts, cwd: info.cwd },
      {
        type: "message",
        id: "m-" + info.stamp,
        parentId: null,
        timestamp: ts,
        message: { role: "user", content: [{ type: "text", text: "Remote new session" }] },
      },
    ];
    fs.writeFileSync(info.file, lines.map((x) => JSON.stringify(x)).join("\n") + "\n", "utf8");
    logLine("auto session=" + info.file + " cwd=" + info.cwd);
  } catch (e) {
    logLine("auto session failed: " + String(e && e.message ? e.message : e));
  }
}
function ensureAutoSession() {
  const root = process.env.FAKEPI_AUTO_SESSION_ROOT || "";
  if (currentSession || !root) return;
  const cwd = process.cwd();
  const stamp = String(process.pid) + "-" + String(Date.now());
  const info = {
    cwd,
    stamp,
    id: "auto-" + stamp,
    dir: path.join(root, "auto-" + stamp),
    file: path.join(root, "auto-" + stamp, "auto-" + stamp + ".jsonl"),
  };
  if (process.env.FAKEPI_AUTO_SESSION_ON_PROMPT === "1") {
    autoPending = info;
    currentSession = info.file; /* 路径已确定但文件还没写盘，模拟真实 pi */
    logLine("auto pending session=" + info.file + " cwd=" + cwd);
    return;
  }
  writeAutoSession(info);
  currentSession = info.file;
}
function send(obj) {
  process.stdout.write(JSON.stringify(obj) + "\n");
}
function messagesFor(session) {
  const imagePath = (process.env.FAKEPI_IMAGE_PATH || "").replace(/\\/g, "/");
  if (imagePath) {
    return [
      { role: "user", content: [{ type: "text", text: "show image" }] },
      {
        role: "assistant",
        content: [{ type: "text", text: "![color_test](" + imagePath + ")" }],
      },
    ];
  }
  if (!session) return [];
  const label = path.basename(session);
  return [
    { role: "user", content: [{ type: "text", text: "user message " + label }] },
    { role: "assistant", content: [{ type: "text", text: "assistant reply " + label }] },
  ];
}
function baseState() {
  return {
    model: { id: "fake-model", name: "Fake Model", provider: "fake", contextWindow: 200000 },
    thinkingLevel: "medium",
    isStreaming: streaming,
    isCompacting: false,
    sessionFile: currentSession,
    sessionId: "fake-session",
    autoCompactionEnabled: true,
    messageCount: currentSession ? 2 : 0,
    pendingMessageCount: 0,
  };
}

function respond(req) {
  const cmd = req && req.type;
  if (cmd === "get_state") {
    logLine(`get_state session=${currentSession || ""} isStreaming=${streaming}`);
    send({ type: "response", id: req.id, command: cmd, success: true, data: baseState() });
    return;
  }
  if (cmd === "get_messages") {
    logLine(`get_messages session=${currentSession || ""}`);
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: { messages: messagesFor(currentSession) },
    });
    return;
  }
  if (cmd === "get_available_models") {
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: {
        models: [
          { provider: "fake", id: "fake-model", name: "Fake Model", contextWindow: 200000 },
          { provider: "fake", id: "fake-pro", name: "Fake Pro", contextWindow: 1000000 },
        ],
      },
    });
    return;
  }
  if (cmd === "get_available_thinking_levels") {
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: { levels: ["off", "minimal", "low", "medium", "high"] },
    });
    return;
  }
  if (cmd === "get_commands") {
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: { commands: [{ name: "compact", description: "compact context" }] },
    });
    return;
  }
  if (cmd === "get_session_stats") {
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: {
        contextWindow: 200000,
        tokens: { total: 12000 },
        contextUsage: { tokens: 4000, contextWindow: 200000, percent: 2 },
      },
    });
    return;
  }
  if (cmd === "switch_session") {
    const target = req.sessionPath || "";
    if (failSubstr && !failedOnce && target.toLowerCase().indexOf(failSubstr) >= 0) {
      failedOnce = true;
      logLine(`fail-switch to=${target}`);
      send({
        type: "response",
        id: req.id,
        command: cmd,
        success: false,
        error: "simulated switch failure",
      });
      return;
    }
    currentSession = target;
    logLine(`switch to=${target}`);
    send({ type: "response", id: req.id, command: cmd, success: true, data: { cancelled: false } });
    return;
  }
  if (cmd === "new_session") {
    const dir = process.env.FAKEPI_SESSION_DIR || "";
    currentSession = dir
      ? path.join(dir, "new-" + process.pid + "-" + Date.now() + ".jsonl")
      : null;
    logLine(`new session=${currentSession || ""}`);
    send({ type: "response", id: req.id, command: cmd, success: true, data: { cancelled: false } });
    return;
  }
  if (cmd === "prompt" || cmd === "follow_up") {
    logLine(`prompt ${cmd}`);
    if (autoPending) {
      writeAutoSession(autoPending);
      autoPending = null;
    }
    streaming = true;
    send({ type: "response", id: req.id, command: cmd, success: true, data: { disposition: "started" } });
    send({ type: "agent_start" });
    return;
  }
  if (cmd === "abort") {
    streaming = false;
    send({ type: "response", id: req.id, command: cmd, success: true, data: {} });
    send({ type: "agent_settled", aborted: true });
    return;
  }
  send({ type: "response", id: req && req.id, command: cmd, success: true, data: {} });
}

ensureAutoSession();
logLine(`start session=${sessionArg || ""}`);

process.stdin.setEncoding("utf8");
let buf = "";
process.stdin.on("data", (chunk) => {
  buf += chunk;
  let idx;
  while ((idx = buf.indexOf("\n")) >= 0) {
    const line = buf.slice(0, idx).trim();
    buf = buf.slice(idx + 1);
    if (!line) continue;
    let req = null;
    try {
      req = JSON.parse(line);
    } catch (e) {
      continue;
    }
    respond(req);
  }
});
process.stdin.on("close", () => process.exit(0));
