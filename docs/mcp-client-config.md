# piGui MCP 接入配置示例（Pi / Antigravity / Codex / Hermes）

`tools/pigui-mcp.js` 是零依赖单文件 MCP stdio 服务，任何支持 MCP 的客户端只需配置它一次，
即可通过本机 Hub（1 跳中继）触达 `hosts.json` 中的全部远端主机。

**连接自动发现**：不传 `--port` / `--token` 时，MCP 自动读取 piGui 写入的
`local-service.json`（各自平台的用户数据目录）：

- Windows: `%LOCALAPPDATA%\piGui\local-service.json`
- macOS: `~/Library/Application Support/piGui/local-service.json`
- Linux: `~/.local/share/piGui/local-service.json`

内容形如 `{ "port": 8765, "token": "..." }`（在 piGui 远程主机管理里启动本机服务后生成）。
也可用环境变量或命令行覆盖：`PIGUI_LOCAL_HUB_PORT` / `PIGUI_LOCAL_HUB_TOKEN`、`--port` / `--token`。

> 前提：piGui 桌面端已启动本机服务（Hub）。若无法连接，工具会返回明确错误：
> `cannot reach piGui Hub (127.0.0.1:<port>): ... — make sure piGui is running and the local service is started`。

---

## 1. Pi（Pi CLI / piGui）

在 Pi 的 MCP 配置中登记（视具体客户端字段命名，核心是 command + args）：

```json
{
  "mcpServers": {
    "pigui": {
      "command": "node",
      "args": ["D:/Work/piGui/tools/pigui-mcp.js"]
    }
  }
}
```

## 2. Codex CLI

在 `~/.codex/config.toml`（或项目 `.codex/config.toml`）中：

```toml
# 避免 MCP 启动宽限期导致的长等待
mcp_optional_startup_grace_ms = 0

[mcp_servers.pigui]
command = "node"
args = ["D:/Work/piGui/tools/pigui-mcp.js"]
```

> 避坑：`mcp_optional_startup_grace_ms = 0` 可避免 Codex 在启动可选 MCP 时的额外等待。

## 3. Antigravity

在其 MCP / 工具配置中登记同一 stdio 命令：

```json
{
  "mcpServers": {
    "pigui": {
      "command": "node",
      "args": ["D:/Work/piGui/tools/pigui-mcp.js"]
    }
  }
}
```

## 4. Hermes（ACP / MCP 客户端）

```yaml
mcp:
  servers:
    pigui:
      command: node
      args:
        - D:/Work/piGui/tools/pigui-mcp.js
```

---

## 暴露的 8 个工具

| 工具 | 说明 |
| --- | --- |
| `list_agents` | 发现本机 + 远端主机、可用 Runner（pi/codex/antigravity/hermes）与活跃会话 |
| `dispatch_task` | 异步派发任务（`mode: "review"|"edit"`），返回 `sessionPath` / `startSeq` / `workspace` |
| `wait_turn` | 等待指定会话本轮结束，返回 `replyText` 与 `toolSummary` |
| `send_message` | 在已有会话多轮追问 / 反驳 / 要求复审（`prompt`/`steer`/`follow_up`） |
| `read_session` | 拉取会话进度与增量事件 |
| `interrupt_session` | 中断跑偏或不需要的任务 |
| `rt_ls` | 列出只读回源工作区文件（`workspaceId`） |
| `rt_read` | 按行范围只读回源读取文件内容（越界/敏感文件需源主机用户授权 `approvalId`） |

## 安全与护栏要点

- `depth` 递归深度守卫：默认上限 `1`（`PIGUI_MAX_DISPATCH_DEPTH` 可调）；超过阈值 `dispatch_task`/`send_message` 报错，Hub 亦以 `DEPTH_EXCEEDED` 拒绝。
- `mode: "review"` 只读保护：Codex 走 `--sandbox read-only`；Antigravity 使用 `--mode plan --sandbox` 并注入 `PIGUI_REVIEW_READONLY=1`；Hermes ACP 对写/执行类权限请求（`session/request_permission`）返回 `reject_once`；Pi 仍以 prompt 约束为主。
- 远端 `mode: "review"` 派发需要相同 commit 仓库（本地同 commit checkout 或 `rt` 回源），否则快速失败（`COMMIT_MISMATCH` / `REPO_NOT_AVAILABLE`）。
- `rt_ls` / `rt_read` 仅限绑定工作区只读访问，路径逃逸 / symlink / `.git` 一律拒绝；工作区外或敏感文件访问必须由源主机用户显式授权（`NEED_USER_APPROVAL` → `approvalId` 单次有效）。
