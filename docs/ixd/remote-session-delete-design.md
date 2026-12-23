# 远端会话删除 / 撤销删除

## 目标

侧栏右键的「Delete (move to trash)」、多选删除、项目内「删除全部会话」之前都只操作本机会话文件；
远端会话路径不在本机磁盘上，会被判为“文件已不存在”或删除失败。现在远端会话与本地保持同一套删除/确认/回收/撤销体验。

## 远端 agent 协议（加密通道内 JSON）

- `delete_session`：`{"type":"__agent","action":"delete_session","path":"<会话文件>"}`
  - 校验 path 必须位于 `sessionsRoot()` 内且是普通文件；
  - 默认把文件移到远端回收目录：`<agent home>/.pi/agent/trash/<YYYYMMDD-HHMMSS>/<项目目录名>/<文件名>`（重名自动 `~2`），
    返回 `{ok:true, path:"<回收路径>"}`；`PIGUI_AGENT_PURGE=1` 时直接 unlink 返回 `path:""`；
  - 不存在/越界/失败返回 `{ok:false,error:"..."}`。
- `undelete_session`：`{"action":"undelete_session","from":"<回收路径>","to":"<原会话路径>"}`
  - 校验 `from` 在回收目录内、`to` 在会话目录内且以 `.jsonl` 结尾；
  - 移回原路径（重名自动 `~2`），返回 `{ok:true, path:"<实际路径>"}`。

## 客户端行为

- `session_host_of_path(path)` 统一解析会话所属远端主机（运行中进程 → catalog），
  删除/停止/状态判断/多选清理都按 host 区分；
- 右键菜单对远端会话不再因本机 `path_exists=false` 禁用删除；多选 `sel_prune` 不再清除远端勾选；
- 删除确认框的“运行中/已打开”状态、项目删除全部/选中的会话收集都按 host 查 catalog/worker；
- `do_delete` 按 host 调用远端 `delete_session`（或本地 `sessions_delete_file`），先关闭对应 worker/前台会话，
  远端删除成功后同步剔除本地远端缓存并异步刷新 `list_sessions`，侧栏立即移除该行；
- 撤销栈记录 `from/to/host`，`undo_last_delete` 对远端调用 `undelete_session` 并异步刷新远端缓存；
- 删除失败（包括远端 agent 版本过旧不支持动作）显示 `Could not delete remote session: <原因>`。

## 测试

`tools/uiauto_remote_delete_test.py`（CI 三平台 `--port 8007`）：预置远端会话 → 触发删除 →
断言原文件消失且出现在远端回收目录、侧栏行消失 → 点击撤销 → 断言文件恢复、侧栏行重新出现。

## 路径安全 / 防注入

- 会话标题/名称只作为 JSONL 里的 `session_info.name` 文本（cJSON 转义，换行已清理），从不参与文件路径拼接；
  删除/撤销使用的是 catalog/agent 扫描到的会话文件真实路径，不通过 `rm`/shell 拼接命令。
- 远端 agent：
  - `delete_session` 要求 `.jsonl` 后缀、词法路径在 `sessionsRoot()` 内、`lstat` 是普通文件（拒绝 symlink）、
    `realpath` 也在 `sessionsRoot()` 真实路径内（防目录 symlink 逃逸到会话目录外）；
  - `undelete_session` 要求 `from` 是回收目录内真实 `.jsonl` 文件，`to` 在会话目录内且其最近已存在父目录的
    `realpath` 不逃逸会话目录；回收文件名用 `path.basename`，重名加 `~N`，不会带 `..`/分隔符；
  - 回收路径位于 `<home>/.pi/agent/trash/<时间戳>/<项目目录名>/<文件名>`，全部由 basename 拼出。
- 本地：`sessions_delete_file` / `sessions_undelete` / `sessions_rename_file` 增加归一化路径校验，
  仅允许严格位于 `sessions_root_dir()`（撤销时源在 `trash`）内部，拒绝 `..`/`.` 段。
- 远端文件夹浏览 `list_dirs` / `mkdir` 仍按设计允许访问用户选择的任意目录；`mkdir` 名称继续拒绝 `/`、`\`、NUL、`.`、`..`。
