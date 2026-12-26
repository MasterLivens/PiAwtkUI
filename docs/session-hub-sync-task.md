# 会话 Hub 与 WebSocket 多端同步任务

分支：`feature/session-hub-sync`

## 目标

手机端（后续 App，先用 WASM 客户端模拟）和桌面端打开同一个会话时，看到同一份实时信息流：
桌面发给 agent 的消息、agent 的流式回复、工具调用等事件，另一端都能实时看到。各端保持自己的
本地渲染和滚动位置，不做任何视口/像素同步。

## 已确认的决策

1. **桌面本机会话也走 Hub**（方案 A）：桌面 piGui 启动时拉起本地 `pigui-agent.js`，本地前端
   作为客户端连接本机 Hub，走和远端一致的订阅/输入路径。
2. **传输统一改为标准 WebSocket**，不再使用原始 TCP 作为主通道；桌面、WASM/手机共用同一套协议。
3. **局域网也必须加密**：WebSocket 之上保留现有的 token HMAC 握手 + AES-256-GCM 加密帧。
   后续公网可以在外层再加 `wss://`，但应用层加密不取消。
4. **输入采用简单版**：任意一端都可以发 prompt / steer / followUp / interrupt / 切换 / fork 等
   命令，由 Hub 串行写入同一个 pi 进程；互斥操作由 Hub 排队，操作完成后另一端通过事件流刷新
   自己的界面。各端不再各自持有一个 pi 进程。
5. **先完成核心**：已有会话的打开、订阅、实时事件同步、输入广播、断线补发。新建会话、Fork UI、
   删除/撤销删除、附件二进制传输、question 卡片完整交互等放到核心通过之后。

## 非目标（核心阶段不做）

- 新建会话的临时 session key 到真实 `sessionPath` 的重绑定。
- 移动端原生 App 和最终 UI。
- WASM 客户端构建（核心协议通过后做，见下面“WASM 模拟手机端”一节）。
- 视口/滚动位置同步。
- 把旧原始 TCP 协议保留为兼容通道（本分支直接切换）。

## 架构

```text
桌面 piGui ─┐
WASM/手机  ─┼─ WebSocket(加密) ── Session Hub ── 唯一 pi 进程 ── session 文件
其它客户端 ─┘
```

- **Session Hub**：运行在桌面本机或远端机器上的 `pigui-agent.js`。
  - 以规范化后的 `sessionPath` 为 key，一个会话只 spawn 一个 `pi --mode rpc` 进程。
  - 客户端订阅后，Hub 把 pi stdout 事件广播给所有订阅者。
  - 所有客户端输入统一经 Hub 写入唯一的 pi stdin，Hub 负责串行化。
  - 客户端断开不杀 pi；最后一个订阅者断开后保留一段时间（空闲超时再回收）。
- **客户端**：桌面 piGui / 未来手机 App / WASM。
  - 打开会话 = 订阅 Hub 上的同一个 session。
  - 本地维护 transcript，收到事件就增量更新；滚动、宽度、折叠状态全部本地决定。
  - 发输入 = 把 pi RPC 命令包成 Hub `input` 消息发给 Hub。

## 传输层：标准 WebSocket + 应用层加密

### 1. WebSocket

- 使用标准 RFC6455：
  - 客户端到服务端必须 mask，服务端到客户端不 mask；
  - 支持 text / binary / ping / pong / close；
  - 支持分片和 16/64 位长度。
- Node agent 保持单文件分发，不引入 npm 依赖：在 agent 内实现最小 WebSocket 服务端
  （HTTP Upgrade 握手 + 帧解析/封装）。
- C 客户端在 `src/remote.c` 内实现最小 WebSocket 客户端（HTTP Upgrade + 帧解析/封装 + ping/pong）。
  需要 SHA-1 + Base64 计算 `Sec-WebSocket-Accept`（项目里已有 Base64，SHA-1 用内置小实现或
  AWTK 提供的 crypto 接口）。

### 2. 加密握手与加密帧

WebSocket 建连后，继续复用现有 `PIGUI2` 安全层，保证局域网也加密：

1. 握手阶段用 WebSocket **text** 消息：
   - C -> S：`PIGUI2 <32位hex client_nonce>`
   - S -> C：`PIGUI2-OK <32位hex server_nonce> <64位hex proof>`
   - C -> S：`PIGUI2-AUTH <64位hex proof>`
   - 失败：`PIGUI2-ERR <reason>`
2. 握手完成后，所有业务 JSONL 使用 AES-256-GCM 加密：
   - 每条 WebSocket **binary** 消息里放一个现有格式的加密帧：
     `4字节大端密文长度 + 密文 + 16字节 tag`，AAD 为长度头，nonce 由方向 + 递增 seq 生成；
   - 加解密 key 派生方式与现有 `remote.c` / `pigui-agent.js` 完全一致。
3. 明文 JSON 消息在握手完成前/后都不会以未加密形式出现在连接上（握手行除外）。

服务端仍校验 token；token 不通过网络传输。

## Hub 协议

### 连接与旧 action

以下短连接请求继续保留，只是传输换成 WebSocket + 上述安全层：

- `ping`
- `list_sessions`
- `list_dirs`
- `mkdir`
- `delete_session`
- `undelete_session`

响应仍是 `{"type":"__agent_response","action":...,"ok":...}`。

### 订阅会话

客户端发送：

```json
{"type":"__agent","action":"subscribe","cwd":"/path/to/project",
 "sessionPath":"/path/to/session.jsonl","fromSeq":0,"clientId":"desktop-xxx"}
```

Hub 响应（之后连接进入该 session 的事件流）：

```json
{"type":"__hub","op":"hello","seq":120,"fromSeq":0,"clientId":"desktop-xxx",
 "needResync":false,"controller":null}
```

- `seq` 是 Hub 当前已经广播到的最新事件序号。
- 如果客户端带的 `fromSeq` 仍可在环形缓冲中补齐，Hub 先重放 `fromSeq+1..seq`，再续 live。
- 如果环形缓冲已覆盖不到（缺口过大或从未订阅），`needResync=true`，客户端自行通过 Hub 发
  `get_entries` / `get_messages` 重新拉取历史；Hub 不维护全量 transcript 快照。

### 事件广播

Hub 给 pi 的 stdout 事件包装序号后广播：

```json
{"type":"__hub","op":"event","seq":121,"event":{...原始 pi RPC 事件...}}
```

只对**广播型事件**分配并递增 `seq`，环形缓冲保存最近事件（默认至少 2000 条或按总大小限制）。

### 请求/响应

客户端发 pi RPC 命令统一包成：

