# 多 Agent 会话互通与跨机协同（Hub + MCP）需求与任务文档

关联前置任务：[session-hub-sync-task.md](./session-hub-sync-task.md)（已完成）  
建议分支：`feature/multi-agent-hub-mcp`

---

## 1. 背景与目标

`session-hub-sync` 已在 `pigui-agent.js` 中完成了核心分布式会话基础设施：

- 标准 RFC6455 WebSocket + `PIGUI2` HMAC 握手 + AES-256-GCM 帧加密；
- Session Hub（按规范化 `sessionPath` 维护唯一进程、多端订阅、`seq` 环形缓冲、断线重放、输入串行化、响应单播、用户消息去重、空闲回收与 `ephemeral:*` 路径重绑定）；
- **1 跳网关中继**（读取本机 `hosts.json`，聚合本机与所有已登记远端 `pigui-agent` 的会话，按 `hostId` 加密转发 `subscribe` 与短连接请求）；
- 本机服务管理（`local-service.json`、mDNS 局域网发现、SSH 一键部署远端 `pigui-agent.js`）。

在此底座之上，本需求旨在将 `piGui` 升级为 **多 Agent 跨会话协同与跨机调度平台**：

1. **任意一方发起、自动分发执行**：支持从 **Pi（含 piGui 桌面/Web/手机端）、Antigravity、Codex、Hermes** 任意一方会话中发起任务，自动派发给本机或远端电脑上的其他 Agent 执行，并回收结果、支持多轮会话互动。
2. **可视化直播与随时人工接管**：外部 Agent（Antigravity / Codex / Hermes）派发到 Hub 的任务，均在 `piGui` 侧栏与聊天窗口中实时同步显示（流式回复、思考块、工具调用）；用户可随时围观、插话（`steer`）或停止（`interrupt`）。
3. **首个落地场景（MVP 验收目标）：异构多 Agent 代码评审（Write → Review → Fix 闭环）**：
   - 某个 Agent 写完代码后，自动将改动（`git diff` / commit / 文件列表）分发给 1 个或多个**异构 Agent**（本机或远端）并发评审；
   - 评审 Agent 产出结构化评审意见（严重级别、文件行号、原因与修改建议）；
   - 编写方接收意见后可**多轮追问/辩论**，修复后触发复审直至通过。
4. **保持 piGui 工程基因**：Node 侧继续保持零 npm 外部依赖单文件风格；不破坏现有 C 客户端 / WASM 客户端协议兼容性；所有通信继续复用 `PIGUI2` 加密通道。

---

## 2. 总体架构

```text
[Antigravity] ──┐
[Codex CLI]   ──┼── MCP (stdio / 本地 HTTP) ──► [tools/pigui-mcp.js]
[Hermes]      ──┤                                      │
[Pi CLI/GUI]  ──┘                                      │ WebSocket + PIGUI2 加密
                                                       │ (自动读 local-service.json)
                                                       ▼
[桌面 piGui]  ─── WebSocket + PIGUI2 加密 ───► [本机 pigui-agent.js]
[手机 / WASM] ─┘                                 ├── SessionRoom（房间 / 广播 / 队列 / 状态）
                                                 │     └── Pluggable Runner:
                                                 │           • PiRunner          (pi --mode rpc)
                                                 │           • AcpRunner         (hermes acp 等 ACP)
                                                 │           • CodexRunner       (codex exec --json)
                                                 │           • AntigravityRunner (agy -p --output-format json)
                                                 └── 1 跳加密中继 (读取 hosts.json)
                                                       └── [远端电脑 pigui-agent.js]
                                                             └── 远端 SessionRoom + Runner 池
```

### 关键设计原则

- **单入口连接**：Antigravity / Codex / Hermes / Pi 只需配置**一个**本地 `pigui-mcp.js`，由本机 `pigui-agent.js` 通过现有 1 跳中继触达 `hosts.json` 中的全部远端电脑，避免 $N \times M$ 配置爆炸。
- **房间与驱动解耦**：`SessionRoom` 只负责多端订阅、`seq` 缓冲、输入串行化与轮次状态；各 Agent 的进程启动、参数拼装、stdout 事件翻译全部下沉到 `Runner`。
- **统一事件模型**：所有非 Pi Runner 将各自输出翻译为 pi 兼容的 Hub 事件流（`agent_start` / `message_start` / `message_update` / `message_end` / `tool_execution_*` / `agent_end`）并落盘标准 `.jsonl` 会话文件，使 `piGui` 桌面端、WASM/手机端几乎零改造即可实时渲染与回看。
- **异步优先**：MCP 派发接口立即返回会话标识与 `startSeq`，通过 `wait_turn` / `read_session` 拉取结果，避免长耗时评审或编码任务触发 MCP 客户端超时。
- **跨机评审仓库一致性（强制）**：远端机器执行代码评审时，必须能够访问与编写方**相同 commit 的 git 仓库**——可以是远端本地已有同 commit 的 checkout，也可以是经 `rt_ls` / `rt_read` 只读回源访问编写方仓库。两者都不满足时任务必须快速失败，不能继续评审（详见 FR7）。`rt_ls` / `rt_read` 仅限本次评审工作区文件夹内访问，超出范围必须由源主机用户显式授权。

---

## 3. 详细功能需求

### FR1：Session Hub 解耦与能力发现（`pigui-agent.js`）

1. **SessionRoom 与 Runner 拆分**
   - 将现有 `hubSpawn` / `hubHandlePiLine` / `hubWriteStdin` 中的 Pi 专用逻辑抽离为 `PiRunner`，保持现有 `pi --mode rpc` 行为 100% 兼容。
   - 统一 `Runner` 抽象接口：
     - `start(cwd, sessionPath, opts)`
     - `sendInput(payload)`（含 `prompt` / `steer` / `follow_up` / `abort` / `get_state` / `get_messages` 等）
     - `stop(timeoutMs)`
     - 事件回调：`onEvent(ev)`、`onResponse(resp)`、`onExit(code, stderr)`。
