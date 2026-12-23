# 添加项目文件夹：本机 / 远程选择流程

## 1. 背景与目标

左侧竖栏最上面的「打开文件夹」按钮（`Ctrl+O`、侧栏右键「Open project folder…」）现在只会弹本机系统选文件夹框。
添加远端主机后，用户无法从界面直接选择/新建远程机器上的项目文件夹，只能靠已有会话或手动编辑配置。

目标：
- **没有配置远端主机**：保持现状——直接弹本机文件夹选择框；
- **已配置远端主机**：先弹一个右键菜单风格的弹出菜单，选「本机文件夹…」或某台远程主机；
- 选远程主机后进入「远程文件夹选择」对话框：浏览目录、上一层、新建文件夹、选择当前文件夹并开始会话。

## 2. 交互流程

### 2.1 入口
- 竖栏 `btn_folder`（📂）点击；
- `Ctrl+O`；
- 侧栏空白处右键 → `Open project folder…`（`fo`）。

### 2.2 第一级：位置菜单（仅当 `remote_hosts_count() > 0`）
复用现有 `dlg_menu` 右键菜单：

```
打开项目文件夹
────────────────
本机文件夹…
────────────────
gpu-box
linux-pi
```
- 标题：`Open project folder` / `打开项目文件夹`
- 第 1 项 `Local folder…`：执行原 `pick_folder_and_open()`（系统本机选文件夹框）
- 分隔线
- 每台已配置主机一项（按配置顺序）；点击后打开该主机的远程文件夹对话框
- 菜单贴着 `btn_folder` 右下方弹出（复用 `menu_show` 的边界翻转/键盘↑↓/Esc/点击外部关闭）
- 主机数量超过菜单上限时截断（`MAX_ROW_ACT` 提升到 32）

### 2.3 第二级：远程文件夹对话框 `dlg_remote_folder`
- 标题：`Choose a folder` / `选择文件夹`；第二行 `Remote host: <name>` / `远程主机：<name>`
- 当前路径：`lb_rf_path`（省略号，随目录切换刷新）
- 目录列表：`rf_list`（scroll_view，动态行 `rf_dir` 按钮，点击进入子目录；行高 38，最多显示后滚动；空时显示 `No subfolders`）
- 错误/状态：`lb_rf_status`
- 底部按钮：`Up / 上一层`（`btn_rf_up`，父目录为空时禁用）、`New folder / 新建文件夹`（`btn_rf_new`）、`Cancel / 取消`（`btn_rf_cancel`）、`Select folder / 选择此文件夹`（`btn_rf_ok`，主按钮）
- 键盘：Esc 关闭（只关闭远程文件夹框，不退出主窗口）
- 对话框打开时从远端主机的 home 目录开始（`list_dirs` path 为空）

### 2.4 新建文件夹
- 点击 `New folder` 复用 `dlg_input`：标题 `New folder`，输入框提示 `Folder name`，OK/取消；
- 名称为空 → toast `Folder name cannot be empty`，不关闭输入框；
- 调远端 `mkdir` 后：成功则进入新目录并刷新列表，状态显示 `New folder created: <path>`；失败保留当前列表并在状态行/toast 显示 `New folder failed: <error>`；
- 名称非法（带 `/` `\`、`.`/`..`、同名已存在）由 agent 拒绝并返回原因。

### 2.5 选择文件夹
- 点 `Select folder`：关闭对话框，记录/合并该远程项目到 catalog（`host_id` = 主机名），调用 `start_process_host(dir, host_id)` 启动远端 pi 并进入新会话，刷新侧栏；
- 与既有「打开本地项目」一致：正在跑的会话不打断，转后台；启动失败沿用现有错误提示/安装引导；
- 远程目录不会写入本机 `last_dir`（保留本机系统选文件夹框的初始目录）。

## 3. 远端 agent 协议扩展（加密通道内 JSON）

### `list_dirs`
请求：`{"type":"__agent","action":"list_dirs","path":"可选；空=home"}`
响应成功：
```json
{"type":"__agent_response","action":"list_dirs","ok":true,
 "path":"/home/u","parent":"/home","home":"/home/u",
 "dirs":[{"name":"proj","path":"/home/u/proj"}]}