```json
{"type":"__hub","op":"input","clientId":"desktop-xxx",
 "payload":{"type":"prompt","id":"prompt-1","message":"..."}}
```

Hub：

1. 按连接顺序串行写入唯一 pi 子进程的 stdin；
2. 记录 `payload.id` 属于哪个客户端；
3. pi 返回的 `type:"response"` 事件按 id 只发给发起请求的客户端：

```json
{"type":"__hub","op":"reply","requestId":"prompt-1","payload":{...pi response 事件...}}
```

4. 非 response 事件（`message_start` / `message_update` / `tool_execution_*` / `agent_start` 等）
   广播给所有订阅者。

这样某端发 `get_entries` / `get_messages` 时，大响应不会重复发给所有端。

### 用户输入广播与去重

为保证“桌面发给 agent 的消息，手机端也能看到”：

1. Hub 收到 `payload.type` 为 `prompt` / `steer` / `follow_up` 的输入时，先广播一条用户消息事件
   （内容取 `payload.message`，编码成 pi `message_start` 兼容格式）：

   ```json
   {"type":"__hub","op":"event","seq":130,
    "event":{"type":"message_start","message":{"role":"user",
             "content":[{"type":"text","text":"..."}]}}}
   ```

2. 将该输入加入 Hub 的待确认输入队列，再写入 pi stdin。
3. 之后 pi 真正开始该消息时也会发 `message_start(role=user)`：
   - 如果待确认队列非空，Hub 消费队首并**抑制**这条原始 `message_start`，避免客户端出现两条用户消息；
   - 队列为空（非 Hub 输入产生的用户消息）则照常广播。
4. `message_end(role=user)` 等后续事件正常转发，客户端按现有逻辑处理（不会新增气泡）。

客户端不在本地抢先渲染“刚发送的消息”，统一以 Hub 广播的 `message_start(user)` 为准，保证
所有端看到的内容和顺序一致。

### 会话生命周期

- Hub 按 `sessionPath` 复用已存在的 pi 进程；没有则 spawn。
- 客户端断开只移除订阅者，不杀 pi。
- 所有订阅者断开后保留进程，空闲超时（例如 5 分钟）再回收。
- pi 退出时向所有订阅者广播合成事件 `{"type":"__process_exit","exitCode":n}`，并从 Hub 注册表移除。

## 桌面端接入

### 本地 Hub 自动启动

- 桌面 piGui 启动时（`app_open` 初始化阶段）检查/启动本机 `pigui-agent.js`：
  - 使用 `pi_find_node_bin()` 找 Node，脚本路径为资源目录下的
    `assets/default/raw/agent/pigui-agent.js`；
  - 端口/token 复用 `local-service.json`；没有 token 时生成并保存；
  - 监听 `0.0.0.0`（便于手机从局域网连接），带 token + 加密；
  - 若已有同端口 token 的 agent 在线则复用，不重复启动；
  - 记录为进程内隐藏的本机 Hub 配置，不新增可见的远端主机条目。
- 桌面关闭时按现有本地服务退出逻辑处理（保留/停止服务沿用现状）。

### 本地会话的路由

- 本机会话在 UI/模型里仍然 `host_id == NULL`（保持会话列表、项目分组、标题、删除等逻辑不变）。
- `worker_launch()` 在本机会话时不再直接 `pi_start()`，而是连接本机 Hub 的 `subscribe`：
  - cwd / sessionPath 照传；
  - 之后的 pi 命令读写仍走 `pi_t`，由 `remote.c` 包装成 Hub `input` 并解包 `event` / `reply`。
- 远端主机会话同样走 WebSocket Hub；旧的原始 TCP 连接代码替换掉。

### `remote.c` / `pi.c` 适配

- `remote.c` 内部传输从原始 socket 帧改为 WebSocket 客户端 + 现有 AES-GCM 安全层。
- 对上层保持 `remote_conn_read()` / `remote_conn_write_line()` 接口：
  - 写：把传入的 pi RPC JSON 行包装成 `{"type":"__hub","op":"input",...,"payload":...}`；
  - 读：解析 `__hub` 消息，把 `event` / `reply` 里的 `payload` 还原成 JSON 行交给 `pi.c`；
  - `hello` / 重放 / `needResync` 在 `remote.c` 内部处理，必要时通知上层重新拉取历史。
- `pi_start_remote()` / `pi_start()` 本地 Hub 分支创建 reader 线程的逻辑保持复用。

### 跨端操作

- 任意一端都可以发 `prompt` / `interrupt` / 切换会话 / fork 等命令；Hub 串行写入，避免并发写 stdin。
- 切换/fork 等互斥操作完成后，其他端依靠事件流或重新拉取 `get_state` / `get_entries` 刷新界面。
- 核心阶段先保证命令能透传、串行化、响应回到发起方；需要额外刷新触发的细节在实现时按
  现有 `on_record` 事件补充。

## WASM 模拟手机端（核心通过后）

目标是在写原生手机 App 之前，把 AWTK 版 piGui 编译成 WebAssembly 放进浏览器，作为“远端手机客户端”
替身，和桌面端一起连同一个 Hub，验证多端信息流同步。

### 定位

- WASM 版是**纯客户端**：不启动 pi、不 fork/exec 本地进程、不扫本机会话、不做 mDNS、不做 updater/installer。
- **WASM 端不需要、也不应该拉取/依赖本机的 pi 或 Node**：
  - 不调用 `pi_find_node_bin()` / `pi_build_argv()` / `pi_start()` / `installer_pi_start()`；
  - 不把 `pi`、`pi-launcher.js`、`pigui-agent.js` 或 Node 运行时打进 wasm；
  - 所有 pi 子进程只运行在 Hub 所在机器（桌面或远端主机）上；
  - WASM 只通过 WebSocket 连接 Hub，历史、状态、输入全部走 Hub 协议；Hub 地址和 token 由用户输入/URL 参数配置。
- 只保留：AWTK 界面渲染（`model.c`、`chat.c`、`app.c` 的聊天/输入部分）+ WebSocket 客户端。
- 连接桌面或远端机器的 Session Hub，用和桌面/未来手机 App 相同的订阅、事件、输入协议。
- 浏览器里可以开多个标签页（或不同窗口宽度）模拟多台手机端，和桌面端联调。

### 编译与裁剪

