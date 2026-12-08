// 测试用假 pi：只回一段带 Markdown / 列表 / emoji 的助手消息，用来复现排版问题。
// 用法：PIGUI_PI_CMD="node D:/Work/piGui/tools/fakemd.js" ./build_ft/pigui.exe D:/Work/piGui_scratch --send "署名检查"
const TEXT = process.env.PIGUI_FAKE_TEXT || [
  '署名检查 ✅ 收到（中文 + emoji 渲染测试）',
  '',
  '**当前会话告警信息**（可用于核对 UI 上的署名/来源标签）：',
  '',
  '| 字段 | 值 |',
  '| --- | --- |',
  '| 助手名 | pi |',
  '| Provider | llama.cpp |',
  '| 模型 | qwen3.8-flash-next-1q3_s |',
  '| 会话 ID | 01a2549e-1e04-4f7b-9145-01a2549e97f9 |',
  '| 推理档 | medium |',
  '',
  '**渲染检查重点**：',
  '',
  '- 中文：无乱码、字距正常、全角标点不压字 — 正常',
  '- Emoji: 😀 😮 😑 🔥 🌐 ✅ ❌ 定为 2 格宽，不得造成 tofu',
  '  - 中英混排：piGui 手工编译 + 排版引擎 — 对齐正常',
  '- 代码块：`printf("中文");` 用等宽字体 — 已支持',
  '',
  '需要我做什么具体检查吗？例如：',
  '',
  '1. 生成一份"署名"专用的压测文本（短标签 / 超长标签 / 中文标签 / emoji 标签）',
  '2. 写个脚本统计 CJK 与 emoji 的显示宽度，验证表格对齐',
  '3. 改 chat.c 的行高/间距',
  '',
  '```js',
  '// 代码块里的中文注释 😀',
  'const ok = 中文检查(); // 应该用等宽字体',
  '```',
  '',
  '最后一行短。',
].join('\n');

const send = (o) => process.stdout.write(JSON.stringify(o) + "\n");
const state = {
  type: "response",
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

function respond(req) {
  let data = state.data;
  const cmd = req && req.type;
  if (cmd === "get_available_models") {
    data = { models: [{ provider: "fake", id: "fake-model", name: "Fake Model", contextWindow: 200000 }] };
  } else if (cmd === "get_available_thinking_levels") {
    data = { levels: ["off", "low", "medium", "high"] };
  } else if (cmd === "get_commands") {
    data = { commands: [] };
  } else if (cmd === "get_session_stats") {
    data = {
      contextWindow: 200000,
      tokens: { total: 12000 },
      context: { tokens: 4000, contextWindow: 200000, percent: 2 },
    };
  } else if (cmd === "get_messages") {
    data = { messages: [], total: 0 };
  }
  send({ type: "response", id: req && req.id, command: cmd, success: true, data });
}

process.stdin.setEncoding("utf8");
process.stdin.on("data", (chunk) => {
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
    if (req && req.type === "prompt") {
      setTimeout(() => {
        send({ type: "agent_start" });
        send({ type: "message_end", message: { role: "user", content: [{ type: "text", text: "署名检查" }] } });
        send({ type: "message_start", message: { role: "assistant", content: [] } });
        send({
          type: "message_end",
          message: { role: "assistant", content: [{ type: "text", text: TEXT }], usage: { input: 10, output: 200, total: 210 } },
        });
        send({ type: "agent_end", messages: [] });
      }, 600);
    }
  });
});
process.stdin.on("close", () => process.exit(0));
