# 多 Agent 会话互通与跨机协同（Hub + MCP）实现评审报告

- 评审对象：分支 `feature/multi-agent-hub-mcp`，最新提交 `8b1187a`
- 对照文档：`docs/multi-agent-hub-mcp-plan.md`
- 评审范围：M0 ~ M4 提交实现（`bfa1997` → `8b1187a`）
- 评审日期：2026-12-28

---

## 1. 结论摘要

| 项目 | 结论 |
| --- | --- |
| M0 Session Hub 解耦与能力探测 | 基本完成，测试通过 |
| M1 MCP 桥接服务 | 基本完成，测试通过；部分工具语义与文档有偏差 |
| M2 多后端 Runner | 基本完成，测试通过；只读保护与队列处理存在缺陷 |
| M3 代码评审 E2E | 流程骨架完成，但跨机回源评审未真正闭环 |
| M4 UI 集成 | **未完成**：M4.3 缺失，M4.2/M4.5/M4.7 仅部分实现，M4.4 实际无效 |
| 自动化测试 | 4 个 Node 测试套件全部通过；缺少 UI 回归测试与真实跨机回源 E2E |
| 总体状态 | **不满足验收标准，不能认为 M0~M4 已正确完成** |

### 已执行测试

```text
node tools/test_session_hub.js   PASSED
node tools/test_mcp_hub.js       PASSED
node tools/test_runners.js       PASSED
node tools/test_review_loop.js   PASSED
```

测试通过主要覆盖同机/模拟路径，掩盖了以下关键问题。

---

## 2. 严重问题（P0/P1）

### P0-1 远端 `rt_ls` / `rt_read` 回源未接入远端 Runner，跨机评审实际不可用

**现象**
- `tools/pigui-mcp.js` 中 `toolRtLs` / `toolRtRead` 始终连接 `localHubConfig()`，无 `hostId` 参数或中继转发逻辑。
- 远端 Runner 启动时没有注入可用的回源工具：
  - `createTurnBasedRunner`（Codex / Antigravity）没有 MCP 配置或工具通道；
  - `AcpRunner` 的 `session/new` 固定传 `mcpServers: []`；
  - `hub.useRt` 除 `hello` 返回和 `decoratePrompt` 文本提示外未被实际使用。
- 结果：提示词要求模型调用 `rt_ls` / `rt_read`，但远端 Agent 没有可调用的路径。
- `dispatch_task` 把源主机绝对路径 `cwd` 直接传给远端，`handleSubscribe` 要求在远端真实存在该目录。跨机/不同系统路径下会直接失败或指向错误目录。

**测试假象**
- `tools/test_review_loop.js` 的远端用例只验证了远端派发成功，然后由**本机 MCP 客户端**调用 `rt_ls`，并未验证远端 Reviewer 实际读源仓库文件。
- 两个 Hub 跑在同一台机器、共享同一文件系统路径，掩盖了 `cwd` 与工具可用性问题。

**修复建议**
- 在源 Hub 与远端 Runner 之间建立可调用的工具桥（如为远端 Runner 注入指向源 Hub 的 MCP 工具 / 回源 RPC 代理），并把 `workspaceId` 传入远端 Runner。
- `dispatch_task` 支持 `remoteCwd`（或由远端 Hub 选择合法工作目录/临时目录），不要把源主机路径强加给远端。
- 增加真实 E2E：远端假 CLI 必须主动调用 `rt_ls` / `rt_read` 并断言拿到源主机文件内容。

---

### P0-2 review 模式只读保护仅在 Codex 生效

**现象**
- `buildCodexCmd` 有 `--sandbox read-only`，正确。
- `AcpRunner` 对 `session/request_permission` 一律回复 `allow_once`，评审 Agent 可写文件、执行命令。
- `AntigravityRunner` 未传任何只读参数，也没有权限拦截。
- 二者仅依赖提示词 `[只读评审] ... 禁止修改工作区文件`，不构成强制保护。

**违反需求**
- FR2：`review` 模式强制走只读权限策略；
- FR4：评审只读保护。

**修复建议**
- Hermes ACP：在 `mode=review` 时对写文件/执行类权限请求返回 deny，或使用 ACP 只读沙箱配置；不能无条件 `allow_once`。
- Antigravity：接入只读模式/权限策略，至少在 Runner 层拦截写操作。
- 文档中“其它 Runner 通过 prompt 约束并禁止改工作区”的表述应修正为实际能力，或补齐实现。

---

### P0-3 审批链路可被绕过，symlink 场景授权路径失真