- 增加 WASM/Emscripten 构建目标和 `PIGUI_WEB_CLIENT` 编译开关：
  - 用 Emscripten 编一份精简 AWTK（SDL2/WebGL 后端；当前 `NANOVG_PLUS + GL3` 需按 WebGL/
    GLES 或软件渲染适配，字体 FreeType 一并编进 wasm）；
  - 资源（`res/assets`、字体、i18n）打包进 Emscripten 虚拟文件系统或作为静态文件预加载；
  - `remote.c` 在 WASM 下使用 Emscripten WebSocket API（`emscripten_websocket_*`），不编 socket/mDNS；
  - 裁掉本地进程启动（`pi_start` / `pi_launch` / `installer` 的本地 pi 路径）、本地会话扫描、updater、installer、原生文件选择器、系统进程/字体探测等桌面专用代码；
  - WASM 构建产物中不得出现本地 pi/Node 查找或拉起逻辑，也不打包 pi 相关脚本；
  - 加密仍遵循同一套协议：握手 + AES-GCM 帧，或后续外层 `wss://`，与桌面/App 保持一致。
- WASM 客户端入口支持指定 Hub 地址/token（URL 参数或简单配置页/表单），连接后订阅已有会话。

### 静态文件托管

- 由 Hub（agent 或桌面本地服务）提供静态文件入口：`index.html` + `pigui.js` + `pigui.wasm` +
  `.data`/`res/assets`；
- 局域网内浏览器直接访问 Hub 地址即可打开模拟手机端。

### WASM 验收

- [ ] 能在浏览器打开 WASM 版 piGui 并连接 Hub；
- [ ] 桌面 piGui 和浏览器标签页同时订阅同一会话，桌面发消息两端都能看到用户消息与后续流式事件；
- [ ] 浏览器开两个标签页可模拟两个手机端，均能发送输入并被 Hub 串行处理；
- [ ] 各端滚动、宽度、折叠互不影响；
- [ ] WASM 构建不包含本地 pi 启动、本地 pi/Node 查找、fork、mDNS、updater、installer 等桌面功能，也不打包 pi/agent 脚本。

## 涉及文件

- `res/assets/default/raw/agent/pigui-agent.js`：WebSocket 服务端、加密握手迁移、Hub 注册表、
  订阅/事件/输入/响应路由、用户消息广播与去重、生命周期。
- `src/remote.c` / `src/remote.h`：WebSocket 客户端、加密握手、Hub 消息封装/解包、本机 Hub 连接。
- `src/pi.c`：远程/本地 Hub 路径对接；若接口保持不变则改动很小。
- `src/app.c`：本机 Hub 启动与隐藏配置、`worker_launch()` 本地会话走 Hub、跨端刷新补充。
- `src/pi_launch.c` / `src/pi_launch.h`：如需复用 Node 查找或补 SHA-1/Base64 辅助。
- `tools/`：Node 侧集成测试脚本、假 pi 适配。
- `tests/`：WebSocket 帧/握手/C 客户端解析相关单元测试（按实现需要补充）。
- `tools/pigui-agent.js`：仍作为转发到正式脚本的入口，无需改逻辑。
- WASM 阶段新增：Emscripten 构建脚本/工具链、`PIGUI_WEB_CLIENT` 条件编译、Web 入口页面与静态文件托管、
  WASM WebSocket 适配（`remote.c` 的 Emscripten 分支）。

## 实施顺序

1. **Node Hub + WebSocket 服务端**
   - 实现最小 RFC6455 服务端；
   - 迁移安全握手和加密帧到 WS；
   - 加 Hub 注册表、订阅、seq 环形缓冲、输入写入、响应路由、用户消息合成/去重；
   - 写 Node 集成测试（可复用 `tools/fakepi.js`）验证两端订阅同步。
2. **C 客户端 WebSocket + 安全层**
   - `remote.c` 实现 WS 客户端（Upgrade、帧编解码、ping/pong）；
   - 复用现有 `PIGUI2` 握手/AES-GCM；
   - 实现 Hub 消息封装/解包；加 C 侧单元/集成验证。
3. **桌面本机 Hub 接入**
   - `app.c` 启动本地 agent 并缓存隐藏配置；
   - 本地 `worker_launch()` 走本地 Hub；远端主机走同一 WebSocket 路径；
   - 调整现有远端相关测试/脚本。
4. **联调验收**
   - 用命令行或 Node 测试客户端模拟“桌面 + 手机”两个订阅者；
   - 验证桌面发 prompt，另一订阅者实时收到 user 消息和后续 assistant 流；
   - 验证断线带 `fromSeq` 重连补发、缺口重拉历史。
5. **WASM 模拟手机端（核心通过后）**
   - 增加 `PIGUI_WEB_CLIENT` 条件编译和 Emscripten 构建目标，裁剪本地功能；
   - 用 Emscripten WebSocket 连接 Hub，复用聊天渲染和输入界面；
   - 由 Hub 托管静态页面，用桌面 + 浏览器多标签页做多端联调。

## 验收标准

- [ ] agent 不再接受/监听原始 TCP 明文协议；仅接受 WebSocket + 加密握手。
- [ ] 同一 session 两个客户端订阅时，只有一个 pi 进程；两个客户端看到相同的用户消息和事件顺序。
- [ ] 客户端 A 发 prompt，客户端 B 立即看到用户消息，并继续看到 assistant 流式回复和工具事件。
- [ ] 客户端 B 断开后重连带 `fromSeq`，能补齐断线期间事件；缺口时能通过重拉历史恢复。
- [ ] 桌面本机会话经本地 Hub 运行，行为与原有本地会话一致（历史加载、流式输出、停止、状态更新）。
- [ ] 局域网连接也经过 token 握手 + AES-256-GCM 加密。
- [ ] 现有无 GUI 单元测试与新增测试通过；远端相关 UI 测试按新协议更新并通过。

---

# 交接细节（给下一个会话）

本节是实现时可直接照做的现状调查和协议细节，避免重新摸索。

## 现有代码事实

### `res/assets/default/raw/agent/pigui-agent.js`

- 当前是单文件 Node 脚本，命令行参数：`--port <port>`、`--token <token>`、`--bind <addr>`、`--no-mdns`；
  环境变量：`PIGUI_AGENT_PORT`、`PIGUI_AGENT_BIND`、`PIGUI_AGENT_TOKEN`、`PIGUI_AGENT_LOG`、
  `PIGUI_AGENT_HOME`、`PIGUI_AGENT_SESSION_DIR`、`PIGUI_AGENT_TRASH_DIR`、`PIGUI_PI_CMD`、
  `PIGUI_MDNS_PORT`、`PIGUI_AGENT_ADVERTISE_HOST`。
