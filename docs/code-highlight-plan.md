# 施工单：代码块语法高亮 + 丰富语义配色（纯 C 自绘，零外部依赖）

> **目标**：让 `piGui` 的 Markdown 代码块拥有类似 VS Code / 终端的丰富语法配色（关键字、预处理/宏、函数名、字符串、数字、注释、无语言输出等分色显示），同时拉高行内代码与无语言代码块的视觉区分度，**且保持高性能（每块代码仅 1 个自绘控件，不建几百个 `label`）**。
>
> **基线**：`master` 最新提交（已完成表格按列封口排版、行内代码基线对齐、100% 基准字号上调、`font_scale` 原生缩放）。

---

## 一、设计约束（先读，别踩坑）

1. **禁止按 token 建 `label`**：一段 100 行代码有 500+ 个 token，建 500 个 AWTK `label` 会让排版、滚动和 `Ctrl+=/-` 缩放严重卡顿。
2. **统一用「1 个自绘 `view` + `EVT_PAINT`」**：整块代码只挂 **1 个 `view`**（放在现有的 `code_well` 容器内），在 `EVT_PAINT` 中逐行逐 token 调用 `canvas_set_text_color` + `canvas_draw_text` 直接绘制。
3. **字体与字号口径**：
   - 沿用当前 `default.xml` 的 `t_code` 样式（当前为 `font_name="default"`、`font_size="15"`、`line_gap="4"`），绘制时通过 `canvas_set_font(c, font_name, base_font_size)` 让 AWTK 自动应用 `system_info()->font_scale` 与 `standard_font_size`（**绝不**手动再乘 `s_chat_scale` 造成双重放大）。
   - 行高与换行测量必须使用同一个 `canvas` 或 `font_t` 口径，确保容器高度精确不裁底行。
4. **内存与生命周期**：自绘控件的自定义数据（分词后的行/token 结构）挂在 `EVT_DESTROY` 回调里释放，防止 `chat_destroy_rows()` / 缩放重建时内存泄漏。
5. **零外部依赖**：不引入 `tree-sitter` 等重型库，手写 200 行左右的轻量词法分析器即可覆盖日常 95% 场景。

---

## 二、具体实现步骤

### 步骤 1：新增词法着色模块 `src/highlight.h` / `src/highlight.c`（并在 `CMakeLists.txt` 加入编译）

#### 1.1 Token 类型与配色表（One Dark / Tokyo Night 风格，贴合当前 `#121212` 深色 `code_well`）

```c
typedef enum _hl_tok_kind_t {
  HL_PLAIN = 0,   /* 普通文本/标点        #DCDCDC */
  HL_KW,          /* 关键字               #C678DD (紫红) */
  HL_TYPE,        /* 类型 / 预处理 #include #56B6C2 (青) */
  HL_FUNC,        /* 函数名 (后紧跟 '(')   #61AFEF (亮蓝) */
  HL_STR,         /* 字符串 / <stdio.h>   #98C379 (翠绿) */
  HL_NUM,         /* 数字 / 0xFF          #D19A66 (暖橙) */
  HL_COMMENT,     /* 注释                 #7A8490 (灰绿) */
  HL_TERM,        /* 无语言代码块/输出     #89C98E (柔和终端绿) */
} hl_tok_kind_t;
```

#### 1.2 支持的语言家族（按 `md4c` 传入的 `lang` 小写匹配）
- **C / C++ / Java / C# / Go / Rust**（`c`, `h`, `cpp`, `cc`, `cxx`, `hpp`, `java`, `cs`, `go`, `rs`, `rust`）：
  - 行注释 `//`，块注释 `/* ... */`（支持跨行状态传递！）
  - 预处理行 `#include` / `#define` / `#ifdef` / `#endif` 等（`#include` 后的 `<...>` 按 `HL_STR` 着色）
  - 字符串 `"..."`、字符 `'...'`（正确处理 `\"`、`\\` 转义）
  - 关键字表（`if else for while do switch case break continue return void int char short long float double struct union enum typedef static extern const volatile sizeof unsigned signed bool auto class public private virtual template namespace fn let mut pub impl match trait struct use mod func package defer chan` 等）
  - 类型名（`int8_t`..`uint64_t`、`size_t`、`bool_t`、`ret_t`、`wchar_t`、`FILE` 等，或 `_t` 结尾标识符）
  - 标识符后跳空白紧跟 `(` → `HL_FUNC`
  - 数字（整数、浮点、`0x`/`0b` 前缀）→ `HL_NUM`