2. **房间运行态与轮次追踪**
   - `SessionRoom` 记录以下轻量状态：
     - `agentKind`：`"pi" | "codex" | "antigravity" | "hermes"`（默认 `"pi"`）
     - `running`：`boolean`（收到 `agent_start` 置 `true`，收到 `agent_end` 或进程退出置 `false`）
     - `lastTurnEndSeq`：最近一次 `agent_end` 的广播序号
     - `turnCount`：已完成轮次计数
     - `origin`：可选来源元数据（如 `{ clientKind: "mcp", caller: "codex@local", depth: 1 }`）
   - `hello` 响应增量携带可选字段 `agentKind`、`running`、`lastTurnEndSeq`（旧客户端忽略未知字段，保持向后兼容）。
3. **本机与远端 Runner 能力探测**
   - 启动时（或按需缓存）探测本机可用 CLI：`pi`、`codex`、`agy`、`hermes`（支持环境变量覆盖路径，如 `PIGUI_CODEX_CMD`、`PIGUI_AGY_CMD`、`PIGUI_HERMES_CMD`）。
   - `ping` 响应增加 `runners: [{ kind, available, version?, modes }]`。
   - 新增短连接动作 `list_agents`（支持 `includeRemote: true`）：聚合返回本机与 `hosts.json` 中所有远端主机的在线状态、可用 `runners` 列表及当前活跃 `hubs`（含 `sessionPath`、`agentKind`、`running`、`seq`）。

### FR2：多后端 Runner 适配层

所有非 Pi Runner 均遵循两个共同约束：
- **会话持久化**：在 `sessionsRoot()` 下生成与 Pi 同目录结构、带标准 `{"type":"session", ..., "agentKind":"..."}` 头的 `.jsonl` 文件，并在每轮对话结束时追加 `message` 记录，保证 `list_sessions` 与历史加载可直接识别；
- **非交互安全执行**：支持 `mode: "review" | "edit"` 选项，`review` 模式强制走只读权限策略（防止评审 Agent 擅自改代码）。

| Runner | `agentKind` | 底层驱动命令 | 会话多轮机制 | 事件流归一化要点 |
| :--- | :--- | :--- | :--- | :--- |
| **PiRunner** | `pi` | `pi --mode rpc` | 原生长驻进程 | 复用现有逻辑，零改动 |
| **AcpRunner** | `hermes`（及通用 ACP） | `hermes acp` | 原生长驻 JSON-RPC 2.0 进程 | 映射 `session/update`（`AgentMessageChunk` / thought / tool_call）为 Hub 事件；`resume_session` 阶段屏蔽重复历史回放 |
| **CodexRunner** | `codex` | `codex exec --json` | 按轮调用 + 保留 `thread_id` 做 `resume` | 解析 JSONL 事件流翻译为 `message_update` / `tool_execution_*`；`review` 模式强制只读沙箱；提示用户配置 `mcp_optional_startup_grace_ms = 0` |
| **AntigravityRunner** | `antigravity` | `agy -p --output-format json`（后续可选接入 `ConversationService`） | 传递会话上下文摘要或 `conversationId` 续接 | 将输出与工具日志归一化为标准 `message_start/update/end` 与 `agent_end` |

> **CLI 前置说明**：某台机器只有作为某个 Agent 的**被调用执行方**时，才需要安装对应 CLI（`pi` / `@openai/codex` / `agy` / `hermes`）；仅作为**发起方（MCP 客户端）**时不需要安装其他 Agent 的 CLI。

### FR3：统一 MCP 桥接服务（`tools/pigui-mcp.js`）

- 零 npm 外部依赖，实现标准 MCP JSON-RPC over `stdio`（后续可扩展本地 Streamable HTTP）。
- 连接配置优先级：命令行参数 / 环境变量 → 自动读取 `piGui` 的 `local-service.json`（Windows: `%LOCALAPPDATA%\piGui\local-service.json`，macOS: `~/Library/Application Support/piGui/local-service.json`，Linux: `~/.local/share/piGui/local-service.json`）。
- 复用 `pigui-agent.js` 中已实现的 RFC6455 WS 客户端 + `PIGUI2` HMAC + AES-256-GCM 加解密模块（抽成共享逻辑或单文件内联）。
- 暴露 8 个统一工具（其中 `rt_ls` / `rt_read` 为远端只读回源文件接口，见 FR7）：

| 工具名 | 参数 | 返回值 | 用途 |
| :--- | :--- | :--- | :--- |
| `list_agents` | `{ includeRemote?: boolean }` | 本机与远端主机、在线状态、可用 `runners`、活跃会话列表 | 自动发现可用执行节点与异构 Agent |
| `dispatch_task` | `{ hostId?, agentKind, cwd, sessionPath?, prompt, mode?: "review"\|"edit", title?, caller?, depth? }` | `{ ok, hostId, agentKind, sessionPath, startSeq, depth }` | 异步派发新任务或向指定会话发起任务（立即返回，不阻塞） |
| `wait_turn` | `{ hostId?, sessionPath, fromSeq, timeoutMs?: number }` | `{ status: "done"\|"timeout"\|"exited", lastSeq, replyText, toolSummary, error? }` | 订阅等待指定会话当前轮次 `agent_end`，返回最终回复与工具摘要 |
| `send_message` | `{ hostId?, sessionPath, message, mode?: "prompt"\|"steer"\|"follow_up", depth? }` | `{ ok, startSeq }` | 在已有会话中继续多轮追问、反驳评审意见或要求复审 |
| `read_session` | `{ hostId?, sessionPath, fromSeq?, limit? }` | `{ running, seq, messages, events }` | 拉取进度或增量事件流 |
| `interrupt_session` | `{ hostId?, sessionPath }` | `{ ok }` | 中断跑偏、超时或不再需要的远端任务 |
| `rt_ls` | `{ workspaceId, path?, depth?, maxEntries? }` | `{ ok, workspaceId, commit, entries: [{ path, type, size? }], truncated }` | 列出源主机只读工作区中指定目录/commit 下的文件（供远端评审 Agent 回源列目录） |
| `rt_read` | `{ workspaceId, path, offset?, limit?, maxBytes? }` | `{ ok, workspaceId, commit, path, content, offset, lines, totalLines, truncated }` | 按行范围只读回源源主机仓库中的文件内容（供远端评审 Agent 回源读文件） |

