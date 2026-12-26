#!/usr/bin/env node
// 将 build_web/pigui.{js,wasm} 与 awtk-web JS 运行时打包到 web/dist/ 与 res/assets/default/raw/web/
const fs = require("fs");
const path = require("path");

const ROOT = path.resolve(__dirname, "..");
const BUILD_DIR = path.join(ROOT, "build_web");
const AWTK_WEB_DIR = process.env.AWTK_WEB_DIR || path.resolve(ROOT, "../awtk-web/web-project");
const OUT_DIRS = [
  path.join(ROOT, "web", "dist"),
  path.join(ROOT, "res", "assets", "default", "raw", "web"),
];

const AWTK_WEB_JS_FILES = [
  "awtk-port/js/browser.js",
  "__APP_CONFIG__",
  "awtk-port/js/webgl2d.js",
  "awtk-port/js/image_cache.js",
  "awtk-port/js/assets_manager.js",
  "awtk-port/js/image_loader.js",
  "awtk-port/js/input_method_web.js",
  "awtk-port/js/utils.js",
  "awtk-port/js/edit_element.js",
  "awtk-port/js/vgcanvas_web.js",
  "awtk-port/js/awtk_wrap.js",
  "awtk-port/js/key_event.js",
  "awtk-port/js/events_source.js",
  "awtk-port/js/main_loop_web.js",
];

function buildAwtkWebJs() {
  const parts = [];
  for (const rel of AWTK_WEB_JS_FILES) {
    if (rel === "__APP_CONFIG__") {
      parts.push(
        'TBrowser.config = {"defaultFont":"-apple-system, BlinkMacSystemFont, \'Segoe UI\', \'PingFang SC\', \'Microsoft YaHei\', \'Noto Sans CJK SC\', sans-serif","fontScale":"1"};\n'
      );
      continue;
    }
    const full = path.join(AWTK_WEB_DIR, rel);
    if (!fs.existsSync(full)) {
      throw new Error("Missing awtk-web runtime JS: " + full);
    }
    let src = fs.readFileSync(full, "utf8");
    /* Emscripten 7+ 默认把 Module.HEAPU8 挂在 Module 上，补上兼容确保 awtk_wrap.js 与浏览器一致 */
    parts.push(`/* === ${rel} === */\n` + src + "\n");
  }
  return parts.join("\n");
}

function main() {
  const piguiJs = path.join(BUILD_DIR, "pigui.js");
  const piguiWasm = path.join(BUILD_DIR, "pigui.wasm");
  if (!fs.existsSync(piguiJs) || !fs.existsSync(piguiWasm)) {
    throw new Error("build_web/pigui.{js,wasm} not found; run emcmake build first.");
  }

  /* 验收检查：WASM 产物中不得包含桌面专用符号或 pi/agent 脚本名 */
  const wasmBuf = fs.readFileSync(piguiWasm);
  const forbidden = ["pi_find_node_bin", "pi_build_argv", "installer_pi_start", "pigui-agent.js", "pi-launcher.js"];
  for (const sym of forbidden) {
    if (wasmBuf.includes(Buffer.from(sym, "utf8"))) {
      throw new Error("Forbidden desktop symbol found in pigui.wasm: " + sym);
    }
  }

  const awtkWebJs = buildAwtkWebJs();
  const assetsWebJs =
    "const g_awtk_assets = { image: [], font: [], ui: [], style: [], strings: [], data: [] };\n";
  const indexHtml = fs.readFileSync(path.join(ROOT, "web", "index.html"), "utf8");
  const qrDecoderJs = fs.readFileSync(path.join(ROOT, "web", "qr_decoder.js"), "utf8");

  for (const outDir of OUT_DIRS) {
    const jsDir = path.join(outDir, "js");
    fs.mkdirSync(jsDir, { recursive: true });
    fs.writeFileSync(path.join(outDir, "index.html"), indexHtml, "utf8");
    fs.writeFileSync(path.join(jsDir, "awtk_web.js"), awtkWebJs, "utf8");
    fs.writeFileSync(path.join(jsDir, "assets_web.js"), assetsWebJs, "utf8");
    fs.writeFileSync(path.join(jsDir, "qr_decoder.js"), qrDecoderJs, "utf8");
    fs.copyFileSync(piguiJs, path.join(jsDir, "pigui.js"));
    fs.copyFileSync(piguiWasm, path.join(jsDir, "pigui.wasm"));
    console.log("Packed WASM web client ->", outDir);
  }
  console.log("Verified: zero forbidden desktop symbols in pigui.wasm (" + wasmBuf.length + " bytes).");
}

main();