```
- 只列目录（不列文件）；隐藏目录（`.` 开头）跳过；名称按不区分大小写排序；
- 不存在/不是目录/无权限 → `ok:false,error:"..."`；
- 默认根目录：`PIGUI_AGENT_HOME`（测试/部署可选）或 `os.homedir()`。

### `mkdir`
请求：`{"type":"__agent","action":"mkdir","path":"父目录","name":"新目录名"}`
响应成功：`{"ok":true,"path":"..."}`；非法/已存在/失败 → `ok:false,error:"..."`。

## 4. 组件与视觉

- 全部沿用当前深海军蓝主题：
  - 菜单 `dlg_menu` 现有样式（`#131B2C` 底、`menuitem` hover `#1D2A44`）；
  - 对话窗 `dialog default`（`#131B2C` 底、`#2A3952` 边框）；
  - 目录行按钮用 `plist`（`#20283C` 底、`#303E58` 边框，文字 `#C9D7E9`，hover `#28334A`）；
  - `btn_rf_ok` 用 `send`（`#5657ED` 白字），其余 `default`。
- 布局：对话框 680×520；标题 y=20；主机行 y=58；路径行 y=82；列表 y=112 至底部按钮上方；状态行在列表下方；按钮固定底部一排（`open_dialog_no_fit` + XML 绝对坐标，缩放由 `open_dialog_ex` 统一处理）。

## 5. 边界情况

- 未配置主机：完全不出现菜单，直接本机选择框（原行为）；
- 主机不可达/超时：显示错误 toast + 状态/错误提示，不打开空对话框、不影响主界面；
- 远端目录为空：列表显示 `No subfolders`，仍可用 `Select folder`（选择当前目录）或 `New folder`；
- 根目录：`parent` 为空 → `Up` 按钮禁用；
- 新建目录时输入法：沿用 `dlg_input` 的 `input_method_request` 聚焦，中文可输入；
- 对话框关闭/重开：释放目录缓存，重新从 home 开始；
- 远程 pi 启动使用现有跨机器会话流程与加密传输，不新增明文协议。

## 6. 验收

- 无远端主机：点📂/Ctrl+O 直接弹本机文件夹选择框；
- 有远端主机：点📂/Ctrl+O/右键菜单弹位置菜单（本机 + 各主机），点主机打开远程文件夹框；
- 可浏览子目录、上一级、新建文件夹、选择当前文件夹；
- 选择后侧栏出现对应远程项目并启动会话；
- 现有远程会话/切换/更新等测试保持通过。

## 7. 迭代修复（用户反馈截图 + 自动化覆盖）

- **远端目录没显示全**：`rf_list` 原只创建了 content，没接滚轮/滚动条；现改用对话框外置的 `bar_rf`（`scroll_bar_d`）并调用
  `sv_wire` / `sv_sync_bar`，同时把 `rf_list` 接上 `EVT_WHEEL_BEFORE_CHILDREN → on_scroll_view_wheel`；
  列表超过一屏时可滚轮/拖滑块，滚动后能点到最后一行的目录。
- **新建远端文件夹后侧栏没有新会话**：
  - `catalog_rescan` 之前只保留手动添加的本机项目，远端缓存刷新会把手动选的空远端项目删掉；
    现在本机/远端手动项目都保留（仅在主机仍存在时），且 `catalog_copy_project_into` 不再把远端缓存项目误标 `added`；
  - 远端 `get_state` 发现/新建会话文件时，调用限流的 `remote_catalog_refresh_soon()` 重新拉远端 `list_sessions`，
    缓存合并后侧栏出现 `fresh` 项目及新会话。
- **自动化 UI 测试**：新增 `tools/uiauto_remote_folder_test.py`（CI 三平台 `--port 8006`）：
  位置菜单（本机 + gpu-box）→ 远端 home 全部 12 目录 → `yoffset` 滚到底并进入 `zz_last` → `Up` →
  进入 `aa_projects` → 新建 `fresh`（自动进入并落盘）→ 选择文件夹 → 侧栏出现 `fresh` 项目和 `Remote new session` 会话；
  测试使用真实加密协议 agent + 假 pi，不连模型。

## 8. 文件夹选择画面改版（用户提供设计稿 `paste-20261223-124317-01.png`）

