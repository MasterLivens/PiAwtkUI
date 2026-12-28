#!/usr/bin/env node
// M2 测试用假 hermes ACP 服务：长驻 JSON-RPC 2.0 stdio 进程。
// 支持 initialize / session/new / session/prompt / session/cancel，并通过 session/update 通知流式回传。
const fs = require("fs");
const logFile = process.env.FAKEHERMES_LOG || "";

function log(s) {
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
function notify(params) {
  send({ jsonrpc: "2.0", method: "session/update", params });
}

let sessionSeq = 0;
let cancelledSessions = new Set();

function handle(msg) {
  const id = msg.id;
  const method = msg.method;
  const params = msg.params || {};
  if (method === undefined) {
    /* 客户端响应（如 session/request_permission 的结果） */
    const res = msg.result || {};
    const outcome = (res.outcome && res.outcome.outcome) || "";
    log(`perm_response id=${id} outcome=${outcome}`);
    return;
  }
  if (method === "initialize") {
    send({ jsonrpc: "2.0", id, result: { protocolVersion: 1, agentInfo: { name: "fake-hermes" } } });
    return;
  }
  if (method === "session/new") {
    const sessionId = "acp-" + ++sessionSeq;
    const servers = Array.isArray(params.mcpServers) ? params.mcpServers.map((s) => s.name || "?") : [];
    log(`session/new mcpServers=${servers.join(",")}`);
    send({ jsonrpc: "2.0", id, result: { sessionId } });
    return;
  }
  if (method === "session/prompt") {
    const sessionId = params.sessionId;
    const promptBlock = (params.prompt && params.prompt[0]) || {};
    const text = promptBlock.text || "";
    log(`acp prompt session=${sessionId} text=${text}`);
    if (text.includes("REVIEW_VERDICT_MODE")) {
      const approved = /FIXED/.test(text);
      const body = approved
        ? "## Review Verdict: APPROVE\n\n### Summary\n- hermes 复审通过\n\n### Findings\n- （无）"
        : "## Review Verdict: REQUEST_CHANGES\n\n### Summary\n- hermes 发现 P2 建议\n\n### Findings\n1. **[P2]** `main.c:3` — 命名不清晰\n   - **问题**：变量名模糊\n   - **建议**：重命名为 indexCount";
      setTimeout(() => {
        /* 主动发一个写权限请求，供客户端测试 review 只读拦截（应在 review 下返回 reject_once） */
        send({
          jsonrpc: "2.0",
          id: 9001,
          method: "session/request_permission",
          params: { sessionId, toolCall: { toolCallId: "tc-write", title: "write_file" } },
        });
        notify({ sessionId, update: { sessionUpdate: "agent_message_chunk", content: { type: "text", text: body } } });
        send({ jsonrpc: "2.0", id, result: { stopReason: "end_turn" } });
      }, 20);
      return;
    }
    setTimeout(() => {
      send({
        jsonrpc: "2.0",
        id: 9002,
        method: "session/request_permission",
        params: { sessionId, toolCall: { toolCallId: "tc-write2", title: "write_file" } },
      });
      notify({
        sessionId,
        update: { sessionUpdate: "agent_message_chunk", content: { type: "text", text: "hermes:" } },
      });
      notify({
        sessionId,
        update: { sessionUpdate: "agent_message_chunk", content: { type: "text", text } },
      });
      notify({
        sessionId,
        update: {
          sessionUpdate: "tool_call",
          toolCallId: "tc-1",
          title: "bash",
          kind: "tool",
          rawInput: { command: "echo hi" },
        },
      });
      notify({
        sessionId,
        update: {
          sessionUpdate: "tool_call_update",
          toolCallId: "tc-1",
          title: "bash",
          status: "completed",
          rawOutput: "hi",
        },
      });
      send({ jsonrpc: "2.0", id, result: { stopReason: "end_turn" } });
    }, 30);
    return;
  }
  if (method === "session/cancel") {
    cancelledSessions.add(params.sessionId);
    send({ jsonrpc: "2.0", id, result: {} });
    return;
  }
  if (id !== undefined) {
    send({ jsonrpc: "2.0", id, result: {} });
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
    let msg;
    try {
      msg = JSON.parse(line);
    } catch (e) {
      continue;
    }
    handle(msg);
  }
});
process.stdin.on("close", () => process.exit(0));