### FR4：安全护栏与防失控机制

1. **防递归死循环（Depth Guard）**：
   - `dispatch_task` 与 `send_message` 携带整数 `depth`（默认 `0`）；Hub 侧强制校验 `depth <= MAX_DISPATCH_DEPTH`（默认 `1`，可通过 `PIGUI_MAX_DISPATCH_DEPTH` 调整）。
   - 当 `depth >= MAX_DISPATCH_DEPTH` 时，Runner 自动在发送给子 Agent 的系统提示/前缀中注入约束：“你是被委派的执行/评审节点，请直接完成本轮任务并返回结果，禁止再次调用 `dispatch_task` 委派其他 Agent。”
2. **评审只读保护**：
   - `mode: "review"` 派发时，Runner 层优先启用对应 CLI 的只读模式（如 Codex 默认 read-only sandbox），并在任务前缀附加只读评审指令，防止评审方直接修改工作区文件。
3. **目录与路径校验**：
   - 继续沿用 `pigui-agent.js` 的目录合法性与 symlink 逃逸校验；禁止跨越越权路径删除或读写会话文件。
4. **并发写冲突保护（后续增强）**：
   - 当多个 Agent 需要同时以 `mode: "edit"` 修改同一 Git 仓库时，支持可选参数 `worktree: true`，由 Hub 自动为该会话创建独立 `git worktree` 分支并在完成后返回分支名与 diff。

### FR5：首个核心应用场景 ——「异构多 Agent 代码评审」

#### 场景闭环流程

```text
1. [编写方 Agent（如 piGui 里的 Pi）] 完成代码实现，产生本地改动（git diff / 分支提交）
2. [发起评审] 编写方调用 list_agents 发现异构评审者（如本机 codex + 远端 antigravity / hermes）
3. [并发派发] 编写方打包变更上下文（目标描述 + git diff / 文件清单），并发调用 dispatch_task(mode="review")
4. [实时围观] piGui 侧栏自动出现对应评审会话，用户可点开实时查看各评审 Agent 的阅读与分析过程，随时插话
5. [结构化回收] 编写方调用 wait_turn 收集各方评审报告，按严重级别（P0/P1/P2/Nit）归并去重
6. [辩论与修复]
   - 若某条意见有疑问 → 调用 send_message 在原评审会话追问确认
   - 确认有效问题 → 编写方修改代码并跑测试
7. [复审闭环] 编写方调用 send_message 把新 diff 发回原评审会话复审，直到评审方给出 APPROVE / 无 P0-P1 问题
```

#### 统一评审输出契约（放入共享 Skill / Prompt 模板）

要求评审 Agent 在回复末尾输出标准 Markdown 区块（便于人类阅读也便于发起方解析）：

```markdown
## Review Verdict: APPROVE | REQUEST_CHANGES | COMMENT

### Summary
- 一句话总体评价

### Findings
1. **[P0|P1|P2|Nit]** `path/to/file.c:120-135` — 问题标题
   - **问题**：具体缺陷与触发条件
   - **建议**：明确修复思路或补丁示例
```

### FR6：piGui UI 集成（桌面端 C / Web 端）

1. **会话身份可视化**：
   - `session_info_t` 扩展 `agent_kind` 字段（从 `.jsonl` 头或 `list_sessions` 解析，缺省为 `"pi"`）；
   - 侧栏会话行显示简短 Agent 徽章（如 `[Codex]` / `[AGY]` / `[Hermes]`，`Pi` 默认保持简洁不加冗余标签）。
2. **多后端新建会话**：
   - 项目行 `+` 或菜单新建会话时，若目标主机有多个可用 Runner，允许选择后端 Agent（默认仍为 `Pi`，不增加单后端用户操作步骤）。
3. **远程主机管理弹窗增强**：
   - 在本机服务卡片和每台远端主机行展示在线探测到的可用 Agent 标签（如 `pi · codex · agy · hermes`）；
   - 在本机服务卡片新增 **「复制 MCP 配置」** 按钮（弹窗或下拉可选 Antigravity / Codex / Hermes / Pi 格式，一键复制标准配置 JSON/TOML/YAML）。
4. **一键发起异构评审（快捷入口）**：
   - 在聊天输入区工具条或会话右键菜单增加 **「多 Agent 评审」** 快捷动作：弹出轻选择框勾选参与评审的主机 + Agent（如 `本机 Codex`、`远端 Hermes`），确认后向当前会话注入标准评审指令，触发当前编写 Agent 自动走完评审闭环。
5. **跨端消息来源标记**：
   - 当 Hub 广播的 `message_start(role=user)` 携带 `meta.caller`（如 `codex@local`、`antigravity@win-pc`）时，在用户消息气泡顶部显示来源角标，区分“人类输入”与“其他 Agent 派发”。

### FR7：跨机仓库一致性规则与远端只读文件接口（`rt_ls` / `rt_read`）

#### 7.1 强制规则：远端评审必须访问相同 commit 的仓库

- **规则**：当目标主机（`hostId` 为远端）执行 `mode: "review"` 任务时，Hub 在派发阶段必须确认远端 Reviewer 能访问与编写方**相同 commit** 的 git 仓库；无法确认时 `dispatch_task` 直接返回失败（`ok: false, code: "REPO_NOT_AVAILABLE"`），不得静默降级或仅凭 prompt 文本继续评审。
- **两种合法途径**（满足其一即可）：
  1. **远端本地仓库**：远端机器上已有该仓库的同 commit checkout（或 `worktree`）。远端 Runner 启动前校验 `git rev-parse HEAD` 与派发上下文中的 `commit` 一致；若编写方存在未提交改动，还需校验工作区 diff 摘要 `treeDigest` 一致。不一致返回 `COMMIT_MISMATCH` 并中止本轮。
  2. **只读回源访问（`rt_ls` / `rt_read`）**：远端机器没有仓库或不便同步时，远端 Reviewer 通过 Hub 中继回调编写方（源主机）的只读工作区接口，按文件粒度读取同 commit 的文件内容。源主机每次响应都校验当前 `HEAD`（及 `treeDigest`）仍与派发时绑定的快照一致。
