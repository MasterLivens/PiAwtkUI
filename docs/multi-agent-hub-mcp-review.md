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

---

# 第二轮复审（提交 `9dfc316`）

> 复审日期：2026-12-28  
> 说明：提交 `9dfc316` 修复了首轮评审的大部分后端问题，但 M4 交互明确标注为 deferred（延后），跨机回源桥在真实部署与真实 CLI 下仍存在阻断性问题。

## 1. 复审测试结果

以下 4 个 Node 测试套件在 `9dfc316` 下全部通过：

```text
node tools/test_session_hub.js   PASSED
node tools/test_mcp_hub.js       PASSED
node tools/test_runners.js       PASSED
node tools/test_review_loop.js   PASSED
```

测试新增了 `meta.caller`、`fromSeq/limit`、auto sessionPath、UI nonce、rt_ls 授权、`.github` 路径、远端 `RT_CONTENT` 回源等断言，但部分断言仍依赖假 CLI 与单机环境，不能代表真实跨机部署。

## 2. 首轮问题修复状态

| 首轮问题 | 状态 | 说明 |
| --- | --- | --- |
| P0-1 远端 rt 回源未接入 Runner | **部分修复，真实场景仍阻断** | 新增 `tools/pigui-rt.js` 桥与远端 Runner 环境变量/ACP MCP 注入；但存在部署缺失、CLI 接入不完整、反向连通性与令牌过度授权问题，见 3.1 |
| P0-2 非 Codex Runner review 只读 | **部分修复** | Hermes 对 `session/request_permission` 返回 `reject_once`；Antigravity 加 `--read-only` 与 `PIGUI_REVIEW_READONLY=1`；真实 CLI 兼容性未验证，见 3.2 |
| P0-3 审批绕过 / symlink / rt_ls 授权 / `.git` 误杀 | **基本修复，残留风险** | 增加 loopback + UI nonce 校验、realpath 绑定、`rt_ls` 授权流、路径分段 `.git` 校验；但 nonce 文件权限与审批通知通道仍有问题，见 3.3 |
| P0-4 `meta.caller` 未写入 | **已修复主路径，语义仍有 bug** | Hub 统一注入 `meta.caller/clientKind/depth`；但复用会话时 `hub.origin` 全局共享导致人类消息可能被误标为外部 Agent，见 3.4 |
| P2-1 MCP `wait_turn/read_session/send_message` 语义 | **部分修复，有新问题** | fromSeq/limit、超时保留部分事件、autoSession、send_message depth 已实现；但有队列内存增长与旧事件串轮风险，见 3.5 |
| P2-2 按轮 Runner 队列丢消息 | **已修复** | turn-based 与 ACP 均保留并消费队列；ACP 就绪前多条排队并发发送为边缘问题 |
| P2-3 默认 sessionPath 路径 | **已修复** | 目标 Hub 在 `sessionsRoot()` 下自动生成会话文件 |
| P2-4 `open_workspace` 暴露面 | **部分修复** | 限制 localhost 且要求 `sessionPath`，但未真正绑定任务/会话，见 3.6 |
| P2-5 M4 UI 缺失 | **未修复（提交说明明确延后）** | M4.2/M4.3/M4.4 Web/M4.5/M4.7 Web/打包与 uiauto 仍缺失，见 3.7 |
| P2-6 treeDigest / 清理 | **基本修复** | 文件内容哈希已加；临时 cwd 与部分清理仍有遗留 |

## 3. 本轮发现的问题

### 3.1 P0：远端 rt 回源桥在真实部署与真实 CLI 下仍不可用

1. **远端部署不携带 helper/mcp 文件**
   - 远端部署脚本只把 `pigui-agent.js` 单个文件写入远端 `~/.pi/agent/bin/pigui-agent.js`。
   - `tools/pigui-rt.js`、`tools/pigui-mcp.js` 没有随远端部署复制；`pack.ps1` 也仍未把二者打进发布包。
   - `findRtHelperPath()` 在开发仓库中能通过 `__dirname`/`cwd` 找到工具，但在真实远端机器上大概率返回空 → `PIGUI_RT_HELPER` 未注入 → Hermes 不会注册 `pigui-rt` MCP，Codex/Antigravity 无桥可用。测试依赖仓库路径。

2. **Codex / Antigravity 没有可调用的工具注入**
   - `createTurnBasedRunner` 只给子进程加 `PIGUI_RT_*` 环境变量，没有配置 MCP 服务器，也没有在提示词中给出 helper 调用方式。
   - `decoratePrompt` 仍只写“必须通过 rt_ls / rt_read 访问”，但 Codex/Antigravity 的真实 CLI 并不知道这两个名字对应什么工具。
   - Codex `--sandbox read-only` 通常限制网络；`tools/pigui-rt.js` 需要访问源 Hub WebSocket，沙箱内执行 helper 可能直接失败。应通过 Codex MCP 配置（沙箱外）注入，而不是依赖 shell 调用。
   - 假 CLI 用自定义 `READ_RT_FILE:` 模式直接 `spawnSync` helper，未验证真实模型工具调用。

3. **Antigravity `--read-only` 参数未经真实 CLI 验证**
   - 若真实 `agy` 不支持 `--read-only`，review 模式会直接启动失败；`PIGUI_REVIEW_READONLY=1` 是否被 `agy` 识别也未知。

