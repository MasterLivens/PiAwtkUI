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
//   FAKEPI_URL_IMAGE_RESULT=1   发一轮工具调用：tool result 里带 https://.../*.png、//host/*.png、
//                                UNC 路径（回归：扫描图片路径时把 URL 当 UNC 网络路径卡死界面）
//   FAKEPI_URL_TRIGGER_FILE=<file> 配合上一个开关：等测试创建该文件后才发事件（避免和启动竞争）
//   FAKEPI_STRESS_EVENTS=1      带 --session 启动的进程模拟真实工作轮次：持续产出 thinking/text 流式更新、
//                               工具调用开始/更新/结束（多会话并发压力测试）
//   FAKEPI_STRESS_WORK_MS=<n>   压力轮持续多久后 agent_settled（默认 30000，测试期间保持一直工作）
//   FAKEPI_SETTLE_AFTER_MS=<n> 配合 FAKEPI_SETTLE_SUBSTR：路径包含该子串的 --session 进程
//                               在 n ms 后发 agent_settled（测后台会话完成 toast / 切换竞争）
//   FAKEPI_QUEUE_TEST=1        模拟 pi 的 followUp 排队语义：在跑的 prompt 回 disposition=queued
//                               并推 queue_update；clear_queue 清队列并回执；steer 记录到对应会话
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
const queueTest = process.env.FAKEPI_QUEUE_TEST === "1";
let queueFollow = [];
let queueSteer = [];
function sessBase() {
  return currentSession ? path.basename(currentSession) : "";
}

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
  if (cmd === "clear_queue" && queueTest) {
    queueFollow = [];
    queueSteer = [];
    logLine(`clear_queue session=${sessBase()}`);
    send({ type: "queue_update", steering: [], followUp: [] });
    send({ type: "response", id: req.id, command: cmd, success: true, data: {} });
    return;
  }
  if (cmd === "prompt" || cmd === "follow_up") {
    logLine(`prompt ${cmd}`);
    if (autoPending) {
      writeAutoSession(autoPending);
      autoPending = null;
    }
    if (queueTest) {
      const behavior = req.streamingBehavior || "";
      const msg = req.message || "";
      if (!streaming) {
        /* 空闲（例如刚 abort 完）收到 prompt：立即开始新的一轮 */
        streaming = true;
        send({ type: "agent_start" });
        logLine(`started session=${sessBase()} msg=${msg}`);
        send({
          type: "response",
          id: req.id,
          command: cmd,
          success: true,
          data: { disposition: "started" },
        });
        return;
      }
      if (behavior === "steer") {
        queueSteer.push(msg);
        send({ type: "queue_update", steering: queueSteer.slice(), followUp: queueFollow.slice() });
        logLine(`steer session=${sessBase()} msg=${msg}`);
        send({
          type: "response",
          id: req.id,
          command: cmd,
          success: true,
          data: { disposition: "queued" },
        });
        return;
      }
      queueFollow.push(msg);
      send({ type: "queue_update", steering: queueSteer.slice(), followUp: queueFollow.slice() });
      logLine(`queued session=${sessBase()} msg=${msg}`);
      send({
        type: "response",
        id: req.id,
        command: cmd,
        success: true,
        data: { disposition: "queued" },
      });
      return;
    }
    streaming = true;
    send({ type: "response", id: req.id, command: cmd, success: true, data: { disposition: "started" } });
    send({ type: "agent_start" });
    return;
  }
  if (cmd === "abort") {
    streaming = false;
    if (queueTest) logLine(`abort session=${sessBase()}`);
    send({ type: "response", id: req.id, command: cmd, success: true, data: {} });
    send({ type: "agent_settled", aborted: true });
    return;
  }
  send({ type: "response", id: req && req.id, command: cmd, success: true, data: {} });
}

function emitUrlImageRound() {
  const resultText = [
    "pipeline_tag: image-text-to-text",
    "thumbnail: https://huggingface.co/Cyclade-AI/cyclade-1/resolve/main/assets/01-hero-cyclade.png",
    "![hero](https://huggingface.co/Cyclade-AI/cyclade-1/resolve/main/assets/01-hero-cyclade.png)",
    "![proto](//huggingface.co/Cyclade-AI/cyclade-1/resolve/main/assets/02.png)",
    "![unc](\\\\server\\share\\assets\\03.png)",
    "![rel](./assets/04-hero.png)",
  ].join("\n") + "\n" + "filler text for a long tool result\n".repeat(300);
  streaming = true;
  send({ type: "agent_start" });
  send({
    type: "tool_execution_start",
    toolCallId: "url-img-1",
    toolName: "bash",
    args: { command: "cat README.md" },
  });
  setTimeout(() => {
    send({
      type: "tool_execution_end",
      toolCallId: "url-img-1",
      toolName: "bash",
      result: { content: [{ type: "text", text: resultText }] },
      isError: false,
      durationMs: 120,
    });
    logLine(`url-image-result emitted len=${resultText.length}`);
    setTimeout(() => {
      streaming = false;
      send({ type: "agent_settled", aborted: false });
      logLine("url-image-result settled");
    }, 300);
  }, 150);
}