- **派发参数与返回值扩展**：
  - `dispatch_task` 新增可选参数 `repoAccess?: "local" | "rt" | "auto"`（默认 `"auto"`：优先远端本地同 commit 仓库，否则启用 `rt` 回源）。
  - 返回值与远端订阅参数新增 `workspace: { workspaceId, commit, treeDigest, mode: "review", rootLabel }`。`workspaceId` 是由源主机签发、绑定“源仓库路径 + commit + treeDigest + 任务会话”的只读句柄，不能由客户端任意伪造。
  - 远端 `subscribe` / `hello` 透传 `workspace`，Runner 在启动时把 `workspaceId` 与 `rt_ls` / `rt_read` 能力提供给评审 Agent（MCP 工具或 ACP 工具调用映射），并在任务提示中声明“只读回源文件位于源主机，必须通过 rt_ls / rt_read 访问”。
- **只读约束**：`rt_ls` / `rt_read` 仅允许 `mode: "review"`（或显式授权只读）任务调用，永远只读，不提供写入/删除/执行能力；任何提交类操作仍由编写方在原会话完成。
- **访问范围约束（默认工作区）**：`rt_ls` / `rt_read` 默认**仅允许访问本次评审工作区的文件夹**（`dispatch_task` 绑定并签发的 `workspace.root`，通常为仓库根或指定的子目录）。任何超出该工作区范围的路径默认拒绝；如确需访问工作区外的文件，必须由**源主机用户显式授权**（见 7.3），不得自动放行。

#### 7.2 `rt_ls` / `rt_read` 协议约定

两个接口均为 Hub action（短连接或经 1 跳中继回源转发），服务端是**工作区所有者（源主机）的 `pigui-agent.js`**；`tools/pigui-mcp.js` 同时把二者暴露为 MCP 工具，便于任意异构 Agent 直接调用。

**`rt_ls` 请求/响应**：

```json
{"type":"__agent","action":"rt_ls","workspaceId":"ws_9f3c2ab","path":"src/","depth":1,"maxEntries":2000}
{"type":"__agent_response","action":"rt_ls","ok":true,"workspaceId":"ws_9f3c2ab","commit":"9f3c2ab...","entries":[{"path":"src/main.c","type":"file","size":1234},{"path":"src/util","type":"dir"}],"truncated":false}
```

**`rt_read` 请求/响应**：

```json
{"type":"__agent","action":"rt_read","workspaceId":"ws_9f3c2ab","path":"src/main.c","offset":1,"limit":400,"maxBytes":131072}
{"type":"__agent_response","action":"rt_read","ok":true,"workspaceId":"ws_9f3c2ab","commit":"9f3c2ab...","path":"src/main.c","offset":1,"lines":400,"totalLines":812,"content":"...","truncated":true}
```

- `path` 一律是**相对仓库根目录的路径**；`offset` 从 1 开始；`limit` 默认 400 行、上限 2000 行；`maxBytes` 默认 128KB、硬上限 256KB；单文件超出需分段读取。
- 目录列举仅返回受控文件集（`git ls-files` 跟踪文件 + 本次 diff 涉及文件），`depth` 默认 1、上限 3，`maxEntries` 上限 5000。
- 错误码统一为 `ok: false` 并带 `code`：`WORKSPACE_NOT_FOUND`、`WORKSPACE_EXPIRED`、`PATH_ESCAPE`、`OUT_OF_WORKSPACE`、`NEED_USER_APPROVAL`、`APPROVAL_DENIED`、`APPROVAL_EXPIRED`、`NOT_FOUND`、`NOT_TEXT`（二进制/图片拒绝，走附件通道）、`TOO_LARGE`、`COMMIT_MISMATCH`、`READONLY_MODE_ONLY`、`QUOTA_EXCEEDED`。
- 防滥用护栏：
  - 每一路径校验都必须同时满足“词法在 `workspace.root` 内 + `realpath` 在 `workspace.root` 内”；`..`、绝对路径、symlink 逃逸出工作区的请求一律归为 `OUT_OF_WORKSPACE`，走 7.3 的用户授权流程而非直接返回内容；
  - 禁止访问 `.git/` 内部；敏感文件（如 `.env`、私钥）即使在 `workspace.root` 内也默认拒绝，需要用户单独授权；
  - 每个 `workspaceId` 有总读取配额（默认 16MB / 任务）与速率限制，超限返回 `QUOTA_EXCEEDED`；
  - `workspaceId` 在任务结束或源仓库 `HEAD` / `treeDigest` 变化后失效，避免评审读到不一致快照。

#### 7.3 工作区外访问的用户授权流程

- **默认范围**：`rt_ls` / `rt_read` 只在 `workspace.root` 目录树内自动放行；工作区外的任何请求（包括 `path` 逃出根目录、`realpath` 指向外部、访问敏感文件）一律拦截，返回：

```json
{"type":"__agent_response","action":"rt_read","ok":false,"code":"NEED_USER_APPROVAL","approvalId":"ap_7d1e","requestedPath":"D:/secrets/config.json","expiresAt":1700000123456}
```