4. **直连回源违背“单入口 1 跳中继”网络模型**
   - 源 Hub 把 LAN 地址、端口和**源 Hub 完整 token** 通过 `subscribe.rt` 下发给远端，远端 Runner 直接回连源 Hub。
   - 需要远端反向访问源主机端口（NAT/防火墙下可能不可达；测试用 `PIGUI_RT_HUB_HOST=127.0.0.1` 同机绕过）。
   - 完整 Hub token 进入远端子进程环境变量，远端机器上的 Agent/进程可读取并直连源 Hub 调用任意鉴权 action（list_sessions/delete_session/rt_read 等），权限范围远大于只读回源。应改为经现有加密中继代理，或签发仅限该 workspaceId 的只读临时凭证。

5. **ACP `mcpServers` 结构未按真实 Hermes 验证**
   - `[ { name, command, args, env } ]` 的字段格式（尤其 `env` 是对象还是数组）需对照真实 ACP/Hermes 规范验证；假 CLI 不做 schema 校验。

6. **`pigui-rt.js mcp` 暴露了完整 pigui-mcp 的 8 个工具**
   - 注给远端评审的 MCP 实际是完整 `pigui-mcp.js`，包含 `dispatch_task`/`send_message`/`interrupt_session` 等，不仅限于 `rt_ls/rt_read`。
   - 应提供仅含 `rt_ls/rt_read` 且绑定 workspaceId 的受限 MCP。

### 3.2 P1：只读保护仍有真实 CLI 兼容性风险

- Hermes ACP 对所有 `session/request_permission` 一律 `reject_once`。若真实 Hermes 对**只读操作**也发权限请求，评审将无法读取仓库；应按工具类型/权限种类区分，允许只读、拒绝写/执行。
- Antigravity 的只读依赖未验证的 `--read-only` 参数与 `PIGUI_REVIEW_READONLY` 环境变量。
- Pi Runner 仍仅靠 prompt 约束（文档已承认，但仍是验收缺口）。

### 3.3 P1：审批机制残留风险

- **nonce 文件对同用户本地 Agent 可读**：`agent-ui-nonce-<port>` 位于用户数据目录，权限 0600 在 Windows 上基本无效；本机以同一 OS 用户运行的评审 Agent 可读取 nonce 并调用 `approval_respond` 自审批。至少应将 nonce 放在仅本机 UI 持有的通道/内存（如启动时经受限 pipe/环境传给桌面进程），或要求审批请求先由 UI 展示确认。
- **审批通知只广播给 Hub 订阅者**：若源主机 piGui 当前没有订阅任何会话，`broadcastApprovalRequest` 没有任何接收者，审批卡片不会出现，只能超时拒绝。需要独立于会话订阅的常驻控制连接或本机服务事件通道。
- **`PIGUI_UI_NONCE` 环境变量覆盖时不会写 nonce 文件**，C 桌面端读取文件为空，会无法提交审批；启动流程需明确一致行为。
- **`rt_ls` 已支持授权**，`realpath` 绑定与 `.github` 放行也已在测试中验证，这部分修复正确。

### 3.4 P1：`meta.caller` 来源角标在复用会话时错标人类消息

- `hub.origin` 是 Hub 级共享字段；MCP 订阅后 `hub.origin` 为 `{caller: "mcp@local", ...}`。
- 之后桌面端用户在同一会话输入消息（不带 origin 的普通 input）时，`hubAttachCallerMeta` 仍会按旧的 `hub.origin` 给人类消息打上 `meta.caller = mcp@local`。
- 多个订阅者（人类桌面端 + 外部 MCP）共享同一 Hub 时，无法区分每条输入的来源。
- 应按**每条 input 的发起 client/sub**记录来源，而不是依赖 Hub 级 `hub.origin`；外部 MCP 输入的 meta 只在本次输入消息上携带，人类输入消息不应带外部 caller 或需标记为 human。

### 3.5 P2：MCP 会话事件队列的新问题

- `read_session` 改为读取 `sess.eventLog` 后不再清空 `sess.queue`；`openHubSession.onData` 在无 waiter 时仍不断 `queue.push(msg)`，长时间会话会内存增长，`queue` 与 `eventLog` 双份堆积。
- 因为队列不再被 `read_session` 消费，之后调用**不带 `fromSeq`** 的 `wait_turn` 可能直接取到上一轮遗留的 `agent_settled`/`agent_end`，返回过期的轮次结果。建议 `wait_turn` 未给 `fromSeq` 时记录上次消费 seq，或始终要求基于 `startSeq/fromSeq`。
- `ensureSessionOpen` 在会话不存在时会按 `dirname(sessionPath)` 新建一个会话，而不是返回明确错误，可能掩盖路径写错。

### 3.6 P2：`open_workspace` 绑定流于形式

- 现在要求 localhost 且 `sessionPath` 非空，但任意本机 token 客户端仍可传任意假 sessionPath 为任意 git 仓库签发 workspaceId。
- MCP 远端 review 时传入的 `signSession` 是 `auto@<cwd>#<timestamp>` 合成字符串，并非远端最终生成的自动 session 路径，未真正与会话关联。
- 建议只在 `dispatch_task` 内部签发并绑定源/目标 session，或使用一次性 dispatch token。