- `tools/pigui-agent.js` 只是 `require("../res/assets/default/raw/agent/pigui-agent.js")`。
  **不要**直接加 `if (require.main === module) { main(); }` 来门控启动，否则通过 `tools/pigui-agent.js`
  启动时不会运行；要拆测试导出的话先处理这个入口（例如判断 `process.argv[1]` 是否指向两个入口之一）。
- 当前使用 `net.createServer`（原始 TCP），不是 WebSocket。
- `createSecureConn(socket)` 实现：
  - 握手是明文行，以 `\n` 结尾：
    - 客户端发 `PIGUI2 <32 hex cnonce>\n`
    - 服务端回 `PIGUI2-OK <32 hex snonce> <64 hex proof>\n`
    - 客户端发 `PIGUI2-AUTH <64 hex proof>\n`
    - 失败回 `PIGUI2-ERR <reason>\n`
  - `master = HMAC_SHA256(key="piGui-agent-v2", msg=token)`（Node: `createHmac("sha256", "piGui-agent-v2").update(token)`）
  - proof：`HMAC_SHA256(master, label + "|" + cnonceHex + "|" + snonceHex)` 输出小写 hex；
    server 用 label `piGui-v2-server`，client 用 `piGui-v2-client`。
  - 会话 key：server 发送 key label `piGui-v2-s`、接收 key label `piGui-v2-c`；
    client 反之（发送 `piGui-v2-c`，接收 `piGui-v2-s`）。
  - 加密帧：`4 字节大端 clen` + `密文` + `16 字节 GCM tag`，其中 `clen = 明文长度 + 16`，
    AAD 是 4 字节长度头；nonce = `4 字节 0 || 8 字节大端 seq`；发送/接收 seq 各自从 0 递增。
  - 明文上限 `SECURE_MAX_FRAME - 16`（`SECURE_MAX_FRAME = 16*1024*1024`）。
  - `sendPlain` 接收 Buffer，`sendJson` 自动 `JSON.stringify(obj) + "\n"`；`processBuffer` 按行拆分握手，
    `processRaw` 按密文帧拆分；`onData` 回调收到的是解密后的明文 Buffer（可能是一整块含多行/半行）。
- 现有服务端动作（`server = net.createServer` 内 `processLines`）：
  - `ping`：返回 `{type:"__agent_response",action:"ping",ok:true,version:1,os,hostname,user,session_root}`
  - `list_sessions`：扫描 `sessionsRoot()`，返回 `{ok:true,session_root,projects}`，每个 session 有
    `path/id/cwd/title/mtime_ms`；项目有 `dir/name/mtime_ms/sessions`。
  - `list_dirs` / `mkdir` / `delete_session` / `undelete_session`：实现已存在，走 `remote_request_obj`，
    保持现有 JSON 字段不变。
  - `open`：`handleOpen(conn, req, leftover)`，每个连接 spawn 一个 `pi --mode rpc`（或 `PIGUI_PI_CMD`），
    回 `{type:"__agent_response",action:"open",ok:true,cwd,sessionPath}`，之后把整条连接的明文流直接
    写进 `child.stdin`、把 `child.stdout` 原样写回 `conn.send(chunk)`；`conn.onClose = closeAll` 会杀掉子进程。
    **核心改造要把这里替换成 Hub attach-or-spawn，不能保留“断线杀子进程”。**
- 现有 mDNS：`startMdns()` 纯 UDP 广播 `_pigui-agent._tcp.local`，与 TCP/WS 传输无关，核心不动；
  手机/WASM 通过配置地址连接，不依赖 mDNS。
- `buildPiSpawnArgs(cwd, sessionPath)` 已处理 `PIGUI_PI_CMD`、`~/.pi/agent/bin/pi-launcher.js`、
  以及 Windows `pi.cmd`；Hub spawn 复用它，并继续设置 `PYTHONIOENCODING=utf-8`、`PYTHONUTF8=1`。

### `src/remote.c` / `src/remote.h`

- 当前全部是原生 socket：`rsock_connect` -> `socket()/connect()`；`remote_conn_t` 字段：
  `fd, buf, len, cap, closed, secure, send_key[32], recv_key[32], send_seq, recv_seq`。
- `remote_conn_connect_secure(host, port, token, err)`：TCP 连接 + `conn_secure_handshake()`。
- `conn_secure_handshake()` 的 C 端派生逻辑与 Node 完全对应：
  - `conn_master_key()`：`tk_crypto_hmac_sha256("piGui-agent-v2", token)`
  - `conn_derive_key()`：HMAC-SHA256(master, `label|cnonce|snonce`)
  - `conn_send_secure()` / `conn_recv_secure_frame()` 实现上述 4 字节长度 AES-GCM 帧。
  - `conn_read_line()` 用于握手行和短请求响应；`remote_conn_read()` 把解密后的明文缓冲交给上层；
    `remote_conn_write_line()` 把明文行加密后发送。
- `remote_request_obj(h, action, extra, out_line, err)`：每次请求新建一条安全连接，发送
  `{"type":"__agent","action":...,"token":...}` + `\n`，读一行响应，关闭连接。
  所有 `remote_ping_info` / `list_dirs` / `mkdir` / `delete_session` / `undelete_session` /
  `remote_merge_catalog_host` 都走它。
- `remote_connect_open(h, cwd, session_path, err)`：安全连接后发 `{"type":"__agent","action":"open",...}`，
  读 `__agent_response` `ok` 后返回 `remote_conn_t*`；之后 `pi.c` 直接用 `remote_conn_read/write_line`
  当作 pi 的 stdin/stdout。
- `remote_discover_lan` / mDNS / hosts.json 配置（`PIGUI_REMOTE_HOSTS` 或
  `%LOCALAPPDATA%/piGui/hosts.json`）保持接口不变；只需把“安全连接”的底层从 TCP 换成 WS。
- `src/util.c` 已有 `base64_encode(const void* data, int32_t len)`（返回 TKMEM 字符串，调用方释放）。
  项目里**没有** SHA-1 实现；WS 客户端 `Sec-WebSocket-Accept` 需要自己加一个小 SHA-1（或
  在 util.c 加 `sha1()`），标准测试向量：`"abc"` -> `a9993e364706816aba3e25717850c26c9cd0d89d`；
  然后 `accept = base64(sha1(clientKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))`。

### `src/pi.c` / `src/pi.h`

- `pi_t` 有 `proc`、`rconn`、`remote`、reader 线程/队列；`pi_start_remote()` 调
  `remote_connect_open()` 后设 `pi->remote = TRUE`，`reader_loop` 通过 `pi_read_stdout()` ->
  `remote_conn_read()` 读字节流并按行入队；`pi_send_impl()` 在 remote 时走
  `remote_conn_write_line()`。
