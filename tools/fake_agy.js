#!/usr/bin/env node
// M2 测试用假 agy CLI：模拟 `agy -p --output-format json <prompt>` 输出 JSON 事件流。
const fs = require("fs");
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

if (prompt.includes("REVIEW_VERDICT_MODE")) {
  const approved = /FIXED/.test(prompt);
  const body = approved
    ? "## Review Verdict: APPROVE\n\n### Summary\n- antigravity 复审通过\n\n### Findings\n- （无）"
    : "## Review Verdict: REQUEST_CHANGES\n\n### Summary\n- antigravity 发现 P1 问题\n\n### Findings\n1. **[P1]** `main.c:2` — 边界条件错误\n   - **问题**：off-by-one\n   - **建议**：修正范围判断";
  out({ conversationId: "conv-review" });
  out({ text: body });
  process.exit(0);
}

out({ conversationId: "conv-1" });
out({ type: "message.delta", delta: "agy:" });
out({ type: "message.delta", delta: prompt });
out({ type: "tool_call", id: "tc-1", name: "read_file", args: { path: "x" } });
out({ type: "tool_result", id: "tc-1", tool: "read_file", output: "ok" });
out({ type: "done" });
process.exit(0);
