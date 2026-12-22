# 第三方组件与许可（portable 包 `pigui.exe` / `awtk.dll` / `awtk_be_gl3.dll` / `awtk_be_soft.dll` / `SDL2.dll` / `res/`）

piGui 自己写的代码：© 2026 MasterLivens，仓库 <https://github.com/MasterLivens/PiAwtkUI>。
下面这些是它用到的第三方东西，portable 包里都编在里面/带着走。

## 编进二进制里的

| 组件 | 版本 / 来源 | 许可 | 在哪里 |
| --- | --- | --- | --- |
| AWTK（本仓库 fork，含若干上游修复） | `third_party/awtk` → <https://github.com/MasterLivens/awtk> | Apache-2.0 | `awtk.dll`（内核）+ `awtk_be_gl3.dll` / `awtk_be_soft.dll`（渲染后端） |
| SDL2（AWTK 自带的那份） | `third_party/awtk/3rd/SDL` | zlib | `SDL2.dll` |
| FreeType | 2.13.3，`third_party/freetype`（`VER-2-13-3`） | FTL or Zlib（双许可） | 静态进 `awtk.dll` |
| HarfBuzz（文本排版） | `third_party/awtk/3rd/harfbuzz` | 老式 MIT/X11 | 静态进 `awtk.dll` |
| cJSON | `third_party/awtk/3rd/cjson` | MIT | 静态进 `awtk.dll` |
| nanovg_plus（GPU 后端的绘图层，OpenGL） | `third_party/awtk/3rd/nanovg_plus` | Apache-2.0（AWTK 内） | 静态进 `awtk_be_gl3.dll` |
| nanovg（软件渲染后端的绘图层） | `third_party/awtk/3rd/nanovg/base` | zlib（Mikko Mononen） | 静态进 `awtk_be_soft.dll` |
| AGGE（Anti-Grain Evolution，软件渲染后端的光栅化器） | `third_party/awtk/3rd/agge` | AWTK 随附；上游 https://github.com/zlgopen/agge （那份拷贝里没有 LICENSE 文件，用前请核对上游许可） | 静态进 `awtk_be_soft.dll` |
| glad（OpenGL 装载） | `third_party/awtk/3rd/glad` | MIT | 静态进 `awtk_be_gl3.dll` |
| md4c（Markdown 解析） | `third_party/md4c`，钉 `v0.6.0`（`7fc1815`）→ <https://github.com/mity/md4c> | MIT | 静态进 `pigui.exe` |

AWTK 里被本仓库改过并推 upstream 到 fork 的地方：CMake 暴露字体/排版开关与外部 FreeType、
`GLYPH_FMT_RGBA` 彩色字模（GPU 后端和内存 LCD 两条路都画）、FT loader 加 `FT_LOAD_NO_BITMAP`、
`line_parser` 死循环修复、给 SDL2 补 `-DUNICODE -D_UNICODE`（剪贴板中文）、
渲染后端插件化（`src/base/awtk_backend.*` + `src/backend/awtk_backend_be_*.c`）。

## 随包带的资源

| 资源 | 来源 | 许可 |
| --- | --- | --- |
| `res/assets/default/raw/fonts/default.ttf`、`default_full.ttf` | AWTK 自带（`third_party/awtk`） | Apache-2.0 |
| `res/assets/default/raw/fonts/twemoji.ttf` | Twemoji Mozilla（COLRv0 + CPAL），<https://github.com/mozilla/twemoji-colr> | 图形素材 **Twemoji © X Inc.，CC-BY 4.0** |
| `res/assets/default/raw/images/xx/rail_*.png` | Microsoft Fluent Emoji（3D PNG 裁切缩放），<https://github.com/microsoft/fluentui-emoji> | MIT |

用彩色 emoji 时请在你的项目里保留这条署名：`Twemoji © X Inc. (https://github.com/mozilla/twemoji-colr), licensed under CC-BY 4.0`。

## 故意不打包的东西

- **任何微软字体**（微软雅黑 `msyh.ttc` / `msyhbd.ttc`、Consolas、宋体、`seguiemj.ttf` 等）：
  按微软许可不能跟着分发。程序在运行时从 `C:/Windows/Fonts` 与
  `%LOCALAPPDATA%/Microsoft/Windows/Fonts` 里读它们，缺了就退到 AWTK 自带的 `default*.ttf`
  （功能不坏，只是标题不加粗、部分符号/emoji 不好看）。
- **pi 本体**：portable 包只有界面。程序会去 `~/.pi/agent`（`%USERPROFILE%\.pi\agent`）找
  pi 的启动脚本和会话目录；没装 pi 就是「已断开」。
