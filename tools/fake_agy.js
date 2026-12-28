#!/usr/bin/env node
// M2 测试用假 agy CLI：模拟 `agy -p --output-format json <prompt>` 输出 JSON 事件流。
const fs = require("fs");
const { spawnSync } = require("child_process");
const args = process.argv.slice(2);
const logFile = process.env.FAKEAGY_LOG || "";

function log(s) {
  if (!logFile) return;
  try {
    fs.appendFileSync(logFile, s + "\n");
  } catch (e) {
    /* ignore */
  }
}
function out(obj) {
  process.stdout.write(JSON.stringify(obj) + "\n");
}

const prompt = args[args.length - 1] || "";
log(`agy args=${JSON.stringify(args)} prompt=${prompt}`);

function readRtIfRequested(p) {
  const m = /READ_RT_FILE:(\S+)/.exec(p || "");
  if (!m) return "";
  const helper = process.env.PIGUI_RT_HELPER || "";
  if (!helper) return "\n[rt] helper not set";
  const r = spawnSync(process.execPath, [helper, "read", m[1]], {
    env: process.env,
    encoding: "utf8",
    timeout: 15000,
  });
  let content = "";
  try {
    const j = JSON.parse(String(r.stdout || "{}"));
    content = j && j.ok ? j.content : "";
  } catch (e) {
    content = String(r.stdout || "");
  }
  return "\nRT_CONTENT:" + content;
}
const rtExtra = readRtIfRequested(prompt);

if (prompt.includes("REVIEW_VERDICT_MODE")) {
  const approved = /FIXED/.test(prompt);
  const body = approved
    ? "## Review Verdict: APPROVE\n\n### Summary\n- antigravity 复审通过\n\n### Findings\n- （无）"
    : "## Review Verdict: REQUEST_CHANGES\n\n### Summary\n- antigravity 发现 P1 问题\n\n### Findings\n1. **[P1]** `main.c:2` — 边界条件错误\n   - **问题**：off-by-one\n   - **建议**：修正范围判断" + rtExtra;
  out({ conversationId: "conv-review" });
  out({ text: body });
  process.exit(0);
}

out({ conversationId: "conv-1" });
out({ type: "message.delta", delta: "agy:" });
out({ type: "message.delta", delta: prompt });
if (rtExtra) out({ type: "message.delta", delta: rtExtra });
out({ type: "tool_call", id: "tc-1", name: "read_file", args: { path: "x" } });
out({ type: "tool_result", id: "tc-1", tool: "read_file", output: "ok" });
out({ type: "done" });
process.exit(0);