**问题 1：自审批风险**
- `approval_respond` 是普通 WS action，任何持有 token 的客户端均可调用，未限制来源为源主机本机用户界面。
- `approvalId` 会返回给请求方，同时被 `broadcastApprovalRequest` 广播给所有订阅者。
- 本机 Agent 可读取 `local-service.json` 获取 token，理论上可自行发送 `approval_respond` 将请求置为 allow，绕过人工确认。

**问题 2：symlink 审批路径失真**
- `rtRead` 对越界路径请求审批时使用 `path.resolve(ws.root, req.path)` 的词法路径，而不是 `realpath`。
- 工作区内指向外部的 symlink 会显示“工作区内的合法路径”，批准后 `fs.readFileSync` 跟随 symlink 读取工作区外目标。

**问题 3：`rt_ls` 缺少授权流程**
- FR7 要求 `rt_ls` / `rt_read` 工作区外访问都需用户授权；实现的 `rtLs` 直接返回 `OUT_OF_WORKSPACE`，无法走授权。

**问题 4：`.git` 判断误杀**
- `workspaceSafePath` 使用 `raw.includes(".git")`，会拒绝 `.github/`、`foo.gitignore` 等正常路径。

**修复建议**
- `approval_respond` 仅允许 loopback 且走独立本地 UI 通道/一次性 UI nonce；禁止普通 WS 客户端和请求方响应自身审批。
- 审批提示和 `approvalId` 绑定使用 `realpath` 后的绝对路径；symlink 指向外部时显示真实目标或直接拒绝。
- 为 `rt_ls` 补齐越界授权流程。
- `.git` 校验改为路径分段判断（仅拒绝 `.git` 目录/文件本身），注意 Windows 大小写。

---

### P0-4 `meta.caller` 从未写入 `message_start`，M4.4 来源角标实际无效

**现象**
- `origin.caller` 仅在 `hello` 中保存并传递。
- `runnerEmitUserMessage`、Hub 合成用户消息、Pi 原生事件透传均未附加 `meta.caller`。
- 桌面端 `app_rpc.inc` 和 Web 端 `web_app.c` 虽然解析了 `meta.caller`，但永远拿不到值。
- Web 端仅解析 `item->caller`，没有渲染逻辑。

**修复建议**
- Hub 在广播 `message_start(role=user)` 时统一注入 `meta: { caller, clientKind, depth }`，覆盖 Pi 原生事件、合成事件和所有非 Pi Runner。
- 补 Web 端角标渲染。
- 增加断言 `meta.caller` 的自动化测试。

---

## 3. 中等问题（P2）

### P2-1 MCP 工具语义与 FR3 不一致

- `wait_turn` 忽略 `fromSeq`；依赖同一 MCP 进程内 `dispatch_task` 建立的长连接，MCP 重启后无法等待已有会话。
- `wait_turn` 超时时，`collectUntil` 内部已收到的部分事件随异常丢失，后续 `drain` 也拿不到。
- `read_session` 忽略 `fromSeq` / `limit`。
- `send_message` 的 `depth` 未发送给 Hub；返回的 `startSeq` 是 `hello.seq` 旧值，不是当前 seq。
- `depth` 完全信任调用方传入的 `origin.depth`，下级 Agent 传 `depth: 0` 即可绕过递归限制；Hub 未强制维护调用链深度。

**修复建议**
- 按文档实现基于 `sessionPath + fromSeq` 的订阅等待/增量读取，支持跨 MCP 进程恢复。
- 超时返回已收到的事件摘要与最后 seq，不丢数据。
- 由 Hub 侧根据父子会话关联记录真实 depth，不信任客户端自报值。

### P2-2 按轮 Runner 丢弃执行中的 `steer` / `follow_up`

- `createTurnBasedRunner.sendInput` 在 `state.turnActive` 时返回 `disposition: "queued"`，但未保存请求，也无后续出队逻辑，消息被静默丢弃。
- 与多轮互动、人工插话需求不符。

**修复建议**
- 为按轮 Runner 增加队列并在 `finishTurn` 后处理；或明确返回 unsupported 错误而不是假装 queued。

### P2-3 默认派发 sessionPath 可能不在 sessionsRoot 下

- 未传 `sessionPath` 时，MCP 生成 `os.tmpdir()/pigui-mcp/dispatch-*.jsonl`。
- 跨机派发时该路径来自源主机，远端可能不存在/不可写；即使写入也不在远端 `sessionsRoot()` 下，`list_sessions` 与 piGui 侧栏不可见。

**修复建议**
- 由目标 Hub 在自身 `sessionsRoot()` 下生成会话文件路径，并在返回值中回传。