- 如果 `remote_conn_read/write_line` 保持“返回/接收 pi JSONL 行”的语义不变，`pi.c` 核心几乎不用改。
- `pi_stop()` 在 remote 时 `remote_conn_shutdown()` 并关闭连接；`pi_start` 的本地分支有 `tk_process`
  启动、环境变量、reader 线程等，可作为新增 `pi_start_local_hub()` 的参考。

### `src/app.c`（本机服务与 worker）

- 已经有一套**手动**本机 agent 管理（远端主机对话框里的“本机服务”卡片）：
  - 全局 `s_local_port[16]`（默认 `"8765"`）、`s_local_token[192]`；
  - `local_service_load()` 读 `%LOCALAPPDATA%/piGui/local-service.json`（或 XDG 对应目录）的
    `{port, token}`；
  - `local_service_save_cfg()` 写回；
  - `remote_gen_token()` 生成 24 位 hex token；
  - `s_local_agents[LOCAL_AGENT_MAX]` 保存由本进程拉起的 `tk_process_t*`、端口、token；
  - `remote_start_local_agent(port, token, err)` 用 `pi_find_node_bin()` + 资源目录下的
    `assets/default/raw/agent/pigui-agent.js`，参数 `--port <port> --token <token> --bind 0.0.0.0`
    启动 Node 子进程，日志写 `%LOCALAPPDATA%/piGui/local-agent.log`；`sleep_ms(200)` 后检查存活；
    已有同端口的 `s_local_agents` 条目会直接返回 TRUE；
  - `local_agent_stop_all()` / `local_agent_detach_all()` 在退出流程中调用（`app_close` 里调 stop_all，
    退出保留服务流程会 detach）。
- **核心要在 `app_open()` 初始化阶段自动完成**：`local_service_load()` 后若 `s_local_token` 为空则用
  `remote_gen_token()` 生成并 `local_service_save_cfg()`；然后确保本机 agent 在线：先尝试
  `remote_ping_info(127.0.0.1:port, token)`（已在线则复用，不重复 spawn），失败再调用
  `remote_start_local_agent()`，并等端口可 ping（最多几秒，250ms 间隔）。
  - 注意：现有 `remote_start_local_agent` 只有在 `s_local_agents` 里找到同端口才复用，无法发现
    “上一次退出保留的外部 agent”或本机已手工启动的服务；自动启动路径必须先 ping。
  - 自动启动失败时要把错误写日志/界面，不能静默回退到独立本地 pi 进程（否则手机连不到）。
  - 本地 Hub 需要扫描桌面的同一会话目录；启动子进程继承当前环境即可（`PI_CODING_AGENT_SESSION_DIR` /
    `PIGUI_AGENT_SESSION_DIR` 等），并保持 `PIGUI_PI_CMD` 在测试环境可用。
- `worker_launch(worker_t* w, char** err)`（约在 `src/app.c` 2500 行附近）：
  - 现在：`w->host_id != NULL` 时 `pi_start_remote(w->pi, w->host_id, w->cwd, w->session_path, ...)`，
    否则本地走 `pi_start(w->pi, w->cwd, args, ...)`。
  - 改造后：**本机 `w->host_id == NULL` 也要连本地 Hub**，但 UI/模型的 `host_id` 仍保持 NULL，
    保证侧栏分组、catalog 匹配、会话标题、删除等逻辑不把本机会话当远程主机。
    可新增内部函数 `pi_start_local_hub(pi, cwd, session_path, cb, ctx, err)`，内部用静态
    `remote_host_t`（`host="127.0.0.1"`、`port=s_local_port`、`token=s_local_token`）调用同一套
    WS `remote_connect_open`；或给 `pi_start_remote*` 加接受 `remote_host_t*` 的重载。
  - `pi_start_remote()` 目前从 `remote_host_find(host_id)` 查 hosts.json；本机 Hub 不要写入 hosts.json。
- `on_record()` 处理 pi 事件：`type:"response"` 按 `command` 分发，`type:"message_start"` ->
  `on_message_start()`：当 `message.role == "user"` 时 `add_item(IT_USER)` 并填充 text/images，
  `message_end(user)` 会更新最后一条 user 的最终内容。用户输入目前由 `send_current_text_ex()` 最终
  `pi_send(a.pi, cmd, ...)` 发出（`cmd.type="prompt"`，带 `streamingBehavior` 和 `message` 字符串）。
- `pi_send()` 返回的 request id 形如 `prompt-<n>` / `get_entries-<n>`，**每个 pi_t 实例的计数器都从 0 开始**；
  多客户端连同一个 Hub 时会撞 id，Hub 必须做请求 id 重写/隔离（见下面协议实现细节）。
- 现有会话打开流程：`worker_launch()` 成功后 UI 会发 `cmd_get_state()`、`cmd_get_messages()`
  （发 `get_entries`，失败回退 `get_messages`）等；历史渲染依赖这些响应。
- 现有远程相关测试：`tools/uiauto_remote_test.py`、`tools/uiauto_remote_delete_test.py`、
  `tools/uiauto_remote_folder_test.py` 等用 `PIGUI_AGENT_SESSION_DIR`、`PIGUI_AGENT_LOG`、
  `PIGUI_AGENT_PORT`、`PIGUI_PI_CMD`、假 pi 和数据目录；改完协议后它们应继续通过（必要时更新
  期望的日志/版本字符串）。

### 构建/测试命令

- 现有 Windows 构建环境：`cmake -S . -B build_ft -G Ninja` 指向已有 `third_party/awtk/build_be`
  和 `third_party/freetype`；`cmake --build build_ft`；单元测试 `ctest --test-dir build_ft --output-on-failure`
  或直接跑 `build_ft/pigui_tests.exe`。
- UI 自动化测试需要 `-DPIGUI_UIAUTOMATION=ON` 构建（`build_uiauto`），具体参数见 `tools/uiauto_*.py`。
- Node 可用版本现场是 v24；但 agent 作为 pi 的伴生脚本，**不要依赖 npm 包**，WS 服务端用内置
  `net`/`http`/`crypto` 自实现。测试客户端也建议用 `net` 自实现最小 WS 客户端，不依赖全局 WebSocket。

## 传输实现细节（可直接照做）

### 服务端（Node）

1. 用 `http.createServer()` 监听 `BIND:PORT`；`server.on("upgrade", (req, socket, head) => ...)`：
   - 校验 `Upgrade: websocket`、`Sec-WebSocket-Key`、`Sec-WebSocket-Version: 13`；
   - `accept = crypto.createHash("sha1").update(key + GUID).digest("base64")`；
   - 回 101 响应头 `Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ...\r\n\r\n`；
   - 之后 socket 交给 WS 帧解析器（后续不再有 HTTP）。