- **授权交互**：源主机 `pigui-agent.js` 收到越界请求后，向源主机 `piGui`（桌面/本机界面）推送授权询问事件（新 `__hub` op，如 `approval_request`），展示：请求方（`hostId` / `agentKind` / `sessionPath`）、操作类型（`rt_ls` / `rt_read`）、解析后的**绝对真实路径**、原因与有效期。用户可选择**允许一次 / 拒绝**（可选提供“本次任务允许该路径”）。
- **授权凭证**：用户允许后生成 `approvalId`，绑定到 `workspaceId + 解析后绝对路径 + 操作类型 + 任务会话`，默认短有效期（如 5 分钟）且单次有效；调用方需在 `rt_ls` / `rt_read` 中带回 `approvalId` 重试。`approvalId` 不可跨任务、跨工作区、跨路径复用。
- **无界面或拒绝场景**：若源主机无在线 `piGui` 界面可确认，或用户在超时前未响应，默认视为拒绝并返回 `APPROVAL_DENIED` / `APPROVAL_EXPIRED`；禁止因无人值守自动放行。
- **审计**：每一次工作区外访问请求、授权/拒绝结果、授权人身份（本机用户）与时间戳均记入源主机审计日志，供事后核查。
- **UI 要求**：`piGui` 需提供模态/侧栏授权卡片（列入 M4），其中“允许”按钮不得设为默认自动确认，且授权提示需清晰的显示绝对路径。

### FR8：第三方 Agent CLI 路径配置界面（piGui）

- **目标**：在 piGui 中提供可视化配置界面，为本地第三方 Agent（Pi / Codex / Antigravity / Hermes）指定 CLI 可执行路径或启动命令，解决 CLI 未加入 `PATH`（例如 Codex 桌面版内置 `codex.exe`）导致 `probeRunner` 检测不到的问题。
- **配置项**：
  - Pi：`PIGUI_PI_CMD`
  - Codex：`PIGUI_CODEX_CMD`
  - Antigravity：`PIGUI_AGY_CMD`
  - Hermes：`PIGUI_HERMES_CMD`
  - 每项支持填写可执行文件完整路径，允许包含启动参数（按命令行解析，路径可带引号/空格）。
- **持久化与实际生效**：
  - 配置保存到应用状态目录的独立 JSON 文件（如 `agent-cli.json`），重启 piGui 保留；不写入 `local-service.json`，避免与连接凭据混放。
  - 启动本机 `pigui-agent.js` 时把已配置项注入对应环境变量；留空表示沿用系统环境/自动探测（`PATH`、默认命令）。
  - 保存后提示“需重启本机服务生效”，并提供重启本机服务或自动应用入口；重启后 `ping` / `list_agents` 的 `runners` 应反映新的 `available` 与路径。
- **界面与交互**：
  - 在远程主机管理弹窗（`dlg_remote`）或设置入口增加「Agent CLI 路径…」按钮，打开独立对话框（`dlg_agent_cli`）。
  - 对话框展示 4 个 Agent 的路径输入框、对应的环境变量名、当前探测状态（可用/未找到）与说明；支持保存、清空单项、恢复自动探测、关闭。
  - Windows 路径与含空格路径需正确保留；界面文案加入 i18n 8 语种并补 `uiauto` 回归用例。
  - 远端主机的 CLI 路径暂不在此界面统一配置（可由各远端主机环境变量配置；后续可扩展为按主机配置）。

---

## 4. 分阶段任务列表（Task Breakdown）

### 里程碑 M0：Hub 房间解耦与能力探测（`pigui-agent.js`）
- [ ] **M0.1** 将 `pigui-agent.js` 中 `hubSpawn` / `hubWriteStdin` / `hubHandlePiLine` 拆分为 `SessionRoom` 与 `PiRunner` 两层，保证现有 `tools/test_session_hub.js` 全部通过。
- [ ] **M0.2** `SessionRoom` 增加 `agentKind`、`running`、`lastTurnEndSeq`、`turnCount`、`origin` 状态追踪；在 `hello` 响应中透出可选字段，确保 C 客户端向后兼容。
- [ ] **M0.3** 实现本机 Runner 自动探测（`pi` / `codex` / `agy` / `hermes` 及环境变量覆盖），在 `ping` 中返回 `runners`。
- [ ] **M0.4** 新增 `list_agents` action（支持 `includeRemote: true` 经 1 跳中继聚合本机与 `hosts.json` 所有远端主机的可用 Runner 和活跃房间）。
- [ ] **M0.5** 扩展 `subscribe` 参数支持可选 `agentKind`、`mode`（`review`/`edit`）、`origin`（`clientKind`/`caller`/`depth`），并在 `handleRelaySubscribe` 中透传这些字段。
- [ ] **M0.6** 补充 `tools/test_session_hub.js` 用例覆盖 `list_agents`、轮次状态 `running/lastTurnEndSeq`、`depth` 校验与中继透传。
- [ ] **M0.7** 实现源主机只读工作区接口 `rt_ls` / `rt_read` 及 `workspaceId` 签发/校验（绑定仓库根 + commit + treeDigest + 默认访问范围 `workspace.root`），包含工作区内路径逃逸防护、工作区外拦截、只读/配额限制与错误码。
- [ ] **M0.8** 扩展 `dispatch_task` 仓库一致性校验：远端 `mode: "review"` 必须确认同 commit 本地仓库或启用 `rt` 回源，否则快速失败；`subscribe` / `hello` 透传 `workspace`。
- [ ] **M0.9** 实现工作区外访问的用户授权：`NEED_USER_APPROVAL` 响应、向 `piGui` 发送授权询问事件、`approvalId` 签发/单次失效校验与审计日志；无界面/超时默认拒绝。

### 里程碑 M1：统一 MCP 桥接服务（`tools/pigui-mcp.js`）
- [ ] **M1.1** 抽取或实现零 npm 依赖的 `pigui-agent` 加密 WebSocket 客户端模块（支持自动读取 `local-service.json` 连接本机 Hub，并支持环境变量覆盖）。
- [ ] **M1.2** 实现 `tools/pigui-mcp.js` 标准 MCP `stdio` Server（`initialize` / `tools/list` / `tools/call`）。
- [ ] **M1.3** 实现 8 个核心 MCP 工具：`list_agents`、`dispatch_task`、`wait_turn`、`send_message`、`read_session`、`interrupt_session`、`rt_ls`、`rt_read`。
- [ ] **M1.4** 实现 `depth` 递归防死循环守卫与长连接/短连接异常重连、清晰报错（例如本机 Hub 未启动时提示在 piGui 启动本机服务）。
- [ ] **M1.5** 编写自动化集成测试 `tools/test_mcp_hub.js`（使用 `fakepi_hub.js` 验证：MCP 发起任务 → 另一订阅客户端实时收到事件 → `wait_turn` 拿到完整结果 → `send_message` 多轮互动 → `depth` 超限拦截 → 1 跳中继到远端 Hub）。
- [ ] **M1.6** 在 MCP Server 中注册 `rt_ls` / `rt_read` 工具并转发到源主机 Hub，补充跨机回源读取、工作区外需授权（含拒绝/超时）与 commit 不匹配拦截的测试用例。

