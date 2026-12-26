#!/usr/bin/env node
// 将 res/assets/default/raw/styles/default.xml 转成 C 字节数组，供 WASM 内嵌主题样式（零外部 HTTP 依赖）
const fs = require("fs");
const path = require("path");

const ROOT = path.resolve(__dirname, "..");
const SRC_XML = path.join(ROOT, "res", "assets", "default", "raw", "styles", "default.xml");
const OUT_INC = process.argv[2] || path.join(ROOT, "build_web", "default_style_xml.inc");

const raw = fs.readFileSync(SRC_XML);
fs.mkdirSync(path.dirname(OUT_INC), { recursive: true });

const lines = [];
lines.push("/* Auto-generated from res/assets/default/raw/styles/default.xml */");
lines.push("static const unsigned char g_pigui_default_style_xml[] = {");
for (let i = 0; i < raw.length; i += 16) {
  const slice = raw.subarray(i, Math.min(i + 16, raw.length));
  lines.push("  " + Array.from(slice).join(",") + ",");
}
lines.push("  0");
lines.push("};");
lines.push("");

fs.writeFileSync(OUT_INC, lines.join("\n"), "utf8");
console.log(`Generated ${OUT_INC} (${raw.length} bytes)`);
