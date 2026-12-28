#!/usr/bin/env node
// 远端回源只读工具桥（受 Runner 注入的 PIGUI_RT_* 环境变量驱动）。
//
// 两种用法：
//   node pigui-rt.js mcp                     作为 MCP stdio 服务运行（转发到 pigui-mcp.js）
//   node pigui-rt.js ls <path> [depth]       只读列目录（rt_ls）
//   node pigui-rt.js read <path> [off] [lim] 只读读文件（rt_read）
//
// 环境变量：
//   PIGUI_RT_WORKSPACE_ID   源主机签发的只读工作区句柄
//   PIGUI_RT_HUB_HOST / PIGUI_RT_HUB_PORT / PIGUI_RT_HUB_TOKEN  源主机 Hub 连接信息
//   PIGUI_RT_MCP_JS         覆盖 pigui-mcp.js 路径（默认同目录）
"use strict";

const { spawn } = require("child_process");
const path = require("path");

const mcpJs = process.env.PIGUI_RT_MCP_JS || path.join(__dirname, "pigui-mcp.js");
const env = Object.assign({}, process.env, {
  PIGUI_LOCAL_HUB_HOST: process.env.PIGUI_RT_HUB_HOST || process.env.PIGUI_LOCAL_HUB_HOST || "127.0.0.1",
  PIGUI_LOCAL_HUB_PORT: process.env.PIGUI_RT_HUB_PORT || process.env.PIGUI_LOCAL_HUB_PORT || "",
  PIGUI_LOCAL_HUB_TOKEN: process.env.PIGUI_RT_HUB_TOKEN || process.env.PIGUI_LOCAL_HUB_TOKEN || "",
  PIGUI_LOCAL_HUB_SCOPE: process.env.PIGUI_RT_WORKSPACE_ID || process.env.PIGUI_LOCAL_HUB_SCOPE || "",
});

const mode = process.argv[2] || "";

if (mode === "mcp") {
  const child = spawn(process.execPath, [mcpJs], { env, stdio: "inherit" });
  child.on("exit", (code) => process.exit(code || 0));
} else {
  const tool = mode === "read" ? "rt_read" : mode === "ls" ? "rt_ls" : "";
  if (!tool) {
    console.error("usage: pigui-rt.js ls|read|mcp ...");
    process.exit(2);
  }
  const args = { workspaceId: process.env.PIGUI_RT_WORKSPACE_ID || "" };
  args.path = process.argv[3] || "";
  if (tool === "rt_ls") {
    if (process.argv[4]) args.depth = parseInt(process.argv[4], 10);
  } else {
    if (process.argv[4]) args.offset = parseInt(process.argv[4], 10);
    if (process.argv[5]) args.limit = parseInt(process.argv[5], 10);
  }

  const child = spawn(process.execPath, [mcpJs], { env, stdio: ["pipe", "pipe", "pipe"] });
  let buf = "";
  child.stdout.setEncoding("utf8");
  child.stdout.on("data", (d) => {
    buf += d;
    let idx;
    while ((idx = buf.indexOf("\n")) >= 0) {
      const line = buf.slice(0, idx).trim();
      buf = buf.slice(idx + 1);
      if (!line) continue;
      let m;
      try {
        m = JSON.parse(line);
      } catch (e) {
        continue;
      }
      if (m.id === 2) {
        const txt =
          (m.result && m.result.content && m.result.content[0] && m.result.content[0].text) || "{}";
        process.stdout.write(txt + "\n");
        const failed = !!(m.result && m.result.isError);
        try {
          child.stdin.end();
        } catch (e) {
          /* ignore */
        }
        setTimeout(() => process.exit(failed ? 1 : 0), 10);
        return;
      }
    }
  });
  child.stdin.write(JSON.stringify({ jsonrpc: "2.0", id: 1, method: "initialize" }) + "\n");
  child.stdin.write(
    JSON.stringify({ jsonrpc: "2.0", id: 2, method: "tools/call", params: { name: tool, arguments: args } }) + "\n"
  );
}
