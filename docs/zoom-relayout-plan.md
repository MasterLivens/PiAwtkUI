# 施工单：缩放一档为什么慢、怎么治（不碰字号单位）

状态：**没动手**。给另一个会话跑。
前提：字号单位已经是磅（见 [字号单位](INTERNALS.zh-CN.md#font-scale)，现行口径是 100% 基准像素；当时的 awtk fork `8199f8b`）；这条单只管**缩放时把整份转录重新解析重排**那笔钱。
工作区里那批改动（第 8 节列的）已随本提交进来，别误回退。

---

## 1 症状

用户在 200% 缩放（`%LOCALAPPDATA%\piGui\scale.txt` = 200）下按 `Ctrl+-` 往回缩，**每档界面僵 0.3–0.9 秒**；连按更难受（连按虽然攒 150ms 只做一次，但每做一次就僵这么多）。

## 2 复现 + 量法（有内容才算数，别用假 pi）

聊天区必须有真内容。用真会话：**`D:\Work\LLM_Test` 里「鹈鹕骑车」那条**（`~/.pi/agent/sessions/--D--Work-LLM_Test--/2026-12-06T09-08-57-280Z_*.jsonl`，2.2MB，渲染出来 96 条）。

```bash
# 一次性：把这条会话打开并来回缩放，量每档耗时 + 内存
mkdir -p .tmptest/zoomperf && cat > .tmptest/zoomperf/run.sh <<'EOF'
#!/usr/bin/env bash
set -u
cd "$(cd "$(dirname "$0")/../.." && pwd)"
ROOTW=$(cygpath -w "$PWD"); TYPEIT="$PWD/tools/typeit.exe"; T="$PWD/.tmptest/zoomperf"
run() { # $1=tag $2=起始 PIGUI_SCALE $3=按键
  local tag=$1 z=$2 key=$3 log="$T/$1.log" i
  taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 1; rm -f "$log"
  ( cd "$PWD/build_ft" && PIGUI_DEBUG=1 PIGUI_MEM=1 PIGUI_LANG=en PIGUI_SCALE=$z \
      PIGUI_CLICK_TEXT='鹈鹕' PIGUI_CLICK2_MS=4000 PIGUI_LOG="$ROOTW/.tmptest/zoomperf/$1.log" \
      ./pigui.exe 'D:\Work\LLM_Test' >/dev/null 2>&1 & )
  sleep 4; "$TYPEIT" --raise >/dev/null 2>&1
  for i in $(seq 1 25); do grep -qa "历史消息条目=" "$log" && break; sleep 0.6; done
  sleep 3
  for i in $(seq 1 6); do "$TYPEIT" --key "$key" >/dev/null 2>&1; sleep 2.0; done
  sleep 2; taskkill //F //IM pigui.exe >/dev/null 2>&1; sleep 1
  echo "== $tag (start=$z key=$key) =="
  python - "$log" <<'PY'
import io,re,sys
L=list(io.open(sys.argv[1],encoding='utf-8',errors='replace'))
def num(p,l):
    m=re.search(p,l); return m.group(1) if m else '?'
i=0
for l in L:
    if '缩放阶段' in l:
        i+=1
        print('  #%d rows=%sms side+layout=%sms style=%sms sub=%sms' % (i,num(r'聊天行=(-?\d+)ms',l),
              num(r'排版=(-?\d+)ms',l),num(r'样式=(-?\d+)ms',l),num(r'小计=(-?\d+)ms',l)))
    elif '缩放耗时' in l:
        print('     paint: relayout=%sms repaint=%sms' % (num(r'重排=(-?\d+)ms',l),num(r'重绘=(-?\d+)ms',l)))
    elif '内存[' in l and ('缩放' in l or '历史渲染' in l):
        print('  mem %s ws=%sMB priv=%sMB' % (re.search(r'内存\[(.*?)\]',l).group(1),
              re.search(r'工作集=(\d+)MB',l).group(1), re.search(r'私有页=(\d+)MB',l).group(1)))
PY
}
run down20 2.0 "ctrl+-"
run up10 1.0 "ctrl+="
EOF
bash .tmptest/zoomperf/run.sh
```

现成的日志行（`PIGUI_DEBUG=1`，已埋好，**别删**，前后对比全靠它）：

- `src/app.c: scale_apply_now()` → `piGui: 缩放阶段：重建聊天行=Xms 侧栏+排版=Yms 样式=Zms 小计=Wms`
- `src/app.c: on_win_after_paint()`（窗口 `EVT_AFTER_PAINT`）→ `piGui: 缩放耗时：重排=Xms 重绘=Yms`
- `PIGUI_MEM=1` → `piGui: 内存[第N次缩放后] 工作集=…MB 私有页=…MB`

## 3 基线（2026-12-11 实测，同一会话 96 条）

| 起始 | 重建聊天行 | 侧栏+排版 | 样式(line_gap) | 重绘 |
|---|---|---|---|---|
| 100% → 1.1…1.6 | 24–54ms | 122–131ms | 0ms | 33–61ms |
| 200% → 1.9…1.4 | **199–241ms**（其中一次 **732ms**） | 126–205ms | 0–1ms | 29–78ms |

内存：`历史渲染后` 私有页 96MB → 第一档缩放后 **142MB**，之后不回落（工作集 144→196MB）。系统开始换页，手感就是"整机有点卡"。

**结论：跟"整屏刷新"没关系。** 重绘（把字模贴上去）只占 29–78ms，这一段已经跟控制台一个量级；**九成钱在"重新解析 + 重建控件 + 重新量"**，而且屏幕外的消息也照做一遍。

## 4 钱具体花在哪（代码路径）

`scale_zoom()` → `scale_apply()` 只记账（`s_scale_pending` + 150ms）→ `pump_timer` 里 `scale_apply_now()`：

1. `chat_destroy_rows(a.sv_chat)` —— 全部消息行控件销毁。
2. `chat_rebuild()`（`src/chat.c`）—— 每条 item 置 `row=NULL / dirty=TRUE`，`chat_layout()` 里：
   - `ensure_row()` 重新 `list_item_create`；
   - `row_render()` 里 `widget_destroy_children(row)` + 已定稿的 assistant 条目走 `chat_render_markdown()`
     = **md4c 从字符串重新解析** + 每个块新建 label + 每个 label 用当前字号重新量宽量高（HarfBuzz 断行）。
3. `refresh_sidebar_now()`（`src/app.c:3891`）—— **也是 `chat_destroy_rows` + 全量重建**（本机 11 项目 / 66 行）。跟缩放无关都重来一遍。
4. `relayout_window()` + `style_scale_apply_tree(a.win)`（现在只管 `line_gap`）+ `widget_invalidate_force()` → 整窗重绘，新像素字号的字模重光栅一遍。

那次 732ms 尖峰：缩放后第一次画到**粗体**，`piBoldUi` face 现读文件现解析（日志里有 `建好 piBoldUi`）。

---

## 5 要做的五条（按性价比排，A→B→C 就够看到数量级变化）

### A. 缩放别重建侧栏（最便宜，先做）
`scale_apply_now()` 里的 `refresh_sidebar_now()` 换成"只重排现有行"：
- 新增 `sidebar_relayout_only(void)`：遍历 `a.sv_sessions` 现有子控件，按新 `SC()` 重算行 y/行高/行内 label 宽 + `style_scale_apply_tree(sv)`（行距）+ `relayout_scroll_bar(sv)`。
- 只有目录真变了（删除/新建/撤销/重扫/过滤词变了）才走 `refresh_sidebar_now()`。
- 别改 `PIGUI_ROWS` 打出来的行号语义——测试钩子按那个编号点行。

预期：126–205ms → 10–30ms。

### B. Markdown 解析结果缓存，缩放只重新断行
`chat_render_markdown(text, …)` 现在每次从字符串重解析。拆两段：
- `md_parse(text) → blocks`（块类型 + 文本 span + 表格结构），**按 item 缓存**（`item_t` 加个 `md_blocks*`）。文本没变就不重解析。
- `md_layout(blocks, row, inner_w)` → 建/复用 label、量行高。
注意点：
- `it->text` 变（流式追加、展开/收起、换模型重排、分页补进来）必须作废缓存；缓存里存**偏移**别存指针（`sb_t` 会扩容搬家）。
- 流式中（`!it->settled`）的条目保持现在的 plain label 路，不缓存。
- `it->dirty` 的语义从"重新解析"降级成"重新量"，`chat_set_width()` 那条（宽度变了）仍要全量重量。

预期：200% 的 199–241ms → 60–90ms。

### C. 只渲染可见行，屏外走行高估算
`chat_layout()` 已经有 per-item `dirty`，缺的是"还没渲染的行也得给个高度占位"。
- 缩放时记住 `old_scale`：未渲染行的 `row_h` 估算 = 上次 `row_h × (new/old)`；从没渲染过的用 `行数 × 字号像素 × 行距` 粗估。
- 只对与视口相交（±1 屏缓冲）的 item 调 `row_render()`，其余留 `dirty=TRUE` + 估算高度。
- 滚进视口 / 滚动停下时补渲染（`pump_timer` 空档或 `EVT_SCROLL` + idle）。
- **补渲染后高度变了要按锚点对齐**：缩放/补渲染前记下"视口顶部那条 item 的序号 + 它内部像素偏移"，补完滚回那个锚点。现在 `scale_apply_now()` 里是"按比例换算 yoffset"（`old_off * total/old_total`），懒渲染之后这个不够准。
- 别坏这三条现有语义：`cv->follow` / `chat_scroll_to_bottom()`、`chat_at_bottom()`、历史分页（`MAX_LOAD_ITEMS`、向上滚到头加载更早、留着的原始 `get_messages` JSON）。
- 宽度变化（最大化/还原）**不许**走懒渲染：宽度一变全部断行都变，必须全量重排。

预期：200% 每档 → 30–60ms（可见就 8–10 行）。

### D. face 预热 + 字模缓存回收（治尖峰和内存）
- 尖峰：打开会话后趁 `pump_timer` 空档预热常用 face（bold / italic / mono），或者让已建 face 常驻不释放。
- 内存：字模按 (码位, 像素字号) 缓存，10% 一档就有 11 套像素字号 → 私有页涨 46MB 不回落。缩放停下来 1.5s 后把"当前用不到"的那几套丢掉（AWTK `font_manager_shrink_cache()` + 我们自己 `src/fonts.c` 每 face 的字模缓存也要跟着清）。

### E.（可选）字号 DPI 量化
`Ctrl+=/-` 每次 0.1 → 11 个 DPI → 11 套字模。可以让**字号用的 DPI**量化到 0.25 一档（布局 `SC()` 仍走细档），字模套数少一半多，观感不变。动 `src/app.c` 的 `scale_font_dpi()`，同时调 `tools/test_font_pt.sh` 的断言。

---

## 6 验收

- 同一会话同一脚本：**200% 每档 `小计 ≤ 120ms`、`重绘 ≤ 100ms`；100% 每档 `小计 ≤ 60ms`**（基线：330–380ms / 300+ 小计）。
- 滚轮翻那份 2.2MB：不掉帧、不白块、不闪方框；懒渲染补上后高度跳变不许超过一屏，阅读锚点不许跳。
- 回归全绿：`test_del_v2 / test_del_session / test_dlg_fit / test_hover / test_side_times / test_lang / test_new_folder / test_font_pt / test_sel_align`；`python tools/gen_i18n.py --check` 无缺键。
- 新增 `tools/test_zoom_perf.sh`：断言 200% 每档 `小计` 低于阈值；缩放后 `total_h` 与 `scroll_view` 的 `virtual_h` 一致；缩放前后视口顶部是同一条 item（锚点没跳）。

## 7 别碰

- 「点行打开会话时不打断正在跑的那一轮」；`worker_fg_sync()`；历史分页留的那份原始 JSON。
- `chat.follow` / `chat_scroll_to_bottom()` / `chat_at_bottom()` 的语义。
- `dlg_fit()/dlg_pin()` 那套钉位。
- `PIGUI_SCALE` 会写 `%LOCALAPPDATA%\piGui\scale.txt`——**探针按 Ctrl+=/- 会改掉用户的倍数**（我这边已经把它从 190 改回 200）。跑完记得恢复，用户日常是 **200**。测试脚本现在都钉死 `PIGUI_SCALE`，新脚本照做。

## 8 那批改动（已随本提交进来，别回退）

- `res/assets/default/raw/styles/default.xml`：`chip` 改成文字居中 + 内边距 8/8；新增 `plist`（左对齐，给 `dlg_select` 的 `pitem` 列表行）。
- `src/app.c`：多选条三颗按钮按文案实测等宽、整排右对齐贴行右边界、装不下等比缩（不再顶出侧栏）；计数挤不下时搬到顶部「Sessions (N selected)」；`lb_sel_count` 起名；撤销条 Undo 宽度实测；`scale_apply_now()` 阶段计时 + `on_win_after_paint()` 重绘计时。
- `tools/gen_i18n.py` + 9 张 `res/i18n/*.txt`：新 key `Sessions (%d selected)`（现 178 条）。
- 新回归 `tools/test_sel_align.sh`（200% 下多选条按钮必须在行内、计数必须看得见）。
- 8 个测试脚本钉死 `PIGUI_SCALE`；`tools/typeit.c` 支持 `--key ctrl+=` / `--key ctrl+-`（`VK_OEM_PLUS/MINUS`）。