- 标题行：文件夹图标 + `Choose a folder`（20px 粗体），右上角 `×` 关闭按钮；
- 主机胶囊：`Remote host: <host>` 单独的圆角 chip（icon + 灰色前缀 + 靛蓝主机名），宽度按文案实测自适应；
- 路径条：外置圆角路径栏，左侧文件夹图标 + 面包屑 `/ home / livens`，右侧刷新按钮；
- 目录列表：
  - 每行 44px，左侧 Twemoji 文件夹图标，中间名称，行间 1px 分隔线；
  - 单击选中：整行靛蓝高亮 + 左侧 3px 强调条 + 右侧 `✓`（48px 圆角）；双击（或 600ms 内再次点击已选中行）进入目录；
  - 滚轮 / 外置滚动条 `bar_rf` 可查看超过一屏的全部目录；
- 底栏：`↑ Up`、`+ New folder` 左侧，`Cancel`、`Select folder`（主按钮）右侧；
  `Select folder` 选择当前选中的目录；未选中时选择当前所在目录。
- 视觉继续使用深海军蓝主题：路径栏 `#131C2E` + `#2A3952`，选中行 `#232E63` + 左条 `#7C8CFF`，
  文件夹图标蓝色 Twemoji，主机名 `#8FA0FF`。

## 9. 发送消息后仍显示 `(no sessions)` 修复（真实 pi 延迟落盘）

- 真实 pi 启动新会话时 `get_state` 会返回 `sessionFile` 路径，但会话文件要等第一条消息才真正写盘；
  之前只在 `get_state` 时刷新一次远端目录，扫不到文件，之后发消息也没有再刷新，所以项目一直是 `(no sessions)`。
- 修复：
  - 远端会话收到 `prompt` 回执、`agent_start`、`message_start`、`agent_settled`（及后台会话对应事件）时调用
    `remote_catalog_refresh_soon()`；
  - 限流窗口内的刷新请求不再丢弃：记 `s_rcat_soon_want` 待办，由 `remote_catalog_tick` 在 1.5s 窗口结束后补刷一次；
  - 远端 `list_sessions` 扫到新会话后合并缓存，保留手动远端项目并挂上新会话行。
- `tools/uiauto_remote_folder_test.py` 改用 `FAKEPI_AUTO_SESSION_ON_PROMPT=1` 模拟真实 pi：
  选择文件夹后先断言项目显示 `(no sessions)`，发送消息后等待侧栏自动出现新会话行。

## 10. 新远端文件夹未输入内容时无法折叠其他文件夹

- 原因：远端新会话的 `sessionFile` 路径在 `get_state` 里已返回，但文件要等第一条消息才落盘；
  `pump_timer` 里的 `catalog_ensure_session` 每 3 秒发现“侧栏里没有这个会话”就做一次全量 `catalog_rescan`。
  重扫/远端缓存合并会重建 catalog，把其他项目刚刚设置的 `collapsed` 重置为展开，表现为折叠没反应/很快弹回。
- 修复：
  - `catalog_ensure_session` 遇到“远端会话路径且 catalog 里还没有”时不再触发全量重扫（交给
    `remote_catalog_refresh_soon` 拉 `list_sessions` 后合并）；
  - `catalog_rescan` 重建 catalog 时保留所有项目的 `collapsed` 折叠状态（本机/远端），以及手动添加项的 `added`；
  - `tools/uiauto_remote_folder_test.py` 增加断言：选择新远端文件夹后（还未发消息），折叠本机项目、
    等待跨过 3 秒补扫周期仍保持折叠，再展开恢复。

## 11. 折叠状态集中记录并持久化

- 之前折叠状态只存在 `project_t.collapsed`（随 catalog 重建而丢），远端刷新/删除/停止/撤销等 `catalog_rescan`/`catalog_scan` 后全部项目会展开，重启也不保留。
- 现在按 `host + 目录` 单独记录折叠项目，写入应用数据目录 `sidebar-collapsed.json`（只存已折叠项），启动时加载；
  侧栏渲染/点击统一走 `project_is_collapsed` / `project_toggle_collapsed`，任何刷新和重启都保持折叠状态。
- 删除/停止/撤销后的重扫统一走 `catalog_rescan()`，不再直接 `catalog_scan()` 丢状态。
- `tools/uiauto_remote_folder_test.py` 断言折叠状态写入 `sidebar-collapsed.json` 且跨过刷新周期保持折叠。