### 里程碑 M2：多后端 Runner 实现（Codex / Antigravity / Hermes）
- [ ] **M2.1** 实现统一的 `.jsonl` 会话文件落盘辅助模块（为非 Pi Runner 写入标准 `session` 头含 `agentKind`、用户与助手 `message` 记录，使 `list_sessions` 与 `piGui` 历史查看无缝兼容）。
- [ ] **M2.2** 实现 `CodexRunner`（封装 `codex exec --json` + `thread_id` 会话续接 + `review` 模式只读沙箱 + JSONL 事件翻译）。
- [ ] **M2.3** 实现 `AcpRunner`（通用 ACP JSON-RPC 2.0 stdio 客户端，首选适配 `hermes acp`，映射 `session/update` 事件流并处理 `resume_session` 历史去重）。
- [ ] **M2.4** 实现 `AntigravityRunner`（封装 `agy -p --output-format json`，支持上下文续接与事件归一化；预留 `ConversationService` 扩展口）。
- [ ] **M2.5** 编写假 CLI 桩脚本与 `tools/test_runners.js` 集成测试，验证 4 种 Runner 均可在同一 `SessionRoom` 中正常广播、被多端订阅、被 `wait_turn` 捕获 `agent_end` 并正常落盘。
- [ ] **M2.6** 为远端 Runner 接入 `rt_ls` / `rt_read`（工具映射或提示注入），并在 Runner 启动前落实规则 7.1 的仓库一致性校验（本地同 commit 或回源）。

### 里程碑 M3：首个应用场景落地 ——「异构多 Agent 代码评审」
- [ ] **M3.1** 编写三方/四方共用的代码评审 Skill 与规则模板（`docs/templates/code-review-skill.md` 及 `AGENTS.md` 示例），定义变更打包、并发派发、结构化 Findings 格式、多轮质疑与复审闭环协议。
- [ ] **M3.2** 编写四方客户端 MCP 接入配置示例文档（Pi / Antigravity / Codex / Hermes），包含 Codex `mcp_optional_startup_grace_ms = 0` 等避坑项。
- [ ] **M3.3** 端到端实测验收场景：
  - 场景 A：在 `piGui` 中用 `Pi` 写完一段代码 → 自动派发给本机 `Codex` + 远端 `Hermes`/`Antigravity` 并发评审 → 在 `piGui` 实时看到评审会话流 → 回收意见、追问一条细节、修改代码并复审通过。
  - 场景 B：在 `Antigravity` 或 `Codex` 中写完代码 → 通过 `pigui-mcp` 派发给本机/远端 `Pi` 评审 → 在 `piGui` 桌面端围观并人工插话一条额外审查要求 → 发起方收到含人工补充意见的评审报告。
- [ ] **M3.4** 验收「远端仓库一致性」：远端无同 commit 仓库且 `rt_ls` / `rt_read` 不可用时必须派发失败；远端同 commit 仓库或回源读取时评审正常完成，且 `COMMIT_MISMATCH` 场景被拦截。

### 里程碑 M4：piGui 桌面端 / Web 端 UI 集成
- [ ] **M4.1** `sessions.h` / `sessions.c` / `remote.c` 解析并透传 `agent_kind` 字段；侧栏会话行增加非 Pi 后端徽章（`Codex` / `AGY` / `Hermes`）。
- [ ] **M4.2** 远程主机管理弹窗（`app_remote_ui.inc`）展示本机与各远端主机探测到的可用 Agent 标签，并新增 **「复制 MCP 配置」** 按钮。
- [ ] **M4.3** 新建会话入口支持选择目标后端 Agent（仅当主机存在多个可用 Runner 时显示选择器）。
- [ ] **M4.4** 聊天气泡渲染（`chat.c` / `model.c`）支持展示外部 Agent 来源角标（`meta.caller`）。
- [ ] **M4.5** 增加 **「多 Agent 评审」** 快捷触发弹窗（勾选目标主机 + 评审 Agent，一键生成并发送评审指令到当前会话）。
- [ ] **M4.6** 补充 i18n 8 语种翻译条目与 `uiauto` UI 回归测试。
- [ ] **M4.7** 实现工作区外访问的用户授权卡片/弹窗（显示请求方、操作、绝对路径，提供允许一次/拒绝，非默认确认），并接入文件读取授权流程。

### 里程碑 M5（二期增强，非阻塞）
- [ ] **M5.1** `mode: "edit"` 支持可选 `worktree: true`，自动为并行修改同一仓库的 Agent 创建独立 `git worktree` 并回收分支 diff。
- [ ] **M5.2** `pigui-mcp.js` 可选支持 Streamable HTTP 模式，便于远程未安装 Node 的轻量客户端直连。
- [ ] **M5.3** `AntigravityRunner` 可选对接本机 `ConversationService`，支持在 Antigravity App 界面内直接同步新建可见会话。

---

## 5. 验收标准（MVP：完成 M0 ~ M3）