### 3.7 M4 UI 与打包仍未完成

`9dfc316` 提交说明明确“UI interactions deferred”，首轮报告中的 M4 缺口仍全部存在：

- M4.3 新建会话选择后端 Agent：仍缺失。
- M4.2 多格式 MCP 配置复制（Antigravity/Codex/Hermes/Pi）：仍只复制通用 `mcpServers` JSON；`pack.ps1` 未打包 `tools/pigui-mcp.js` 与 `tools/pigui-rt.js`。
- M4.4 Web 端 caller 角标：仍未渲染；且如上存在错标问题。
- M4.5 多 Agent 评审弹窗（勾选主机+Agent）：仍只有注入通用 prompt 的右键菜单。
- M4.7 Web 端审批卡片：仍缺失；已有弹窗时新请求会被丢弃；关闭弹窗不发送拒绝。
- M4.6 uiauto 回归测试：未新增。
- 桌面端 C 代码本轮增加了 nonce 读取，但未重新跑 C 编译/uiauto 验证（提交说明称已 rebuild，评审环境未复验）。

### 3.8 其他细节

- 远端缺 `cwd` 时会创建 `os.tmpdir()/pigui-agent-cwd-*`，Hub 结束后未清理，长期运行会遗留临时目录。
- ACP 在 `session/new` 完成后用 `for (const req of q) sendPrompt(req)` 一次性发送所有就绪前排队的 prompt，多条时并发 `session/prompt` 可能串轮；应只取第一条，其余继续排队。
- depth 守卫仍信任调用方传入的 `depth`：被委派会话的 Agent 再调用 `dispatch_task(depth: 0)` 可绕开递归限制；Hub 未基于父子会话/凭证强制维护真实调用链深度。
- `gitSnapshot` 对 >8MB 的改动文件退回 size+mtime 元数据哈希，仍非内容哈希（边界情况）。

## 4. 第二轮结论

相比首轮，`9dfc316` 实质修复了：`meta.caller` 主路径注入、审批 realpath/rt_ls 授权/`.git` 误杀、auto sessionPath、Runner 队列丢消息、MCP fromSeq 基础语义、远端 cwd 回退等，质量明显提升。

但当前仍**不能通过验收**：

1. 远端 rt 回源桥依赖本地 tools 文件、未注入到 Codex/Antigravity 的真实工具链，且直连源 Hub 的设计在跨机网络与令牌权限上不成立；
2. 审批 nonce 仍可被同用户本地 Agent 读取，审批通知在无会话订阅时丢失；
3. `meta.caller` 在复用会话场景会把人类消息误标为外部 Agent；
4. M4 UI、打包与回归测试仍未完成；
5. depth 守卫仍可被自报 depth 绕过。

建议下一轮优先完成：将回源请求改为经现有 1 跳中继代理 + 受限 workspace 凭证（避免直连和明文暴露 token）、随远端部署与发布包携带 `pigui-rt.js/pigui-mcp.js`、为 Codex/Antigravity 注入真实 MCP 工具并在真实 CLI 上验证、修复 `hub.origin` 每消息来源、常驻审批通知通道与 nonce 隔离，最后补齐 M4 UI 与 uiauto 回归。

---

# 第三轮复审（提交 `e59157f`）

> 复审日期：2026-12-28  
> 说明：本轮提交主要修复第二轮报告中的非 UI 问题：受限回源凭证、远端部署/打包、Codex/ACP 工具注入、审批 nonce、per-input caller、MCP 队列语义等。4 个 Node 测试套件仍全部通过。

## 1. 本轮已确认修复

- **受限回源凭证**：`open_workspace` 生成独立 `rtToken`；源 Hub 支持 `PIGUI2-RT <workspaceId> <cnonce>` 握手，连接被限制为只能对绑定 workspace 调用 `rt_ls` / `rt_read`；远端不再拿到源 Hub 主 token；`pigui-rt.js mcp` 在 `PIGUI_LOCAL_HUB_SCOPE` 下只暴露并允许这两个工具。✔
- **远端部署与打包**：SSH POSIX / Windows PowerShell 部署会把 `pigui-rt.js`、`pigui-mcp.js` 写到远端 agent 同目录；`tools/pack.ps1` 也加入两个工具文件；`findRtHelperPath()` 支持同目录查找。✔
- **Runner 工具注入**：
  - Codex 远端 review 会生成临时 `CODEX_HOME/config.toml` 注入 `pigui-rt` MCP；
  - ACP `mcpServers.env` 改为 `{name,value}` 数组，且就绪后只发送第一条排队 prompt；
  - Antigravity 提示词中追加 helper 调用命令；
  - Hermes 权限请求区分只读/写入（写入关键词拒绝）。✔（仍有兼容性/分类风险，见下）
