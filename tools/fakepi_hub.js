#!/usr/bin/env node
// Session Hub 集成测试用假 pi：完整模拟 prompt 生命周期（含 user message_start、
// assistant 流式 delta、工具调用、agent_settled）以及 get_entries / get_messages / get_state。
const fs = require("fs");
const path = require("path");

const args = process.argv.slice(2);
function argVal(name) {
  const i = args.indexOf(name);
  return i >= 0 && i + 1 < args.length ? args[i + 1] : null;
}
const sessionArg = argVal("--session") || "";
const logFile = process.env.FAKEPI_LOG || "";

function logLine(s) {
  if (!logFile) return;
  try {
    fs.appendFileSync(logFile, s + "\n");
  } catch (e) {
    /* ignore */
  }
}

function send(obj) {
  process.stdout.write(JSON.stringify(obj) + "\n");
}

const history = [];
let turnSeq = 0;
let forkSeq = 0;
let curSessionFile = sessionArg || "";
if (!curSessionFile && process.env.FAKEPI_NEW_SESSION_FILE) {
  curSessionFile = process.env.FAKEPI_NEW_SESSION_FILE;
  try {
    fs.mkdirSync(path.dirname(curSessionFile), { recursive: true });
    if (!fs.existsSync(curSessionFile)) {
      fs.writeFileSync(
        curSessionFile,
        JSON.stringify({ type: "session", version: 3, id: "ephemeral-1", cwd: process.cwd() }) + "\n",
        "utf8"
      );
    }
  } catch (e) {
    /* ignore */
  }
}
let curThinkingLevel = "medium";
let pendingQuestionId = null;
let pendingQuestionTurn = 0;

logLine(`start pid=${process.pid} session=${sessionArg}`);