if (process.env.FAKEPI_URL_IMAGE_RESULT === "1") {
  const trigger = process.env.FAKEPI_URL_TRIGGER_FILE || "";
  let started = false;
  const begin = () => {
    if (started) return;
    started = true;
    setTimeout(emitUrlImageRound, 120);
  };
  if (trigger) {
    const iv = setInterval(() => {
      if (fs.existsSync(trigger)) {
        clearInterval(iv);
        begin();
      }
    }, 50);
  } else {
    setTimeout(begin, 300);
  }
}

function startStress() {
  if (process.env.FAKEPI_STRESS_EVENTS !== "1" || !sessionArg) return;
  const tag = path.basename(sessionArg);
  const workMs = parseInt(process.env.FAKEPI_STRESS_WORK_MS || "30000", 10);
  let step = 0;
  let timer = null;
  streaming = true;
  send({ type: "agent_start" });
  logLine(`stress start session=${tag}`);

  const emitStep = () => {
    if (!streaming) return;
    step++;
    const think = `WORK-THINK-${tag}-${step}`;
    const text = `WORK-TEXT-${tag}-${step}`;
    const toolId = `stress-tool-${tag}-${step}`;
    const baseMsg = { role: "assistant", content: [] };
    send({ type: "message_start", message: baseMsg });
    send({
      type: "message_update",
      message: baseMsg,
      assistantMessageEvent: { type: "thinking_start" },
    });
    send({
      type: "message_update",
      message: baseMsg,
      assistantMessageEvent: { type: "thinking_delta", delta: think },
    });
    send({
      type: "message_update",
      message: baseMsg,
      assistantMessageEvent: { type: "thinking_end", content: think },
    });
    send({
      type: "message_update",
      message: baseMsg,
      assistantMessageEvent: { type: "text_start" },
    });
    send({
      type: "message_update",
      message: baseMsg,
      assistantMessageEvent: { type: "text_delta", delta: text },
    });
    send({
      type: "message_update",
      message: baseMsg,
      assistantMessageEvent: { type: "text_end", content: text },
    });
    send({
      type: "message_end",
      message: { role: "assistant", content: [{ type: "text", text }] },
    });
    send({
      type: "tool_execution_start",
      toolCallId: toolId,
      toolName: "bash",
      args: { command: `echo ${tag} ${step}` },
    });
    send({
      type: "tool_execution_update",
      toolCallId: toolId,
      partialResult: { content: [{ type: "text", text: `WORK-PARTIAL-${tag}-${step}` }] },
    });
    send({
      type: "tool_execution_end",
      toolCallId: toolId,
      toolName: "bash",
      result: { content: [{ type: "text", text: `WORK-RESULT-${tag}-${step}` }] },
      isError: false,
      durationMs: 100,
    });
    logLine(`stress step session=${tag} step=${step}`);
  };

  setTimeout(() => {
    emitStep();
    timer = setInterval(emitStep, 500);
  }, 100);
  setTimeout(() => {
    if (timer) clearInterval(timer);
    timer = null;
    if (!streaming) return;
    streaming = false;
    send({ type: "agent_settled", aborted: false });
    logLine(`stress settled session=${tag} steps=${step}`);
  }, workMs);
}

ensureAutoSession();
logLine(`start session=${sessionArg || ""}`);
startStress();
{
  const settleMs = parseInt(process.env.FAKEPI_SETTLE_AFTER_MS || "0", 10);
  const settleSub = process.env.FAKEPI_SETTLE_SUBSTR || "";
  if (settleMs > 0 && sessionArg && (!settleSub || sessionArg.includes(settleSub))) {
    setTimeout(() => {
      if (!streaming) return;
      streaming = false;
      send({ type: "agent_settled", aborted: false });
      logLine(`auto settled session=${path.basename(sessionArg)}`);
    }, settleMs);
  }
}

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