- **审批 nonce**：桌面端生成 `PIGUI_UI_NONCE` 传给本机 agent，并在子 Runner 环境中剥离；`approval_respond_ex` 直接带内存 nonce，外部启动 agent 回退读 nonce 文件。✔（存在重启失配问题，见下）
- **per-input `meta.caller`**：改为按发起 input 的订阅者 `origin` 附加元数据，人工输入不再被旧 Hub origin 误标；测试覆盖人类直接输入。✔（真实 Pi 原生事件路径仍未覆盖，见下）
- **MCP 会话队列**：`wait_turn` 引入 `lastConsumedSeq`，避免无 `fromSeq` 时取到上一轮遗留结束事件；`read_session` 清空队列并按 `eventLog + fromSeq/limit` 返回；`ensureSessionOpen` 找不到会话时明确报错；队列有 1000 上限。✔
- **临时目录清理**：远端回源临时 `cwd` 在 Hub 空闲回收/退出时删除。✔

## 2. 本轮剩余问题

### P0/P1

#### 2.1 真实 Pi 的原生 user `message_start` 仍未附加 `meta.caller`

- `hubAttachCallerMeta` 目前只在一个地方调用：`piRunnerHandleLine` 对 `response` 合成用户消息时（约 2337 行）。
- 真实 Pi 若先发原生 `message_start(role=user)`，代码路径（约 2299 行）只是匹配 `owner.sawRealUserMsg = true`，随后直接 `hubBroadcast(hub, ev)`，没有附加 `meta.caller/clientKind/depth`。
- 结果取决于 Pi 事件顺序：先 response 则元数据来自合成消息，先原生事件则丢失 caller；`fakepi.js` 从来不发送原生用户消息，因此测试未暴露。
- 修复：在匹配到 owner 的原生 user `message_start` 分支同样调用 `hubAttachCallerMeta(ev, owner.origin)` 后再广播。

#### 2.2 depth 守卫仍可被自报值绕过，提交声称的 `PIGUI_DISPATCH_DEPTH` 未在 MCP 侧实现

- `runtimeEnvForHub` 只把 `PIGUI_DISPATCH_DEPTH` 注入 Runner 子进程环境。
- 但 `tools/pigui-mcp.js` 中没有任何读取 `PIGUI_DISPATCH_DEPTH` 的代码，仍只看 `args.depth` 与 `PIGUI_MAX_DISPATCH_DEPTH`。
- 被委派 Agent 调用 `dispatch_task(depth: 0)` 仍可重新开始一轮 depth=0 的派发，Hub 也仅校验客户端自报的 `origin.depth`。
- 修复：MCP 以 `PIGUI_DISPATCH_DEPTH` 作为 depth 下限/自动递增；Hub 侧按父会话身份强制维护真实调用链深度。

#### 2.3 远端 Codex 临时 `CODEX_HOME` 会丢失用户认证与配置

- `writeCodexRtHome()` 创建空临时目录，只写入一个只包含 `pigui-rt` MCP 配置的 `config.toml`，然后设置 `CODEX_HOME` 指向该目录。
- 真实 Codex 的用户认证（如 `auth.json`）、原有配置（模型/提供商/审批策略等）都在默认 `CODEX_HOME` 下；替换成空目录后可能直接变成未登录或配置丢失，导致远端 Codex review 无法运行。
- 假 `fake_codex.js` 只检查 config.toml 是否包含 pigui-rt，不校验认证/完整配置，因此测试通过。
- 该临时 `pigui-codex-home-*` 目录也未在 Runner 结束时清理。
- 修复：复制/链接原 `CODEX_HOME` 的认证与配置后增量写入 MCP 配置，或用 Codex 的 `-c` 配置覆盖/独立 profile，并在停止时清理临时目录。

#### 2.4 桌面重启后审批 nonce 失配

- 桌面端 `s_local_ui_nonce` 是进程内随机生成的；只在 `remote_start_local_agent()` 真正启动新 agent 时通过环境变量传入。
- 现有产品支持本机 agent 跨桌面重启存活（`remote_shutdown_local` 相关逻辑）；如果桌面重启时旧本机 agent 仍在运行，新桌面进程会生成一个**新的** nonce 并用于 `approval_respond_ex`，而运行中的 agent 仍持有旧 nonce。
- 同时 agent 在设置了 `PIGUI_UI_NONCE` 时不会写 nonce 文件（`writeUiNonceFile` 直接返回），没有文件回退；结果审批请求永远 `approval_respond requires local UI nonce`，只能等超时。
- 修复：nonce 持久化复用（如随 local-service.json 保存或从 agent 安全的本地接口读取），或桌面启动时先探测已有 agent 并复用其 nonce。

#### 2.5 审批通知仍只发给 Hub 订阅者

- `broadcastApprovalRequest` 仍只遍历 `hubs` 的 `subscribers/pendingSubscribers`。
- 若源主机 piGui 当前未订阅任何会话，审批请求没有任何接收方，UI 不会弹卡片，远端请求只能超时拒绝。
- 需要独立于会话 Hub 的常驻控制连接/本机事件通道。

#### 2.6 回源直连模型仍依赖远端反向访问源主机

- 本轮改为 scoped token 后权限风险显著降低，但网络模型仍是远端 Runner 直接连接源主机的 LAN IP + 端口。
- 在 NAT/防火墙/跨网段场景远端可能无法反向访问源主机；测试中仍通过 `PIGUI_RT_HUB_HOST=127.0.0.1` 同机绕过。
- 与文档“单入口、1 跳中继”原则不一致；若无法保证双向直连，应把 rt_ls/rt_read 请求经现有中继连接代理回源。

#### 2.7 只读/权限分类仍有真实 CLI 兼容性风险

