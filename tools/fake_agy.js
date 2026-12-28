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

out({ conversationId: "conv-1" });
out({ type: "message.delta", delta: "agy:" });
out({ type: "message.delta", delta: prompt });
out({ type: "tool_call", id: "tc-1", name: "read_file", args: { path: "x" } });
out({ type: "tool_result", id: "tc-1", tool: "read_file", output: "ok" });
out({ type: "done" });
process.exit(0);
