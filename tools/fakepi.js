// 测试用假 pi：按 RPC 协议回复，并发送扩展 UI 请求，用来验证 piGui 的对话框。
// 用法：node tools/fakepi.js <method> [--mode rpc]
const fs = require("fs");

const method = process.argv[2] || "notify";
const send = (obj) => process.stdout.write(JSON.stringify(obj) + "\n");

const state = {
  type: "response",
  id: null,
  command: null,
  success: true,
  data: {
    model: { id: "fake-model", name: "Fake Model", provider: "fake", contextWindow: 200000 },
    thinkingLevel: "medium",
    isStreaming: false,
    isCompacting: false,
    sessionFile: null,
    sessionId: "fake-session",
    autoCompactionEnabled: true,
    messageCount: 0,
    pendingMessageCount: 0,
  },
};

// FAKEPI_STREAM=1 → 一直报“这一轮在跑”：用来测状态三态（运行中/已打开/未打开）和停止确认框。
if (process.env.FAKEPI_STREAM === "1") {
  state.data.isStreaming = true;
  // 真正的“在跑”是事件流里的 agent_start（agent_settled 才算跑完），所以两者都发。
  setTimeout(() => send({ type: "agent_start" }), 1200);
}

function respond(req) {
  const cmd = req && req.type;
  let data = state.data;
  if (cmd === "get_available_models") {
    data = {
      models: [
        { provider: "fake", id: "fake-model", name: "Fake Model", contextWindow: 200000 },
        { provider: "fake", id: "fake-pro", name: "Fake Pro", contextWindow: 1000000 },
        { provider: "other", id: "other-model", name: "Other Model", contextWindow: 128000 },
      ],
    };
  } else if (cmd === "get_available_thinking_levels") {
    data = { levels: ["off", "minimal", "low", "medium", "high"] };
  } else if (cmd === "get_commands") {
    data = { commands: [{ name: "compact", description: "压缩上下文" }] };
  } else if (cmd === "get_session_stats") {
    data = {
      contextWindow: 200000,
      tokens: { total: 12000 },
      context: { tokens: 4000, contextWindow: 200000, percent: 2 },
    };
  }
  send({ type: "response", id: req && req.id, command: cmd, success: true, data });
}

process.stdin.setEncoding("utf8");
process.stdin
  .on("data", (chunk) => {
    chunk.split("\n").forEach((line) => {
      const t = line.trim();
      if (!t) return;
      let req = null;
      try {
        req = JSON.parse(t);
      } catch (e) {
        return;
      }
      respond(req);
    });
  })
  .on("close", () => process.exit(0));

setTimeout(() => {
  const base = { type: "extension_ui_request", id: "ext1" };
  switch (method) {
    case "confirm":
      send({ ...base, method: "confirm", title: "删除会话", message: "确定要删除这个会话吗？此操作不可撤销。" });
      break;
    case "input":
      send({ ...base, method: "input", title: "新建会话", message: "请输入新会话的名称：" });
      break;
    case "editor":
      send({
        ...base,
        method: "editor",
        title: "编辑提示词",
        prefill: "第一行内容\n第二行内容\n第三行内容",
      });
      break;
    case "select":
      send({
        ...base,
        method: "select",
        title: "选择一个扩展命令",
        options: ["提交到 git", "创建 PR", "运行测试", "清理构建产物"],
      });
      break;
    case "notify":
      send({ ...base, method: "notify", message: "扩展：上下文已接近上限，建议压缩。", notifyType: "warning" });
      send({ ...base, id: "ext2", method: "setStatus", statusKey: "ctx", statusText: "上下文 62%" });
      send({ ...base, id: "ext3", method: "setStatus", statusKey: "git", statusText: "main · 3 处改动" });
      send({ ...base, id: "ext4", method: "set_editor_text", text: "扩展预填的输入内容" });
      break;
  }
}, 2500);