- Hermes ACP 依据 `toolCall.kind/title/name` 的关键词正则判断是否写操作；被本地化标题、未知工具名或 `kind` 缺失时可能误判为只读放行，或把只读工具误拒。
- Antigravity 的 `--read-only` 参数与 `PIGUI_REVIEW_READONLY=1` 仍只在 fake CLI 上验证；真实 `agy` 是否支持、只读沙箱内能否运行 helper 命令访问网络均未知。

### P2

- 受限 `PIGUI2-RT` 握手及越权拒绝（主 token 访问、跨 workspace、非 rt 工具）没有专门自动化测试；目前只通过 helper E2E 间接覆盖。
- `open_workspace` 仍只检查 `sessionPath` 非空，未验证其属于真实 dispatch 任务；MCP 传的仍是 `auto@<cwd>#<timestamp>` 合成值。
- `read_session` 依赖当前 MCP 连接的 `eventLog`；若重连时 `hello.needResync=true`（环形缓冲已覆盖不到），MCP 未实现通过 `get_entries/get_messages` 补齐历史，只返回已有事件。
- M4 UI/回归仍缺失：M4.3 新建会话后端选择器、M4.5 主机+Agent 选择弹窗、M4.2 多格式配置复制、M4.4 Web 端 caller 渲染、M4.7 Web 端审批卡片、uiauto 回归测试；`pack.ps1` 已补工具文件，但 M4.2 的格式选择仍未实现。
- 真实 Pi review 仍仅 prompt 约束（本轮未变化，文档已标注）。

## 3. 第三轮结论

`e59157f` 相比上一轮又修复了大量实际阻断项：scoped rt 凭证、远端部署/打包、Codex/ACP MCP 注入、审批 nonce 传递、per-input caller、MCP 会话队列语义等，方向正确、测试全部通过。

但距离“可验收”仍差：

1. 真实 Pi 原生消息路径 `meta.caller` 未补；depth 守卫自报绕过且 MCP 未实现 `PIGUI_DISPATCH_DEPTH`；
2. 远端 Codex 使用空 `CODEX_HOME` 会丢失认证/配置；
3. 桌面重启后审批 nonce 失配 + 审批通知依赖会话订阅；
4. 回源仍依赖远端反向直连源主机，未走 1 跳中继；
5. M4 UI / Web / uiauto 回归仍未完成。

上述前 4 项建议作为下一轮 P0/P1 修复，并补充真实 Pi 事件、depth 绕过、CODEX_HOME 认证保留、nonce 重启场景和受限握手负向测试。

---

# 第四轮复审（提交 `7fd6d5a`）

> 复审日期：2026-12-28  
> 本轮提交修复第三轮报告中的后端问题：原生 Pi `meta.caller`、depth 调用链、Codex `CODEX_HOME` 保留、UI nonce 持久化、审批轮询、ACP 权限默认拒绝、scoped 握手负向测试。4 个 Node 测试套件全部通过。

## 1. 本轮确认修复

- **原生 Pi `message_start(role=user)` 附加 `meta.caller`**：匹配到 owner 的原生用户消息现在也会调用 `hubAttachCallerMeta`；`fakepi_hub.js` 新增 `FAKEPI_NATIVE_USER_FIRST=1` 测试顺序。✔
- **depth 调用链**：
  - `tools/pigui-mcp.js` 读取 `PIGUI_DISPATCH_DEPTH`，以 `env+1` 作为下限，无法通过自报 `depth:0` 降级；
  - Hub 为每个 Hub 签发 `delegateToken`，Runner 环境注入 `PIGUI_DISPATCH_TOKEN`，MCP 放在 `origin.delegateToken`，Hub 用该 token 查父深度并强制 `child >= parent + 1`；
  - 新增 `PIGUI_DISPATCH_DEPTH floor enforced for delegated MCP` 测试。✔
- **Codex 临时 `CODEX_HOME`**：先 `fs.cpSync` 复制原 `CODEX_HOME`（保留 `auth.json` 和已有 `config.toml`），再追加 `pigui-rt` MCP 配置；新增临时目录清理逻辑与测试断言保留 auth/原配置。✔
- **审批 nonce 持久化**：桌面端把 `uiNonce` 存入 `local-service.json` 并在启动时加载；重启后可复用。✔（引入新安全问题，见 2.1）
- **审批轮询**：新增 `list_approvals`（限 loopback + UI nonce），桌面端每 800ms 轮询并弹出授权卡片；关闭弹窗视为拒绝并发送 deny。✔（外部 agent 场景有 nonce 失配，见 2.2）
- **Hermes ACP 权限**：review 模式改为默认拒绝，仅显式只读 kind/title 放行。✔
- **scoped `PIGUI2-RT` 负向测试**：新增同 workspace 成功、ping 被拒、跨 workspace 被拒、错误 token 握手失败。✔

## 2. 本轮剩余问题

### 2.1 P1：UI nonce 写入 `local-service.json` 破坏审批隔离