### P2-4 `open_workspace` 暴露面过大

- 任何持有 token 的客户端都可对任意存在的 git 仓库目录签发 `workspaceId`，未绑定具体任务/会话；拿到 id 即可 `rt_ls` / `rt_read` 读仓库文件。

**修复建议**
- `open_workspace` 限制为 `dispatch_task` 内部流程调用，或要求绑定会话与任务凭证。

### P2-5 M4 UI 交付不完整

| 任务 | 状态 | 说明 |
| --- | --- | --- |
| M4.1 会话徽章 / agent_kind | 基本完成 | 侧栏徽章、本地/远端解析已实现 |
| M4.2 可用 Agent 标签 + 复制 MCP 配置 | **部分完成** | 仅复制通用 `mcpServers` JSON；无 Antigravity/Codex/Hermes/Pi 格式选择；`tools/pack.ps1` 未打包 `tools/pigui-mcp.js`，发布版复制出的路径通常无效 |
| M4.3 新建会话选择后端 Agent | **未实现** | 无相关 UI 与调用链 |
| M4.4 来源角标 | **实际无效** | Hub 未提供 `meta.caller`；Web 未渲染 |
| M4.5 多 Agent 评审快捷入口 | **部分完成** | 仅本地会话右键注入通用 prompt；无“勾选主机 + Agent”弹窗 |
| M4.6 i18n 与 UI 回归 | **部分完成** | 8 语种条目已加；未新增 `uiauto` 回归测试 |
| M4.7 授权卡片 | **部分完成** | 仅桌面端；Web 未处理 `__approval_request`；已有弹窗时后续请求被丢弃；关闭窗口未发送拒绝，只能等超时 |

### P2-6 其他细节风险

- `gitSnapshot` 的 `treeDigest` 对改动文件使用 `size + mtimeMs`，不是内容哈希；极端情况下同尺寸同 mtime 的修改不触发 `COMMIT_MISMATCH`。
- `pendingApprovals` 已使用/过期条目不会主动清理，长期运行存在轻微内存增长。
- `handleSubscribe` 的仓库一致性检查仅在 `req.workspace.commit` 存在时触发；绕过 MCP 直接向远端 Hub 发 `subscribe(mode:"review")` 可不触发 `REPO_NOT_AVAILABLE` 校验。
- `AcpRunner` 在未就绪阶段排队消息时，user message 可能重复广播。

---

## 4. 符合预期的部分

- M0 SessionRoom 解耦、`agentKind/running/lastTurnEndSeq/origin` 状态追踪、Runner 探测、`list_agents`、1 跳中继透传。
- `rt_ls` / `rt_read` 基础路径校验、文件集限制、行/字节上限、配额、commit/treeDigest 失效。
- 审批请求广播、单次有效 `approvalId`、审计日志基础实现。
- `.jsonl` 会话头与消息落盘，`list_sessions` 暴露 `agent_kind`。
- Codex `--sandbox read-only`、thread_id resume；ACP JSON-RPC 基础交互；Antigravity JSON 事件归一化。
- 桌面端会话徽章与授权弹窗基础框架。
- 现有 Node 测试全部通过，无回归。

---

## 5. 修复优先级建议

1. **P0**：打通远端 `rt_ls` / `rt_read` 到远端 Runner 的真实调用链 + 修复远端 `cwd` 处理，并补真实跨机 E2E。
2. **P0**：为 Hermes / Antigravity 实现真正的 review 只读强制策略。
3. **P0**：收紧 `approval_respond`（仅源主机本机 UI 通道）、审批路径改用 `realpath`、补齐 `rt_ls` 授权、修复 `.git` 误杀。
4. **P0**：在 Hub 侧为所有 user `message_start` 注入 `meta.caller`，补 Web 端渲染与测试。
5. **P2**：修复 MCP `wait_turn/read_session/send_message` 语义、Runner 队列丢消息、默认 sessionPath、`open_workspace` 暴露面。
6. **M4 收尾**：实现 M4.3、M4.5 选择弹窗、M4.2 多格式配置复制、打包 `pigui-mcp.js`、Web 端授权处理与 `uiauto` 回归测试。

---

## 6. 验收判定

当前实现**不通过 MVP 验收**，主要阻断项：

- 远端机器访问相同 commit 仓库/回源读取能力未端到端打通；
- 异构评审只读保护不完整；
- 工作区外访问授权机制存在安全绕过与显示路径失真；
- M4 多项 UI 需求缺失或无效。

建议按上述优先级修复并补充覆盖真实跨机路径、权限拦截、审批安全与 UI 行为的自动化测试后，再重新评审验收。
