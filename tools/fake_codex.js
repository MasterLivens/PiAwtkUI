#!/usr/bin/env node
// M2 测试用假 codex CLI：模拟 `codex exec --json [--sandbox read-only] <prompt>` 输出 JSONL 事件流。
const fs = require("fs");
const args = process.argv.slice(2);
const logFile = process.env.FAKECODEX_LOG || "";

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
const isResume = args.includes("resume");
const sandboxIdx = args.indexOf("--sandbox");
const sandbox = sandboxIdx >= 0 ? args[sandboxIdx + 1] : "";
const threadId = isResume ? args[args.indexOf("resume") + 1] : "fake-thread-1";

log(`codex args=${JSON.stringify(args)} prompt=${prompt} sandbox=${sandbox} resume=${isResume}`);

if (prompt.includes("REVIEW_VERDICT_MODE")) {
  const approved = /FIXED/.test(prompt);
  const verdict = approved ? "APPROVE" : "REQUEST_CHANGES";
  const body = approved
    ? "## Review Verdict: APPROVE\n\n### Summary\n- 修复已确认，无 P0/P1 问题\n\n### Findings\n- （无）"
    : "## Review Verdict: REQUEST_CHANGES\n\n### Summary\n- 发现 1 处 P1 问题\n\n### Findings\n1. **[P1]** `main.c:3` — 缺少边界检查\n   - **问题**：索引可能越界\n   - **建议**：增加上限判断";
  out({ type: "thread.started", thread_id: "fake-thread-review" });
  out({ type: "item.delta", delta: body });
  out({ type: "turn.completed" });
  process.exit(0);
}

out({ type: "thread.started", thread_id: threadId });
out({ type: "item.delta", delta: "codex:" });
out({ type: "item.delta", delta: prompt });
out({
  type: "item.completed",
  item: { id: "call-1", type: "command_execution", command: "echo hi", aggregated_output: "hi\n", exit_code: 0 },
});
out({ type: "turn.completed" });
process.exit(0);