2. 最小 RFC6455 帧解析器要求：
   - 客户端帧必须带 mask（`MASK` 位 + 4 字节 masking key），服务端发送不带 mask；
   - 支持 opcode：0x0 继续、0x1 text、0x2 binary、0x8 close、0x9 ping、0xA pong；
   - 支持分片（FIN=0 后续 0x0，重组完整消息）；
   - 支持 7 位、16 位（126）、64 位（127）长度；
   - 收到 ping 自动回 pong；收到 close 回 close 并清理连接；
   - 服务端发送消息也按 7/16/64 位长度编码；
   - 对超长/非法 opcode/未 mask 的客户端帧断开连接；
   - 握手前的 `head` 字节可能已经包含首个 WS 帧，需要拼进接收缓冲。
3. 安全层适配到 WS：
   - 握手阶段使用 WS **text** 帧，内容就是 `PIGUI2 ...` / `PIGUI2-OK ...` / `PIGUI2-AUTH ...` /
     `PIGUI2-ERR ...` 这些行（实现可约定不含 `\n`，C/Node 两边都按 trim 后匹配；兼容带 `\n` 也可以）；
   - 每个加密帧作为**一个 WS binary 消息**发送：binary payload = 现有 `4B len + ciphertext + tag`；
   - 接收端把每个 WS binary 消息喂给现有 `processRaw` 解密；WS 层负责重组分片，安全层拿到的应是完整帧；
   - 握手完成前拒绝处理业务消息；
   - 保留 `SECURE_MAX_FRAME` 上限，并与 C 客户端一致。
   - `conn.onClose` 只用于清理 Hub 订阅者/请求表；**不要再杀 Hub 子进程**（空闲超时统一回收）。
4. 旧 `net.createServer` 路径删除或改为拒绝（不要保留原始 TCP 明文入口）。
5. 服务端短连接在响应发完后关闭：先发 WS close 帧再 `socket.end()`；不要只 `destroy()` 导致响应丢帧。

### 客户端（C `remote.c`）

1. `rsock_connect()` 保留，改成先建立 TCP，然后：
   - 生成 16 字节随机 key（`tk_crypto_random`）并 base64；
   - 发送 HTTP/1.1 Upgrade 请求（`GET / HTTP/1.1`、`Host: <host>:<port>`、`Upgrade: websocket`、
     `Connection: Upgrade`、`Sec-WebSocket-Key: <key>`、`Sec-WebSocket-Version: 13`、`\r\n\r\n`）；
   - 读响应头直到 `\r\n\r\n`，校验 `101` 和 `Sec-WebSocket-Accept`；
   - 响应头后多余字节保留到 WS 接收缓冲（服务端可能紧跟握手帧）。
2. 实现最小 WS 客户端帧编解码：
   - 客户端发送帧必须 `MASK=1` + 随机 4 字节 mask（`tk_crypto_random`），payload 逐字节 XOR；
   - 客户端支持发送 text（握手）和 binary（加密帧），接收 text/binary/ping/pong/close/分片；
   - 收 ping 自动回 pong；收 close 置 closed；
   - 发送时拆成不超过服务端可接受的最大 payload（建议加密帧整体 <= 16MB，即一次 WS binary 消息）；
   - 帧读取使用非阻塞/select 与服务端现有读取循环配合，不能把 `remote_conn_read` 的阻塞语义破坏。
3. 安全握手：
   - 把现有 `conn_secure_handshake()` 的 `conn_send_raw`/`conn_read_line` 换成 WS text 帧收发；
   - 握手后 `c->secure = TRUE`，后续 `conn_send_secure` 输出到一个 WS binary 帧；
   - `conn_recv_secure_frame` 从 WS 接收缓冲中取一个完整 binary 消息并解密；
   - 现有 `send_seq`/`recv_seq` 与 key 派生不变。
4. `remote_host_t` 不变；`remote_connect_open()` 改为：
   - 建 WS + 安全握手；生成唯一 `clientId`（如 `desktop-<16 hex>`）存入 `remote_conn_t`；
   - 发送 `{"type":"__agent","action":"subscribe","cwd":...,"sessionPath":...,"fromSeq":0,"clientId":...}`；
   - 读第一条 `__hub op=hello`，校验 `ok`/错误字段后返回连接。
   - 首条 hello 可能紧跟重放事件（新连接 fromSeq=0 时通常不需要重放，但实现仍要把多读的字节留在缓冲）。
5. `remote_conn_write_line(c, line, len)` 改为：
   - 解析 `line` 为 cJSON（或直接拼 JSON 字符串，但建议 cJSON 保证合法）；
   - 发 `{"type":"__hub","op":"input","clientId":c->client_id,"payload":<命令对象>}` + `\n`
     （作为加密明文帧 -> WS binary）；
   - 若解析失败返回 FALSE。
6. `remote_conn_read(c, buf, cap)` 改为返回“还原后的 pi JSONL 字节流”：
   - 接收 WS 帧 -> 安全帧解密 -> 明文行缓冲；
   - 解析每行 Hub JSON：
     - `op:"event"`：把 `event` 对象 `cJSON_PrintUnformatted` + `\n` 追加到输出缓冲；
     - `op:"reply"`：把 `payload` 对象打印 + `\n` 追加；
     - `op:"hello"`：记录 `seq`；若 `needResync==true`，向输出缓冲追加合成行
       `{"type":"__hub_resync"}\n`（由 `app.c` 的 `on_record` 处理：重新发 `cmd_get_state()` /
       `cmd_get_messages()`）；
     - 未知 op 忽略并 log_warn；
   - 输出缓冲为空时继续读直到有数据或 EOF，保持原 `remote_conn_read` 阻塞语义。
7. `remote_conn_shutdown` 仍 shutdown 底层 socket；`remote_conn_close` 可先发 WS close（尽力）再关闭。
   `remote_conn_t` 新增字段：`ws_buf/ws_len/ws_cap`、`client_id`、`hub_seq`、若干 WS 解析状态。
8. 所有使用 `remote_request_obj` 的短请求也自动变成“WS + 握手 + 一请求一响应”，外层返回值不变。

## Hub 协议实现细节

### Hub 数据结构（Node 侧建议）