- [ ] 现有 `tools/test_session_hub.js`、无 GUI 单元测试与 `uiauto` 远端同步测试全部通过，无回归。
- [ ] 在仅启动本机 `piGui` Hub 服务（及可选一台远端 `pigui-agent`）的前提下，`tools/pigui-mcp.js` 无需手工复制端口/Token 即可自动连接。
- [ ] `Pi`、`Antigravity`、`Codex`、`Hermes` 任意一方均可作为发起方调用 `list_agents` / `dispatch_task` / `wait_turn` / `send_message` 与其他几方互动（含跨远端电脑 1 跳中继）。
- [ ] 至少跑通一次完整的「异构代码编写 → 并发只读评审 → 多轮追问 → 修复复审」闭环，且评审全过程可在 `piGui` 界面实时观看并可随时人工插话或停止。
- [ ] `depth` 超限时被 Hub 拦截，不会发生 Agent 间递归死循环。
- [ ] 远端机器执行代码评审前，Hub 强制确认其可访问相同 commit 的 git 仓库（本地同 commit checkout 或 `rt_ls` / `rt_read` 只读回源），否则派发明确失败，不存在“凭 diff 文本硬审”的静默降级路径。
- [ ] `rt_ls` / `rt_read` 仅暴露只读能力且严格限定在绑定工作区内，路径逃逸、symlink、commit 变更与超配额请求均被拒绝；任何工作区外访问必须经源主机用户显式授权，拒绝/超时/无界面时默认不放行，并有审计记录。

---

## 6. 后续演进路线（本地协作 → 异构 → 群组 → 跨机与扩展场景）

> 说明：本路线在 M0~M4 基础能力之上，以可重复的端到端测试为驱动逐步推进；**群组（Group）是最后的设计与实现阶段**。

### 6.1 统一会话标识与本地/远端服务语义

- **会话标识**：会话由 `hostId`（机器标识）+ `agentKind`（Agent 标识）+ `sessionId`（会话 ID / 规范化 sessionPath）唯一确定，后续群组、路由与展示均引用该三元组（可表示为 `pigui://<hostId>/<agentKind>/<sessionId>`）。
- **本地也是服务**：本机 `hostId` 为 `local`（或等效本机服务名），与远端主机使用同一套 `dispatch_task` / `subscribe` / workspace / review 语义，不再因目标是本机而走特殊捷径。
- [ ] **L0.1** 所有 `mode: "review"`（含本地 `hostId` 为空或 `local`）统一签发 workspace/commit 快照，并与远端一样执行 `COMMIT_MISMATCH` / `REPO_NOT_AVAILABLE` 校验。
- [ ] **L0.2** `PiRunner` 接入 `decoratePrompt` 与只读评审策略（至少注入只读/委派约束；可选工具白名单或只读沙箱）。
- [ ] **L0.3** Hub 拉起的本地 Agent 自动获得 `pigui-mcp`（或受限工具桥）配置，使其可回呼派发方/已有会话，而非依赖用户手工为每个 CLI 配置 MCP。
- [ ] **L0.4** 统一人工介入机制：新增会话/任务状态 `waiting_human`，支持 `ask_human` / `request_approval` 事件；piGui 弹卡片，用户答复后任务恢复。只有需要人工决策、权限审批、错误或超时才会打断，其余环节自动流转。
- [ ] **L0.5** 任务派生的所有本地/远端会话均能被 `list_sessions` 与 piGui 侧栏会话列表发现。
- [ ] **L0.6** 实现 FR8 第三方 Agent CLI 路径配置界面：`dlg_agent_cli` 支持 Pi/Codex/Antigravity/Hermes 路径配置、保存/清空/恢复自动探测，并持久化到 `agent-cli.json`。
- [ ] **L0.7** 启动本机 agent 时注入 `PIGUI_PI_CMD` / `PIGUI_CODEX_CMD` / `PIGUI_AGY_CMD` / `PIGUI_HERMES_CMD`，保存后提示重启本机服务；补 i18n 与 `uiauto` 回归测试，验证 `list_agents` 能检测到配置的 Codex/Antigravity CLI。

### 6.2 阶段一：本地 Pi ↔ Pi 通信与代码评审测试（L1）

目标：同一台机器上两个 Pi 会话完成“写 bug → 审查 → 修复 → 复审”，**两个会话都出现在 piGui 会话列表中**。

- [ ] **L1.1** 端到端测试剧本：会话 A（编写者 Pi）故意写入含已知 bug 的代码；会话 B（审查者 Pi，只读评审）指出缺陷并输出结构化 Findings；A 根据意见修复；B 复审通过。
- [ ] **L1.2** 会话 A、B 均为独立 Pi 会话，且都出现在 piGui 会话列表（`list_sessions` 可查到、侧栏可见、可分别打开订阅）。
- [ ] **L1.3** 会话 A 通过 `pigui-mcp` 调用 `dispatch_task` / `wait_turn` / `send_message` 完成派发、回收与复审。
- [ ] **L1.4** 仅人工参与环节被打断：需要人工确认或审批时进入 `waiting_human` 并由 piGui 展示；无人工事项时闭环自动完成。
- [ ] **L1.5** 固化为可重复执行的自动化/半自动化测试（真实 Pi 或受控测试 Pi），并纳入回归。

### 6.3 阶段二：本地不同 Agent 之间的通信测试（L2）

目标：本机 Pi / Codex / Antigravity 等不同 Agent 之间互相拉起与通信，采用与 L1 **相同的测试剧本**。

- [ ] **L2.1** 使用同一“写 bug → 审查 → 修复 → 复审”剧本，覆盖至少 Pi ↔ Codex、Pi ↔ Antigravity（并验证反向发起）。
- [ ] **L2.2** 各 Agent 派生会话均出现在 piGui 会话列表，显示正确 `agentKind` 徽章，并可实时围观/插话/停止。
- [ ] **L2.3** 各 Runner 的 review 只读策略生效（Codex `--sandbox read-only`；Antigravity 只读模式；Pi 按 L0.2 约束），并在真实 CLI 上验证。
- [ ] **L2.4** 被派发的本地 Agent 可回调派发方或继续多轮（`send_message` 复审），无需人工中转；无 MCP 能力的 Agent 由 Hub/提示桥接。
- [ ] **L2.5** 与 L1 共用测试断言与报告格式，测试通过后固化为 Runner/MCP 集成用例。

