# 异构多 Agent 代码评审 Skill 与规则模板

本模板供 Pi / Antigravity / Codex / Hermes 四方共用。任何一方作为「编写方」时按此协议
发起评审、回收结构化意见、多轮追问并复审；作为「评审方」时按统一契约输出结论。

---

## 1. 统一评审输出契约（评审方必须遵守）

评审 Agent 在回复末尾输出标准 Markdown 区块：

```markdown
## Review Verdict: APPROVE | REQUEST_CHANGES | COMMENT

### Summary
- 一句话总体评价

### Findings
1. **[P0|P1|P2|Nit]** `path/to/file.c:120-135` — 问题标题
   - **问题**：具体缺陷与触发条件
   - **建议**：明确修复思路或补丁示例
```

- **P0**：阻断级（崩溃、安全、数据损坏、逻辑错误）；**P1**：严重（明显 bug / 回归风险）；
  **P2**：一般（可维护性 / 边界）；**Nit**：风格 / 小建议。
- 无 P0/P1 且评审方认可 → `APPROVE`；存在需修改项 → `REQUEST_CHANGES`；仅讨论性意见 → `COMMENT`。
- 评审模式（`mode: "review"`）下**禁止修改工作区文件**，只输出结论。

## 2. 变更打包（编写方）

发起评审前，编写方准备：

- 目标描述（本次改动的目的与验收点）；
- 改动清单：`git diff --stat` + `git diff`（未提交）或 `git show <commit>`（已提交）；
- 涉及的关键文件路径；
- 若改动跨越多个远端主机评审者，需保证评审者可访问**相同 commit 的仓库**：
  - 远端已有同 commit checkout，或
  - 通过 Hub 签发的只读回源接口 `rt_ls` / `rt_read` 访问源主机仓库（`workspaceId`）。

## 3. 并发派发（编写方）

1. `list_agents({ includeRemote: true })` 发现可用主机与 Runner（`runners[].available`）。
2. 对每个选定评审者并发调用：
   ```json
   {
     "agentKind": "codex",
     "hostId": "remote-b",
     "cwd": "<仓库根>",
     "prompt": "<评审指令：目标描述 + 改动清单 + 输出契约>",
     "mode": "review"
   }
   ```
   `dispatch_task` 立即返回 `{ sessionPath, startSeq, workspace }`；`hostId` 省略表示本机。
3. 用 `wait_turn({ sessionPath, timeoutMs })` 回收每方结论（`status: done` 时取 `replyText`）。
4. 按严重级别（P0/P1/P2/Nit）归并去重多方 Findings。

## 4. 多轮追问 / 辩论（编写方）

- 对某条 Finding 有疑问：`send_message({ sessionPath: reviewerA, message: "关于 <Finding>：<理由>，请确认是否成立" })`，再 `wait_turn` 取回复。
- 可在原评审会话中直接补充人工插话（`piGui` 界面或 `send_message`），评审方会看到并纳入结论。

## 5. 修复与复审闭环（编写方）

1. 修复确认有效的问题并跑测试。
2. 将新的 diff（或关键文件）通过 `send_message` 发回**原评审会话**要求复审。
3. 重复「回收 → 追问 → 修复」直至评审方给出 `APPROVE` 或无 P0/P1 问题。

## 6. 快速模板（可粘贴到 prompt）

```text
你是异构代码评审节点，本轮为只读评审（mode=review）。
目标：<目标描述>
改动清单：
<git diff 或文件列表>
如为远端回源：只读文件位于源主机，必须通过 rt_ls / rt_read（workspaceId=<...>）访问，不得凭 diff 臆测。
请按以下格式输出：
## Review Verdict: APPROVE | REQUEST_CHANGES | COMMENT
### Summary
- 一句话总体评价
### Findings
1. **[P0|P1|P2|Nit]** `path:line` — 标题
   - **问题**：...
   - **建议**：...
```