- 本轮把 `uiNonce` 持久化写入 `local-service.json`（`local_service_save_cfg`）。
- 该文件正是本机所有 MCP/Agent 读取连接信息（端口、token）的地方，同用户本地 Agent 可直接读取 `uiNonce`。
- 拿到 `uiNonce` 后，本地评审 Agent 即可从 loopback 调用 `approval_respond`，重新实现自审批，抵消上一轮“nonce 不落盘/仅桌面内存持有”的隔离目的。
- 建议：不要把 UI nonce 与普通服务 token 放在同一可读文件；用 OS 用户级受保护存储/独立仅桌面进程可读的句柄（管道、临时 ACL 受限文件）或在 agent 启动时通过环境变量传入并避免持久化到 mcp 可读文件；轮询接口也需要重新设计为只接受桌面进程凭据。

### 2.2 P1：外部启动本机 agent 时审批轮询 nonce 失配

- 外部手动启动的 `pigui-agent`（没有 `PIGUI_UI_NONCE` env）会在启动时随机生成 `UI_NONCE` 并写 `agent-ui-nonce-<port>` 文件。
- 桌面端 `local-service.json` 中可能没有 `uiNonce`；`approval_poll_tick` 调 `ensure_local_ui_nonce()` 生成一个新的 `s_local_ui_nonce` 并写回 `local-service.json`，随后 `list_approvals` 携带这个**新 nonce** 去请求。
- Agent 端校验的是文件中的旧随机 nonce，拒绝 `list_approvals`；轮询永远失败，外部启动 agent 的授权卡片不会出现。
- 另外 `remote_approval_respond` 有文件 nonce 回退，但 `remote_list_approvals` 没有对应的文件 nonce 回退逻辑。
- 此外 `s_appr_last_id` 去重只记录最后一个 id；轮询线程 `job->done` 为非原子普通字段存在数据竞争（应加锁/原子）。

### 2.3 P2：Codex 临时 `CODEX_HOME` 清理条件不完整

- `hubScheduleIdle` 和 `hub.finishExit` 中的 `hub.runner.cleanup()` 调用被放在 `if (hub.tempCwd)` 块内。
- 只有远端 cwd 缺失并使用临时 cwd 时才会执行 Codex `codexHome` 清理；本机 review 或远端 cwd 有效时，临时 `pigui-codex-home-*` 目录不会被 cleanup（只在进程退出时由 `process.on("exit")` 清理）。
- 修复：将 `runner.cleanup()` 移出 `if (hub.tempCwd)` 条件。

### 2.4 P2：depth 强制仍可被绕过（客户端自报/环境剥离）

- 目前 `PIGUI_DISPATCH_DEPTH` 与 `PIGUI_DISPATCH_TOKEN` 都通过 Runner 环境变量传给子 Agent/MCP；Hub 只在 `origin.delegateToken` 存在且有效时提升 depth。
- 被委派 Agent 若剥离环境变量或直接构造不带 `delegateToken` 的 WS `subscribe`，Hub 仍会接受 `origin.depth = 0`；服务端没有把调用者身份与父会话强绑定。
- 对受控 MCP 路径已有效，但这种守卫属于“客户端配合”级别，不是 Hub 不可绕过的强制调用链；若要求严格安全，需要 Hub 侧以会话/凭证记录父链，禁止无 token 的 review 派发或要求所有派发经 MCP 服务签名。

### 2.5 仍存在的其他问题

- **回源直连网络模型**：仍依赖远端反向访问源主机 LAN IP:端口；scoped token 降低了权限风险，但跨 NAT/防火墙可用性未解决，测试仍用 `127.0.0.1`。
- **Hermes/Antigravity 真实 CLI 验证**：`reject_once` 默认拒绝策略与 `agy --read-only`、helper shell 命令仍需真实 CLI 验证，fake CLI 只覆盖协议形状。
- **M4 UI/回归**：M4.3 后端选择器、M4.5 主机+Agent 选择弹窗、M4.2 多格式配置复制、M4.4 Web 端 caller 渲染、M4.7 Web 端审批、uiauto 回归仍未完成。
- **`open_workspace` 仍未真正绑定任务**：只校验 sessionPath 非空；MCP 传入合成 `auto@...` 字符串。
- **`read_session` 的 needResync 历史补齐**仍未实现。

## 3. 第四轮结论

`7fd6d5a` 修复了第三轮列出的主要后端 P0/P1 项，4 个 Node 套件全部通过，质量继续提升。

但当前仍有：

1. UI nonce 持久化进 `local-service.json` 导致本地 Agent 可读取并自审批；
2. 外部启动 agent 的审批轮询 nonce 失配；轮询线程存在数据竞争；
3. Codex 临时 home 清理条件遗漏；
4. depth 守卫仍依赖客户端配合，Hub 未完全强制调用链；
5. M4 UI/Web/uiauto 与真实 CLI 验证仍未完成。

结论：**尚需修复上述 P1/P2 问题并补齐 M4 与真实 CLI 验证后，才能达到可验收的异构/跨机多 Agent 评审闭环。**

---

# 第五轮复审（提交 `dfc8c50`）

> 复审日期：2026-12-28  
> 本轮提交修复第四轮列出的 2.1~2.4：UI nonce 独立存储、外部 agent 轮询回退与线程同步、Codex 临时 home 清理、无效 delegateToken 拒绝。4 个 Node 测试套件仍全部通过（本轮未新增测试用例）。

## 1. 本轮确认修复