```js
// hubs: Map<sessionKey, hub>
const hubs = new Map();

// hub = {
//   key,                    // 规范化 sessionPath（win32 小写，统一斜杠）
//   cwd, sessionPath,
//   child,                  // 唯一 pi 子进程
//   starting: false,
//   seq: 0,                 // 最近广播事件的 seq，首个事件从 1 开始
//   ring: [],               // [{seq, event}]；按条数和总字节双重上限淘汰
//   subscribers: new Set(), // 每个 subscriber 是 {conn, clientId, fromSeq, ...}
//   pendingUsers: [],       // [{msgText, hubId}]
//   reqOwner: new Map(),    // hubReqId -> {conn, originalId}
//   idleTimer: null,
// }
```

- `sessionKey(sessionPath)`：`path.resolve(expandHome(sessionPath))`，统一 `/`；Windows (`process.platform === "win32"`)
  下 `toLowerCase()`。spawn 时使用原始路径（不要用 lowercase 路径）。
- 核心阶段要求 `sessionPath` 非空；`action:"subscribe"` 缺少 `sessionPath` 时返回错误
  `{"type":"__hub","op":"hello","ok":false,"error":"new session not supported yet"}`（或先支持
  `cwd` 下已有会话；新建会话是后续阶段）。
- Hub 启动 pi 时继续做 `cwd` 存在性检查；不存在返回错误。
- Hub 启动状态：第一次 `subscribe` 时创建 hub 并 spawn；spawn 成功前到达的多个 subscribe 先挂起，
  `child.on("spawn")` 后统一发 `hello ok` 并冲 pending inputs；spawn 失败给所有等待者发错误并删除 hub。
- 订阅者入队后，先同步重放 `fromSeq+1..seq`（只重放 ring 中还在的事件），再返回事件循环接收 live 事件；
  由于 Node 单线程，`subscribe` 处理函数内同步完成 hello + replay 不会漏掉 child stdout 事件。
  重放的事件直接发给该订阅者，**不要**重新分配 seq/写 ring。
- 环缓冲上限建议：条数 5000 且总字符数 32MB（可按实现调整，但要有上限）；淘汰最旧时记录
  `oldestSeq`。若 `fromSeq > 0 && fromSeq < oldestSeq - 1` 或 `fromSeq > hub.seq`，hello 带
  `needResync:true`，不发增量（客户端通过 `get_entries/get_messages` 重新同步历史）。
  `fromSeq == 0` 且已有历史时也设 `needResync:true`（客户端自己会发历史请求；不发也没关系，
  但要保证实时事件从当前 seq 之后继续发，不会因为 gap 卡住）。
- `hello` 字段至少：`type:"__hub", op:"hello", ok:true, seq:<当前>,
  clientId, sessionPath, needResync:bool`；失败：`op:"hello", ok:false, error`。

### pi stdout -> 广播事件

- 把 `child.stdout` 的 Buffer 按行拆（处理跨 chunk 半行，单行上限至少 128MB 与 `pi.c` 对齐，
  或实现一个合理大上限）；空行忽略；非 JSON 行记录日志丢弃或作为系统事件？按现有行为：
  pi 子进程输出应当是 JSONL，解析失败记 `stderr/log` 并忽略。
- 对每一行 JSON `ev`：
  1. 如果 `ev.type === "message_start"` 且 `ev.message && ev.message.role === "user"`：
     - 从 `ev.message.content` 提取文本（string 直接取，数组拼接所有 text 项）；
     - 在 `pendingUsers` 中找第一条文本匹配的记录（建议精确相等；匹配不到就取队首），删掉该条并
       **丢弃这条 pi 原始事件**（因为 Hub 已提前广播过合成的 `message_start(user)`）；
     - 若没有匹配的 pending 项（例如非客户端输入产生的 user message），视为普通事件广播。
  2. 如果 `ev.type === "response"`：
     - 取 `ev.id`，若在 `reqOwner` 中找到 `{conn, originalId}`：删掉映射，把 `ev.id` 改回 `originalId`
       （如果 `ev.id` 为 null 也原样），通过 `conn` 发
       `{"type":"__hub","op":"reply","requestId":originalId,"payload":ev}`；**不要广播**；
     - 若找不到 owner（例如 pi 主动发的无 id response）：作为广播事件分发（分配 seq）。
  3. 其他事件：分配 `seq = ++hub.seq`，push 到 ring（带上限淘汰），广播给所有订阅者：
     `{"type":"__hub","op":"event","seq":seq,"event":ev}`。
  - 注意：`message_end(user)` 和 `message_update(role=user)` 等不需要特殊处理，客户端
    `app.c` 会更新已存在的 user item；对 Hub 来说只需正常广播。

### 客户端 -> input

收到订阅连接上的明文行 JSON `msg`：

- 若是 `{"type":"__hub","op":"input",...}`：
  - `payload` 是 pi RPC 命令对象（来自 `pi.c` 的 `pi_send`）；
  - 处理 request id 隔离：
    - 若 `payload.id` 存在（string），Hub 生成 `hubReqId = clientId + ":" + payload.id + ":" + (++hub.reqSeq)`，
      把 `payload.id = hubReqId`，并 `reqOwner.set(hubReqId, {conn, originalId: 原 id})`；
    - 若没有 id（如简单的 `get_state`），不需要 owner 映射，但响应也会因无 id 被广播；
      为了减少多端重复处理，建议 Hub 对无 id 的简单请求也补一个内部 id 并映射回原（响应里的 id 改回
      原值/或 null），或者接受广播。实现时选一种并写进代码注释。
  - 若 `payload.type` 是 `prompt` / `steer` / `follow_up`：
    - 取 `payload.message`（字符串；缺失时用空串），构造合成事件：
      ```json
      {"type":"message_start","message":{"role":"user","content":[{"type":"text","text":"<message>"}]}}
      ```
      按广播事件分配 seq、入 ring、广播给所有订阅者（包括发送者）；
    - 把 `{msgText: message, hubId: hubReqId 或 null, clientId}` 加入 `pendingUsers`；
    - 写完后立即把改造后的 `payload` + `\n` 写入 `hub.child.stdin`（若 child 还在 starting，则先入
      `pendingInputs` 队列，spawn 后按序 flush）；
  - 其它命令直接写 child.stdin；
  - 同一订阅者连接上的多条 input 按到达顺序处理；多个订阅者之间由 Node 单线程天然串行。
- 若收到非 `__hub` 的旧式 pi RPC 行（兼容/遗留）：可以直接拒绝或按 input 处理并记录 warn；
  新客户端不应再发送裸 pi 行。
- 输入写入失败（stdin 已关）：给发起者发错误/合成 process_exit 并清理。

### 订阅者清理 & 生命周期