- **JS / TS**（`js`, `jsx`, `ts`, `tsx`, `javascript`, `typescript`）：
  - `//`、`/* */`、`"..."` / `'...'` / `` `...` `` 模板字符串、JS/TS 关键字、数字、函数名。
- **Python**（`py`, `python`）：
  - `#` 行注释、三引号 `"""..."""` / `'''...'''`、`"` / `'` 字符串、Python 关键字、`def`/`class` 后的名字 → `HL_FUNC` / `HL_TYPE`。
- **Shell / Bash / PowerShell**（`sh`, `bash`, `zsh`, `shell`, `ps1`, `powershell`, `cmd`, `bat`）：
  - `#` 注释、`"` / `'` 字符串、`$VAR` / `${VAR}` 变量（用 `HL_TYPE` 或 `HL_NUM`）、常见关键字（`if then else fi for in do done while case esac function export local echo exit return`）、常见命令（`git gcc clang cmake make npm node python cd ls rm cp mv grep sed awk curl`）→ `HL_FUNC`。
- **JSON**（`json`, `jsonl`）：
  - 键名（`"key":` 中冒号前的字符串）→ `HL_FUNC` 或 `HL_TYPE`；字符串值 → `HL_STR`；数字 → `HL_NUM`；`true`/`false`/`null` → `HL_KW`。
- **XML / HTML**（`xml`, `html`, `svg`）：
  - `<!-- ... -->` → `HL_COMMENT`；标签名 `<style` / `</style>` → `HL_KW`；属性名 → `HL_TYPE`；属性值 `"..."` → `HL_STR`。
- **无语言 / 未知语言（`lang == ""`）**：
  - 整块用 `HL_TERM`（柔和终端绿 `#89C98E`），视觉上和图二终端输出一致，一眼区分“有语法的代码”和“命令输出/日志”。

#### 1.3 数据结构（紧凑、易遍历）
```c
typedef struct _hl_span_t {
  uint32_t off;   /* 在整段 UTF-8 代码中的字节偏移 */
  uint32_t len;   /* 字节长度 */
  uint8_t kind;   /* hl_tok_kind_t */
} hl_span_t;

typedef struct _hl_line_t {
  uint32_t first; /* 本行第一个 span 在 spans[] 中的下标 */
  uint32_t count; /* 本行 span 个数 */
} hl_line_t;

typedef struct _hl_doc_t {
  char* text;        /* 经 fonts_sanitize 清洗后的 UTF-8 原文 */
  char lang[24];     /* 语言名（小写，供顶部标签显示） */
  hl_span_t* spans;
  uint32_t n_spans;
  hl_line_t* lines;
  uint32_t n_lines;
} hl_doc_t;
```
- 接口：`hl_doc_t* hl_parse(const char* text, const char* lang);`、`void hl_doc_free(hl_doc_t* doc);`、`color_t hl_color(uint8_t kind);`
- **注意内存安全**：所有 `TKMEM_REALLOC` 先接临时指针再判空；跨行状态（如 `in_block_comment`）在逐行扫描时传递；限制单块最大行数/token 数（如超出 4000 行则剩余行直接 `HL_PLAIN` 兜底，防止超长日志卡顿）。

---

### 步骤 2：`src/chat.c` 保存 `code_lang` 并接入自绘代码块控件

1. **`md_state_t` 增加 `char code_lang[32];`**：
   - 在 `md_enter_block` 的 `case MD_BLOCK_CODE:` 中：
     ```c
     MD_BLOCK_CODE_DETAIL* d = (MD_BLOCK_CODE_DETAIL*)detail;
     st->code_lang[0] = '\0';
     if (d != NULL && d->lang.text != NULL && d->lang.size > 0) {
       size_t n = d->lang.size < sizeof(st->code_lang) - 1 ? d->lang.size : sizeof(st->code_lang) - 1;
       memcpy(st->code_lang, d->lang.text, n);
       st->code_lang[n] = '\0';
     }
     ```