- **UI nonce 移出 `local-service.json`**：写入独立文件 `ui-nonce-<port>`，不再与 MCP 连接凭据混放。✔（隔离仍不彻底，见 2.1）
- **外部启动 agent 轮询 nonce 失配**：`remote_list_approvals` 在未传 UI nonce 时会回退读取 agent 自己写出的 `agent-ui-nonce-<port>` 文件；桌面轮询收到 `ok:false` 后也会用 NULL nonce 重试。✔
- **轮询线程数据竞争**：增加 `s_appr_lock` 互斥量保护 `job->done`；去掉仅记录最后一个 id 的去重，改为按待审批列表循环弹窗。✔
- **Codex 临时 `CODEX_HOME` 清理**：`runner.cleanup()` 已移出 `if (hub.tempCwd)` 块，`hubScheduleIdle` 与 `hub.finishExit` 都会调用。✔
- **无效 `delegateToken`**：`subscribe` 携带未知 token 时返回 `INVALID_DELEGATE_TOKEN` 并拒绝。✔（未带 token 的根调用仍无法区分，属于上一轮已说明的限制）

## 2. 本轮剩余问题

### 2.1 P1：UI nonce 仍落盘为同用户可读文件，审批隔离仍不彻底

- `ensure_local_ui_nonce()` 生成/加载的桌面 nonce 会通过 `ui_nonce_save_file()` 写到 `%LOCALAPPDATA%/piGui/ui-nonce-<port>`（或平台等价目录）。
- 本机以同一 OS 用户运行的 Codex/Hermes/Pi 等 Agent（或它们执行的 shell）仍可直接读取该文件，从 loopback 调 `approval_respond` 自审批。
- 相比上一轮只是不再与 `local-service.json` 混放，秘密仍可被同用户本地进程发现；`write_file_all` 在 POSIX 下通常为默认权限，未必有 0600 保护。
- 建议：桌面进程使用仅自身可访问的 OS 句柄/受保护存储或本机 IPC，不要以普通文件长期保存 UI nonce；至少应限制文件权限并评估同用户 Agent 读取风险。

### 2.2 P2：切换本机服务端口后 nonce 持久化可能失配

- `local_service_load()` 会按加载到的 `s_local_port` 读取 `ui-nonce-<port>`。
- 如果用户在桌面远程弹窗修改端口并启动新 agent：`s_local_ui_nonce` 若已有旧端口 nonce 则不为空，`ensure_local_ui_nonce()` 不会为新端口生成并保存文件。
- 之后桌面重启：读取新端口对应的 `ui-nonce-<port>` 文件不存在，会生成新 nonce；若旧新端口 agent 仍存活并使用旧 nonce，则出现失配。
- 建议：只在切换到新端口时重新加载/保存该端口的 nonce，确保 nonce 与端口绑定一致。

### 2.3 P2：轮询回退依赖字符串匹配，且 C 端未补自动化测试

- 轮询线程用 `strstr(json, "\"ok\":false")` 判断 nonce 失配，依赖 JSON 字符串格式；建议解析 JSON 明确判断错误码，避免格式差异导致回退失效。
- 本轮提交没有新增任何测试文件，Node 测试仍是上一轮用例；nonce 文件读写、轮询回退、清理条件、无效 delegateToken 等均缺少自动化验证（C 侧也没有 uiauto 覆盖）。
- 此外 `write_codex_home` 复制整个 `CODEX_HOME` 后直接追加 `[mcp_servers.pigui-rt]`；若用户原配置已存在同名 table，TOML 会出现重复 table 错误；建议先检测/合并。

### 2.4 仍未解决的旧项

- **M4 UI/回归仍缺**：M4.3 新建会话后端选择器、M4.5 主机+Agent 选择弹窗、M4.2 多格式配置复制、M4.4 Web caller 渲染、M4.7 Web 审批卡片、uiauto 回归测试。
- **depth 守卫仍可被无 token 调用绕过**：Hub 只能校验请求里自带的 delegateToken；不带 token 直接 WS `subscribe` 仍可用 `origin.depth=0`。本轮仅补了“带无效 token 时拒绝”。
- **回源仍依赖远端反向直连源主机** LAN IP:端口，跨 NAT/防火墙可用性未解决。
- **Hermes/Antigravity 真实 CLI 行为未验证**（`reject_once` 策略、`agy --read-only`、helper 命令）。
- **`open_workspace` 未真正绑定任务/会话**；**`read_session` needResync 历史补齐**未实现。

## 3. 第五轮结论

`dfc8c50` 正确修复了上一轮列出的 4 个具体问题中的 3.5 个（nonce 分离、回退、清理、token 校验），4 个 Node 套件全部通过，但：

1. UI nonce 仍以普通文件落盘且同用户可读，审批自审批风险未彻底消除；
2. 端口切换场景 nonce 持久化/加载不一致；
3. 轮询错误判断依赖字符串匹配，且本轮修复均无新增自动化测试；
4. M4 UI/回归、depth 省略 token 绕过、回源网络模型等旧项仍未解决。

结论：**可演示、测试通过，但仍未达到严格验收要求；建议继续修复 2.1、2.2 并补齐测试与 M4 缺口。**

---

# 第六轮复审（提交 `ca4c89e`）

