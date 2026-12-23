# 远端主机管理对话框：溢出与换行修正

## 问题（截图 `paste-20261223-121328-01.png`）

| 位置 | 现象 | 原因 |
| --- | --- | --- |
| 底部 `Copy agent command` 按钮 | 英文文案顶到/超出按钮左右边界 | 按钮固定 164px，英语正文约 170px，加内边距放不下 |
| 右侧 `lb_local_desc` | `devices.` 被折成 `de` / `vices.` | 只开 `line_wrap`，没开 `word_wrap` |
| 右侧 `lb_local_info` | `LAN` 被折成 `LA` / `N` | 同上 |
| 已保存主机行按钮 | `Start service` / 长翻译贴近或超出固定宽度 | Edit/Test/Delete=44、Start service=84 固定写死，未按文案实测 |
| 主机名/地址/状态 | 长文本可能压到右侧按钮 | 未设置 `ellipses`（仅状态行有） |

## 修正

- 底栏 4 个按钮在对话框打开后按实际文案宽（`widget_measure_text` + 左右内边距）流式重排；Close 仍固定在右下；空间不足时先收紧间距/内边距再等比收缩。
- 右侧两段说明标签加 `word_wrap="true"`，只在单词/词组边界换行，不再拆单词。
- 已保存主机行的按钮宽度按当前语言实际文案测量（Edit/Test/Delete 同一列宽，Start service 单独列宽），主机名/地址/状态加 `ellipses`。
- 所有尺寸走 `SC()`，文案按 `widget_measure_text` 实测，兼容 DPI/字号缩放与多语言。

## 验收

- 英文：`Copy agent command` 完整在按钮内，右侧说明按词换行（`devices.`、`LAN via mDNS.` 不拆词）；
- 德/法/俄等长文案：按钮自适应，互不挤压，主机信息不被截断；
- 对话框其它布局/交互不变。