- WS close / 安全层 fail / socket close 都调用同一订阅者清理：从 `hub.subscribers` 删除；删除
  `reqOwner` 中属于该连接但尚未响应的条目；若 `subscribers.size === 0` 启动 `idleTimer`
  （默认 5 分钟，可用 `PIGUI_AGENT_IDLE_MS` 覆盖）；timer 到期且仍无订阅者则 end/kill child 并
  `hubs.delete(key)`。
- 新订阅时 `clearTimeout(hub.idleTimer)`。
- child exit/close：从 `hubs` 删除；向所有订阅者广播 `{"type":"__process_exit","exitCode":code}`
  （作为普通 event 分配 seq 也可以）；清理 subscribers/reqOwner/pending 的计时器；不要重复发送。
- `handleOpen` 旧逻辑删除；所有旧 `open` 调用改为 `subscribe`。

## 客户端交互与桌面接入细节

### `app.c` 需要改的位置

1. `app_open()` 里 `remote_global_init(); ...; local_service_load();` 之后调用新增
   `local_hub_ensure()`：生成本机 token、自动启动/复用本地 agent、等待 ping 成功。
   - 生成 token 可用现有 `remote_gen_token()`；保存用 `local_service_save_cfg()`。
   - 复用检查：构造临时 `remote_host_t{host="127.0.0.1", port=atoi(s_local_port), token=s_local_token}`，
     调 `remote_ping_info()`；现在 ping 会通过 WS，必须能成功才认为在线。
   - 启动失败时 `app_logf` 并在界面加系统消息提示（不要阻塞启动太久，最多约 1.5s 等待）。
2. `worker_launch()` 本地分支改为连本机 Hub，保持 `a.session_host == NULL` / `w->host_id == NULL`。
   - `pi_start_local_hub()` 可放在 `pi.c` 并复用 `remote_connect_open`；需要把
     `remote_connect_open()` 改成接受 `const remote_host_t*`（它已经是）即可，直接传静态本机 host。
   - 注意 `remote_conn` 的 `shutdown`/`close` 与 `pi_stop` 的配合，确保关闭 worker 不杀 Hub 进程
     （只是断开订阅）；本机 Hub 在 app 退出时由 `local_agent_stop_all()`/detach 逻辑处理。
3. `app_close()` 保持现有 `local_agent_stop_all()` 行为；若走“保留服务退出”的流程保持 detach。
4. `on_record()` 增加处理 `type:"__hub_resync"`：`cmd_get_state(); cmd_get_messages();`
   （或根据当前 host/session 重拉历史；避免无限循环：只有收到 resync 才触发一次）。
5. 远端主机对话框、mDNS 发现、添加主机等 UI 不需要改变，只是底层连接改为 WS；`ping` 响应
   保留 `agent v1` 字符串以兼容现有 UI 测试（可额外加 `protocol: 2` 字段）。

### `remote.c` 的 `remote_host_t` / `hosts.json`

- `hosts.json` 读写格式不变；已有 `token`、`name`、`host`、`port` 继续使用。
- 本机隐藏 Hub 不写入 `hosts.json`，由 `s_local_port/s_local_token` 在运行时构造。

## 测试与验收细节

### Node Hub 集成测试（新增）

建议新增 `tools/test_session_hub.js`（纯 Node，无 npm 依赖）：

1. 起一个临时目录放 session 文件、假 pi 和日志；用 `PIGUI_PI_CMD` 指向测试假 pi（可新建
   `tools/fakepi_hub.js`，或用现有假 pi 并确认能处理 prompt）：
   - 假 pi 读到 `{"type":"prompt",...}` 时：输出 `agent_start`、
     `message_start(role=user,content=[{type:text,text:<message>}])`、若干
     `message_update(role=assistant)`、`message_end`、`agent_settled`；必要时写 session 文件。
   - 对 `get_entries` / `get_messages` 返回包含用户消息的历史响应。
2. 起 agent（`node res/.../pigui-agent.js --port <tmp> --token <t> --bind 127.0.0.1 --no-mdns`）。
3. 用测试脚本实现最小 WS 客户端（`net` + `crypto`）：完成 WS Upgrade + `PIGUI2` 握手；
   验证错误 token 握手失败、明文帧不能通过、加密帧正常。
4. 客户端 A、B 分别 `subscribe` 同一 sessionPath，验证：
   - 只有一个 pi 子进程（假 pi 日志只记录一次 start）；
   - A 发 `input` prompt，A、B 都收到合成 `message_start(user)`（带 seq）且各自只出现一次；
   - 假 pi 的 `message_start(user)` 被 Hub 抑制，不重复；
   - A、B 都收到 assistant 的流式事件且 seq 连续递增；
   - `get_entries` 的 response 只回给发起请求的客户端（另一客户端不收大响应）。
5. 客户端 B 断开后 A 再发几条事件，B 带 `fromSeq` 重连：补齐断线期间事件；把 ring 淘汰后重连
   验证 `needResync:true` / 重拉历史路径。
6. 验证断线不杀 pi（A 断开后 pi 日志仍有进程，或后端进程存活），最后空闲超时（测试可设
   `PIGUI_AGENT_IDLE_MS=200`）回收子进程。

### C 侧测试

- `tests/test_util.c` 或新 `tests/test_ws.c`：
  - SHA-1 标准向量；
  - WS 帧编码/解码（7/16/64 位长度、mask/unmask、分片、ping/pong）；
  - 可选的 Hub JSON 封装/解包纯逻辑测试（把 `remote.c` 中不依赖 socket 的辅助函数抽出来测）。
- 编译后运行 `build_ft/pigui_tests.exe`，确认现有测试不回归。
- 现有 UI 自动化：`tools/uiauto_remote_test.py` 等在新协议下跑通（本机服务、mDNS 发现、添加主机、
  远程会话、发 prompt、删除/撤销等）；如果测试里断言了旧日志或 `agent v1`，保持响应字段兼容。

### 交付检查清单

- [ ] `git status` 只包含本任务相关文件；不改 AWTK 子模块（除非 WASM 阶段需要，核心阶段不需要）。
- [ ] agent 头部注释更新为 WebSocket + 加密握手 + Hub 协议说明。
- [ ] 原有 `remote.c` 的原始 TCP 安全帧代码被替换，不留下未使用的大段死代码/编译警告。
- [ ] Windows 构建通过；Linux/macOS 代码路径（`#else` socket 分支）也保持可编译。
- [ ] 更新/新增的测试脚本可在干净临时目录运行，不依赖开发者本机 hosts.json 或已有 agent 进程。
- [ ] 核心完成后先跑通“桌面端发消息 -> 第二个订阅者实时看到”的验收，再进入 WASM 阶段。