2. **自绘代码块控件 `code_view`（挂在 `well` 内）**：
   - 数据结构 `code_paint_ctx_t`：持有 `hl_doc_t* doc`、`char font_name[32]`、`int32_t base_font_size`、`int32_t line_gap`、`int32_t line_h`、`int32_t max_w`（用于超宽行自动软折行）。
   - **高度计算**：用 `font_manager_get_font` + `font_get_vmetrics` 按当前 `system_info()->font_scale`（含 `standard_font_size`）算精确单行高 `line_h = ascent - descent + scaled_line_gap`，并按 `avail` 估算/实测软折行后的总行数，设置 `code_view` 与 `well` 的高度。
   - **`EVT_PAINT` 回调 `on_code_paint(void* ctx, event_t* e)`**：
     - 从 `paint_event_t* pe = paint_event_cast(e);` 取 `canvas_t* c = pe->c;`；
     - 调用 `canvas_set_font(c, ctx->font_name, (font_size_t)ctx->base_font_size);`；
     - 仅绘制落入可见裁剪区（`c->clip_top`..`c->clip_bottom` 或控件矩形内）的行；
     - 对每行每个 `hl_span_t`：
       - 将该 span 的 UTF-8 转为 `wchar_t`（复用栈上 `wchar_t wbuf[256]`，超长分片画）；
       - `canvas_set_text_color(c, hl_color(sp->kind));`
       - 计算宽 `tw = canvas_measure_text(c, wbuf, wlen)`；若 `x + tw > max_w` 且 `x > 0` 则换行（`x = 0; y += line_h;`）；
       - `canvas_draw_text(c, wbuf, wlen, x, y);`、`x += tw;`。
   - **`EVT_DESTROY` 回调**：释放 `hl_doc_free(ctx->doc)` 和 `TKMEM_FREE(ctx)`。
3. **（可选加分）代码块顶部语言小标签**：
   - 当 `st->code_lang[0] != '\0'` 时，在 `well` 右上角放一个暗灰小 `label` 显示语言名（如 `c`、`bash`、`python`），与代码正文拉开层次。

---

### 步骤 3：顺手丰富 `default.xml` 行内代码配色（可选）

- [res/assets/default/raw/styles/default.xml](file:///d:/Work/piGui/res/assets/default/raw/styles/default.xml) 中 `t_md_code`：可从暖黄 `#E4C79B` 调为更有图二质感的品红 `#DF7DBB`（或保持暖金由用户定夺）。
- `t_code` 保持 `font_size="15"`（用户已验收），`code_view` 直接读取 `t_code` 的 `font_name` / `font_size` / `line_gap`，保证样式单一真相源。

---

## 三、编译与验收清单

1. **编译**：
   - `CMakeLists.txt` 添加 `src/highlight.c`，执行 `cmake --build build_ft --target pigui`，确认零告警、零错误。
2. **视觉验证（实跑截图）**：
   - 用 `tools/fakemd.js` + `tools/shot.ps1` 渲染包含以下 4 种代码块的测试消息并截图核对：
     1. ```` ```c ````：`#include <stdio.h>`、`int main(void)`、`printf("Hello, World!\n");`、`return 0;`、`// 注释`（验证紫红/青/蓝/绿/橙/灰多色高亮）。
     2. ```` ```bash ````：`git push --force-with-lease`、`gcc hello.c -o hello`（验证命令/参数/字符串分色）。
     3. ```` ```json ````：键名/字符串/数字/布尔分色。
     4. 无语言 ```` ``` ````：`Hello, World!` / `git log` 输出（验证柔和终端绿，不乱上色）。
3. **缩放与双后端验证**：
   - `PIGUI_SCALE=1.0` 和 `2.0` 下代码块字号、行高、外框高度均精确匹配无裁切；
   - 按 `Ctrl+=` / `Ctrl+-` 缩放流畅无泄漏；
   - `AWTK_BACKEND=soft`（软件渲染）与默认 `gl3`（GPU 渲染）下颜色一致正常。
4. **回归脚本**：
   - 跑现有回归测试（`test_sel_align` / `test_del_session` / `test_dlg_fit` / `test_lang`），确认无破坏。