> 复审日期：2026-12-28  
> 本轮提交只处理第五轮的小项（端口绑定 nonce、文件权限、JSON 轮询判断、Codex TOML 去重与两个测试），**截图中列出的“第五节旧项”本轮均未修改**。4 个 Node 测试套件仍全部通过。

## 1. 本轮确认修复（第五轮剩余项）

- **端口绑定 UI nonce**：新增 `s_local_ui_nonce_port`，`ensure_local_ui_nonce` 检测端口变化时按新端口重新加载/生成 nonce。✔
- **nonce 文件权限**：保存后 POSIX `chmod(0600)`，Windows `_chmod(_S_IREAD|_S_IWRITE)`。✔（同 OS 用户仍可读，见 2.1）
- **轮询 JSON 判断**：改为 `approval_reply_ok()` 用 cJSON 解析 `ok`，不再依赖 `strstr("\"ok\":false")`。✔
- **Codex TOML 去重**：检测已有 `[mcp_servers.pigui-rt]` 时改用 `pigui-rt-bridge` 避免重复表。✔
- **新增测试**：
  - 无效 `delegateToken` 被 `INVALID_DELEGATE_TOKEN` 拒绝；
  - `list_approvals` 无 UI nonce 被拒、带 nonce 可列待审批项。✔

## 2. 截图中列出的旧项核对（仍未解决）

### 2.1 M4 交互 UI / 回归（未改）

本轮未触碰 M4 相关代码，仍缺失：
- **M4.3** 新建会话入口选择目标后端 Agent：无实现；
- **M4.5** “多 Agent 评审”仅右键注入通用 prompt，没有“勾选主机 + Agent”弹窗；
- **M4.2** “复制 MCP 配置”只复制通用 `mcpServers` JSON，无 Antigravity/Codex/Hermes/Pi 格式选择；
- **M4.4** Web 端 `web_app.c` 只解析 `item->caller`，没有渲染 caller 角标；
- **M4.7** Web 端没有 `__approval_request` / 审批卡片处理，只有桌面端有；
- 缺少 `uiauto` 回归测试（tools 下没有相关新增脚本）。

### 2.2 depth 无 token 绕过（未改）

- Hub 现在只在请求**自带** `origin.delegateToken` 时校验：未知 token 返回 `INVALID_DELEGATE_TOKEN`。
- 如果被委派 Agent 不带 `delegateToken`（直接构造 `subscribe` 或剥离环境变量重起 MCP），代码直接接受 `origin.depth = 0`（`pigui-agent.js` 3755 行 `if (origin && req.origin && typeof req.origin.delegateToken === "string")`）。
- 没有根级 spawn 凭证/签名，Hub 仍无法区分普通根调用与“丢了 token 的子调用”，递归深度仍可被绕过。

### 2.3 回源网络模型（未改）

- 仍为远端 Runner 直接连接 `pickAdvertiseHost()` 选出的源主机 LAN IP + 端口（`tools/pigui-mcp.js:722,800`）。
- 没有改为经现有 1 跳中继连接代理 `rt_ls/rt_read`；NAT/防火墙/跨网段场景仍可能不可达，测试通过 `PIGUI_RT_HUB_HOST=127.0.0.1` 同机绕过。

### 2.4 真实 CLI 验证（未改）

- 测试仍只使用 `fake_codex.js`、`fake_agy.js`、`fake_hermes_acp.js`；
- 真实 Hermes ACP `reject_once` 分类、真实 `agy --read-only` 与 helper 命令/网络可用性均未验证。

### 2.5 `open_workspace` 绑定与 `read_session` needResync（未改）

- `open_workspace` 仍只在 localhost 上校验 `sessionPath` 非空（`pigui-agent.js:4850` 附近），不验证它是否属于真实 dispatch 任务；MCP 仍传合成 `auto@<cwd>#<timestamp>`。
- `tools/pigui-mcp.js` 中仍没有 `needResync` / `get_entries` / `get_messages` 恢复逻辑；重连遇到环缓冲缺口时 `read_session` 只能返回已收到的事件。

## 3. 本轮仍存在的少量新/旧细节

- **UI nonce 仍以普通文件落盘**：即使 `chmod 0600`，同一 OS 用户运行的本地 Agent 仍可读取 `ui-nonce-<port>` 并调用 `approval_respond` 自审批；Windows `_chmod` 也不是按用户 ACL 隔离。该风险已被提交说明承认，但未通过 OS IPC/受限句柄真正消除。
- **Codex TOML 去重仅匹配精确 `[mcp_servers.pigui-rt]`**：若原配置已有 `[mcp_servers.pigui-rt-bridge]`、带空白变体或点分表写法，仍可能重复。
- 截图中列出的五项旧项本轮提交说明也确认“未改”，仅处理第五轮小项。

## 4. 第六轮结论

`ca4c89e` 修掉了第五轮的小项并补了两个测试，4 个 Node 套件全部通过；但**截图里的五项旧项确实都还没改**：

1. M4 交互 UI / 回归缺失；
2. depth 无 token 仍可绕过；
3. 回源仍直连源主机，未走 1 跳中继；
4. 真实 Hermes/Antigravity CLI 未验证；
5. `open_workspace` 未强绑定任务、`read_session` 的 `needResync` 补齐未实现。

因此当前仍不通过验收，需要针对上述五项继续开发，而不是继续打磨非阻塞细节。
