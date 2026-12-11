# piGui 交互设计包 — 「删除 / 停止会话 / 多选 / 撤销」

对应版本：v0.0.5 之后的一次**交互重做**（尚未改 C 代码）。
范围只有一件事：侧栏会话列表上的 **删除 / 停止 / 多选 / 撤销**。
不动的：打开文件夹、发消息、模型/思考档、流式渲染（见 `docs/ixd/` 之外的现有实现）。

## 怎么验
1. **打开可点原型**（先做这一步）：
   ```
   start docs/ixd/phase7-prototype-desktop.html
   ```
   直接双击也行（纯本地文件，无依赖）。四个浮层可以单独摆出来截图：
   ```
   docs/ixd/phase7-prototype-desktop.html?demo=menu      右键菜单 M01
   docs/ixd/phase7-prototype-desktop.html?demo=dialog    批量确认框 M02
   docs/ixd/phase7-prototype-desktop.html?demo=undo      撤销条 F02
   ```
   右上角四个「演示开关」能造出边界态：把一个设为运行中 / 把一个设为文件已不存在 / 全部未打开 / 重置。
2. **读文档**（顺序即设计顺序）：

| 阶段 | 文件 | 一句话 |
|---|---|---|
| 1 | `phase1-context.md` | 现有删除的三个问题（假"还在跑"、确认太重、没有独立的停止） |
| 2 | `phase2-architecture.md` | 任务流 / 界面清单 / 命名 / 叠层规则 |
| 3 | `phase3-userflows.md` | 5 条主流程 + 7 条异常，含"撤销只覆盖最近一批"这类语义决定 |
| 4 | `phase4-page-specs/page-S01.md` | 侧栏会话行（三态点、悬停复选框、键盘） |
| 4 | `phase4-page-specs/page-M01.md` | 右键菜单（分节、快捷键提示、危险项） |
| 4 | `phase4-page-specs/page-M02.md` | 批量确认框（取消 / 只停止 / 挪到回收） |
| 4 | `phase4-page-specs/page-F01.md` | 选择条（计数、禁用条件、计数必须精确） |
| 4 | `phase4-page-specs/page-F02.md` | 撤销条（10s、暂停规则、覆盖范围、过期处理） |
| 5 | `phase5-components.md` | 令牌与组件库（状态点/复选框/危险按钮/焦点行/撤销条） |
| 6 | `phase6-visual.md` | 全部取值 + 对应到 `styles/default.xml` 哪条样式 |
| 7 | `phase7-prototype-desktop.html` | **可点原型**（1280×800 桌面） |
| 8 | `phase8-ux-check.md` | 按 P1–P7 自检 + 对应用户投诉的验收点 |
| 9 | `phase9-implementation-map.md` | 每条决定 → `src/app.c` 里哪个函数、要加哪些 i18n 词条 |

## 三条最关键的结论（评审就看这三条）
1. **可逆的动作不弹确认**：单条删除 → 直接进回收 + 撤销条。确认框只留给"真在跑"和"≥2 个"。
2. **状态词必须精确**：`运行中`（这一轮真在跑）/ `已打开`（进程在、闲着）/ `未打开`（没进程）。
   现在代码把"进程存在"当"还在跑"，所以你只是点开过会话就被警告——这是本包要修的第一件事。
3. **停止是独立动作**：菜单里「停止 pi」/ 选择条里「停止」/ 确认框里「只停止」，都不删会话。