### 6.4 阶段三：不同机器之间的 Agent 通信测试（L3）

目标：不同机器上的 Agent（经 `hosts.json` 1 跳中继）使用与 L1/L2 **相同的测试剧本**完成评审闭环。

- [ ] **L3.1** 机器 A 上的 Agent 派发到机器 B 上的 Agent（Pi/Codex/Antigravity/Hermes），完成“写 bug → 审查 → 修复 → 复审”。
- [ ] **L3.2** 远端仓库一致性：远端具备同 commit checkout 或通过 `rt_ls` / `rt_read` 只读回源；不满足时快速失败 `REPO_NOT_AVAILABLE` / `COMMIT_MISMATCH`。
- [ ] **L3.3** 跨机会话出现在 piGui 会话列表并可实时围观、人工插话；会话标识使用 `hostId + agentKind + sessionId` 三元组。
- [ ] **L3.4** 使用真实跨机网络路径验证（不依赖 `127.0.0.1` 同机绕过）；回源 `rt_ls` / `rt_read` 优先经现有 1 跳中继代理，避免远端反向直连源主机。
- [ ] **L3.5** 与 L1/L2 共用测试剧本、断言和评审报告契约。

### 6.5 阶段四：扩展其他场景（L4）

- [ ] **L4.1** 并发多评审者（如本地 Codex + 远端 Antigravity/Hermes）评审意见汇总、去重与严重级别归并（P0/P1/P2/Nit）。
- [ ] **L4.2** 多轮辩论、追问、驳回与复审；超时、中断、失败重试与恢复。
- [ ] **L4.3** 扩展任务类型：测试用例生成与运行、规范/文档检查、重构迁移、PR 描述生成、只读调研等。
- [ ] **L4.4** 并行编辑冲突隔离：`worktree: true`、独立分支/工作树回收、或单写者锁。
- [ ] **L4.5** 审计日志、轮次/预算控制、权限策略、可观测性与错误处理。

### 6.6 群组阶段（L2 通过后启动）：会话角色、群组与自主沟通（Group）

> **L2 跑通后即开始群组设计与实现**；暂定**只能由 piGui 创建和管理群组**，Agent/MCP 只能接收群内任务或申请加入，不能自行建群（后续可评估放开）。跨机（L3）与扩展场景（L4）在群组之后继续推进，或作为并行增强。

- **会话引用**：群组成员由 `hostId`（机器标识）+ `agentKind`（Agent 标识）+ `sessionId`（会话 ID/规范化 sessionPath）唯一确定。
- **角色与职责**：成员可被赋予角色与职责说明（如 Coordinator / Writer / Reviewer / Fixer / Tester 等），角色模板可配置。
- **群组通信**：群组内提供统一事件流与消息路由（定向成员、按角色、广播），成员可自行沟通并共享必要上下文；群聊记录可回看。
- **调度与自治**：群级任务阶段状态机（编写→评审→修复→复审→完成）、发言权/轮次调度、防重复发言、防死循环与递归上限、群级预算。
- **人工门禁**：群级 `waiting_human` 状态与审批卡片；只有需要人工决策的节点才打断，其余流程自主推进。
- **并发与权限**：编辑型角色默认单写者或独立 `git worktree`；评审型只读；结果回收与合并策略明确。
- [ ] **G1.1** 数据模型：`SessionRef { hostId, agentKind, sessionId }`；`GroupRef { groupId, name, owner, policy, state }`；成员 `{ sessionRef, role, responsibilities, status }`。
- [ ] **G1.2** 角色体系：内置角色模板与职责提示词，支持成员角色分配与查看；角色与 Runner/工具权限（如 review 只读）关联。
- [ ] **G1.3** 仅 piGui 建群/管理：提供建群、邀请/移除会话、分配角色、设置职责、暂停/恢复/解散群组的 UI 与接口；其他入口默认禁止建群。
- [ ] **G1.4** GroupRoom：群内统一消息/事件广播、定向与按角色路由、成员间自主通信、消息与任务状态落盘。
- [ ] **G1.5** 群调度器：阶段状态机、轮次/发言权、任务分配、超时与终止条件、防死循环与预算控制。
- [ ] **G1.6** 人工门禁：群级 `waiting_human` 与人工介入卡片/恢复流程；仅必要时打断。
- [ ] **G1.7** 并发与隔离：编辑成员单写者或独立 worktree，评审成员只读，冲突回收策略。
- [ ] **G1.8** piGui 群组视图：成员列表（机器/Agent/会话/角色/职责/状态）、群消息流、任务进度、待人工事项与操作入口；Web 端后续跟进。
- [ ] **G1.9** 群组验收：piGui 创建群组并分配角色后，多会话按职责自主完成同一代码评审剧本，用户可全程围观并在必要时介入。

### 6.7 实施顺序与验收原则

1. **L1**：先跑通本地 Pi ↔ Pi 通信与代码评审（含会话列表可见、仅必要人工打断）；
2. **L2**：再跑通本地不同 Agent 之间通信（复用同一测试剧本）；
3. **G1**：**L2 跑通后即开始群组设计与实现**（会话角色、群组与自主沟通；仅 piGui 建群，会话标识为 `hostId + agentKind + sessionId`）；
4. **L3**：群组之后继续跑通不同机器之间 Agent 通信（复用同一测试剧本）；
5. **L4**：扩展其他评审/协作场景。

每一阶段必须满足：

- [ ] 可重复的自动化/半自动化测试，且现有 Node/uiauto 测试无回归；
- [ ] 参与协作的会话全部能在 piGui 会话列表中发现并可订阅查看；
- [ ] 只有需要人工决策/审批/异常时才打断，其余环节按流程自动流转；
- [ ] 测试剧本、评审报告契约与断言在各阶段保持一致，便于逐级扩展验证；
- [ ] 本地第三方 Agent CLI 路径可通过 piGui 界面配置并生效（FR8 / L0.6~L0.7），`list_agents` 能正确报告各 Runner 可用性。