function handleCommand(req) {
  const cmd = req && req.type;
  if (cmd === "get_state") {
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: {
        model: { id: "fake-hub", name: "Fake Hub", provider: "fake", contextWindow: 200000 },
        thinkingLevel: curThinkingLevel,
        isStreaming: false,
        sessionFile: curSessionFile || null,
        sessionId: "hub-test",
        messageCount: history.length,
      },
    });
    return;
  }
  if (cmd === "get_entries") {
    const entries = history.map((m, idx) => ({
      type: "message",
      id: "e-" + (idx + 1),
      parentId: idx === 0 ? null : "e-" + idx,
      message: m,
    }));
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: {
        entries,
        leafId: entries.length ? entries[entries.length - 1].id : null,
      },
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
          { provider: "fake", id: "fake-hub", name: "Fake Hub", contextWindow: 200000 },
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
      data: { levels: ["off", "low", "medium", "high"] },
    });
    return;
  }
  if (cmd === "get_commands") {
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: { commands: [] },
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
        tokens: { total: 1000 },
        contextUsage: { tokens: 500, contextWindow: 200000, percent: 1 },
      },
    });
    return;
  }
  if (cmd === "get_messages") {
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: { messages: history.slice() },
    });
    return;
  }
  if (cmd === "extension_ui_response") {
    const val = req.cancelled ? "(cancelled)" : (req.confirmed !== undefined ? (req.confirmed ? "Yes" : "No") : String(req.value || ""));
    logLine(`ext_ui_response id=${req.id || ""} val=${val}`);
    if (pendingQuestionId && req.id === pendingQuestionId) {
      pendingQuestionId = null;
      const replyText = `answered:${val}`;
      const asstMsg = { role: "assistant", content: [{ type: "text", text: replyText }] };
      history.push(asstMsg);
      send({ type: "message_start", message: { role: "assistant", content: [] } });
      send({
        type: "message_update",
        message: { role: "assistant", content: [] },
        assistantMessageEvent: { type: "text_delta", contentIndex: 0, delta: replyText },
      });
      send({ type: "message_end", message: asstMsg });
      send({ type: "agent_settled", aborted: false });
    }
    return;
  }
  if (cmd === "get_fork_messages") {
    const msgs = [];
    history.forEach((m, idx) => {
      if (m.role === "user") {
        msgs.push({ entryId: "e-" + (idx + 1), text: (m.content && m.content[0] && m.content[0].text) || "" });
      }
    });
    send({ type: "response", id: req.id, command: cmd, success: true, data: { messages: msgs } });
    return;
  }
  if (cmd === "clone" || cmd === "fork") {
    forkSeq++;
    logLine(`${cmd} seq=${forkSeq} entryId=${req.entryId || ""}`);
    if (curSessionFile) {
      const dir = path.dirname(curSessionFile);
      const nextFile = path.join(dir, `fork_${forkSeq}_${path.basename(curSessionFile)}`);
      try {
        const hdr = JSON.stringify({ type: "session", version: 3, id: `fork-${forkSeq}`, cwd: process.cwd() }) + "\n";
        fs.writeFileSync(nextFile, hdr, "utf8");
        curSessionFile = nextFile;
      } catch (e) {
        /* ignore */
      }
    }
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: { cancelled: false, sessionFile: curSessionFile || null },
    });
    return;
  }
  if (cmd === "prompt" || cmd === "steer" || cmd === "follow_up") {
    const text = String(req.message || "");
    if (text.includes("queue_only")) {
      logLine(`prompt queued text=${text}`);
      send({
        type: "response",
        id: req.id,
        command: cmd,
        success: true,
        data: { disposition: "queued" },
      });
      return;
    }
    const t = ++turnSeq;
    logLine(`prompt turn=${t} text=${text}`);
    const nativeFirst = process.env.FAKEPI_NATIVE_USER_FIRST === "1";
    const userMsg = { role: "user", content: [{ type: "text", text }] };
    if (nativeFirst) {
      send({ type: "agent_start" });
      send({ type: "message_start", message: userMsg });
      send({ type: "message_end", message: userMsg });
    }
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: { disposition: "started" },
    });
    history.push(userMsg);

    if (text.includes("ask_question")) {
      pendingQuestionId = `q-${t}`;
      pendingQuestionTurn = t;
      send({ type: "agent_start" });
      send({ type: "message_start", message: userMsg });
      send({ type: "message_end", message: userMsg });
      send({
        type: "extension_ui_request",
        id: pendingQuestionId,
        method: "select",
        title: "Pick target environment",
        options: ["Option Alpha", "Option Beta"],
      });
      return;
    }

    const replyText = `echo:${t}:${text}`;
    const asstMsg = { role: "assistant", content: [{ type: "text", text: replyText }] };
    history.push(asstMsg);

    send({ type: "agent_start" });
    /* 真实 pi 会发一条 role=user 的 message_start，Hub 应抑制它避免重复 */
    if (!nativeFirst) {
      send({ type: "message_start", message: userMsg });
      send({ type: "message_end", message: userMsg });
    }
    send({ type: "message_start", message: { role: "assistant", content: [] } });
    send({
      type: "message_update",
      message: { role: "assistant", content: [] },
      assistantMessageEvent: { type: "text_start", contentIndex: 0 },
    });
    send({
      type: "message_update",
      message: { role: "assistant", content: [] },
      assistantMessageEvent: { type: "text_delta", contentIndex: 0, delta: `echo:${t}:` },
    });
    send({
      type: "message_update",
      message: { role: "assistant", content: [] },
      assistantMessageEvent: { type: "text_delta", contentIndex: 0, delta: text },
    });
    send({
      type: "message_update",
      message: { role: "assistant", content: [] },
      assistantMessageEvent: { type: "text_end", contentIndex: 0, content: replyText },
    });
    send({ type: "message_end", message: asstMsg });
    send({
      type: "tool_execution_start",
      toolCallId: `tc-${t}`,
      toolName: "bash",
      args: { command: `echo ${t}` },
    });
    send({
      type: "tool_execution_end",
      toolCallId: `tc-${t}`,
      toolName: "bash",
      result: { content: [{ type: "text", text: `out-${t}` }] },
      isError: false,
      durationMs: 12,
    });
    send({ type: "agent_settled", aborted: false });
    return;
  }
  if (cmd === "set_thinking_level") {
    if (req.level) curThinkingLevel = String(req.level);
    send({ type: "response", id: req.id, command: cmd, success: true, data: {} });
    return;
  }
  if (cmd === "abort") {
    logLine("abort");
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: {},
    });
    return;
  }
  if (cmd === "echo_id") {
    send({
      type: "response",
      id: req.id,
      command: cmd,
      success: true,
      data: { tag: req.tag || "" },
    });
    return;
  }
  send({ type: "response", id: req.id, command: cmd, success: true, data: {} });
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
    let req;
    try {
      req = JSON.parse(line);
    } catch (e) {
      continue;
    }
    handleCommand(req);
  }
});
process.stdin.on("close", () => {
  logLine(`stdin_close pid=${process.pid}`);
  process.exit(0);
});
process.on("SIGTERM", () => {
  logLine(`sigterm pid=${process.pid}`);
  process.exit(0);
});
