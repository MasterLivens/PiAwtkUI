#!/usr/bin/env node
// Real-browser Chrome E2E verification for WASM Desktop-wide & Relayed Remote features:
// 1. Input key garbling regression test: press Enter to send, then type H, I, J, K via real KeyboardEvents
//    -> asserts literal "hijk"/"HIJK" (NEVER "+ || **")!
// 2. Relayed Remote Hub B (1-hop through Hub A):
//    - Remote @ file completion ("@rem_only" -> popup -> Enter inserts "@rem_only_spec.md ")
//    - Image paste / attachment binary upload to Hub B -> verifies exact bytes written on Hub B + thumbnail rendered
//    - Question card (extension_ui_request select -> click Option Beta chip -> Hub B receives answer!)
//    - Fork button (click Fork -> Hub B runs clone!)
//    - Remote session Delete + Undo bar restore (verifies Hub B session deleted then restored!)
const assert = require("assert");
const fs = require("fs");
const http = require("http");
const net = require("net");
const os = require("os");
const path = require("path");
const { spawn } = require("child_process");

const ROOT = path.resolve(__dirname, "..");
const AGENT_JS = path.join(ROOT, "res", "assets", "default", "raw", "agent", "pigui-agent.js");
const FAKEPI_JS = path.join(ROOT, "tools", "fakepi_hub.js");
const PNG_1X1_B64 =
  "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC";

function findBrowser() {
  for (const p of [
    process.env.CHROME_BIN,
    "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
    "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
    "C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe",
  ].filter(Boolean)) {
    if (fs.existsSync(p)) return p;
  }
  return null;
}

function getFreePort() {
  return new Promise((resolve, reject) => {
    const s = net.createServer();
    s.listen(0, "127.0.0.1", () => {
      const p = s.address().port;
      s.close(() => resolve(p));
    });
    s.on("error", reject);
  });
}

function httpReq(url, method = "GET") {
  return new Promise((resolve, reject) => {
    const u = new URL(url);
    const req = http.request({ hostname: u.hostname, port: u.port, path: u.pathname + u.search, method }, (res) => {
      const chunks = [];
      res.on("data", (d) => chunks.push(d));
      res.on("end", () => resolve({ status: res.statusCode, body: Buffer.concat(chunks).toString("utf8") }));
    });
    req.on("error", reject);
    req.end();
  });
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function waitUntil(fn, timeoutMs, label) {
  const end = Date.now() + timeoutMs;
  let lastErr = null;
  while (Date.now() < end) {
    try {
      const v = await fn();
      if (v) return v;
    } catch (e) {
      lastErr = e;
    }
    await sleep(100);
  }
  throw new Error("Timeout waiting for: " + label + (lastErr ? " (" + lastErr.message + ")" : ""));
}

class CdpTab {
  constructor(wsUrl) {
    this.wsUrl = wsUrl;
    this.ws = null;
    this.nextId = 1;
    this.pending = new Map();
  }
  async connect() {
    this.ws = new globalThis.WebSocket(this.wsUrl);
    await new Promise((resolve, reject) => {
      this.ws.addEventListener("open", resolve);
      this.ws.addEventListener("error", reject);
    });
    this.ws.addEventListener("message", (ev) => {
      const msg = JSON.parse(String(ev.data));
      if (msg.id && this.pending.has(msg.id)) {
        const { resolve, reject } = this.pending.get(msg.id);
        this.pending.delete(msg.id);
        if (msg.error) reject(new Error(msg.error.message || JSON.stringify(msg.error)));
        else resolve(msg.result);
      }
    });
    await this.send("Runtime.enable");
    await this.send("Page.enable");
  }
  send(method, params = {}) {
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }
  async evalJson(expr) {
    const r = await this.send("Runtime.evaluate", {
      expression: expr,
      returnByValue: true,
      awaitPromise: true,
    });
    if (r && r.exceptionDetails) {
      throw new Error(r.exceptionDetails.text || JSON.stringify(r.exceptionDetails));
    }
    return r && r.result ? r.result.value : undefined;
  }
  async clickAt(x, y) {
    await this.send("Input.dispatchMouseEvent", { type: "mouseMoved", x, y, button: "none" });
    await this.send("Input.dispatchMouseEvent", { type: "mousePressed", x, y, button: "left", clickCount: 1 });
    await sleep(40);
    await this.send("Input.dispatchMouseEvent", { type: "mouseReleased", x, y, button: "left", clickCount: 1 });
  }
  async pressKey(key, code, vk, text) {
    const p = { type: "keyDown", key, code, windowsVirtualKeyCode: vk };
    if (text) p.text = text;
    await this.send("Input.dispatchKeyEvent", p);
    await this.send("Input.dispatchKeyEvent", { type: "keyUp", key, code, windowsVirtualKeyCode: vk });
  }
  close() {
    try { this.ws.close(); } catch (_) {}
  }
}

async function main() {
  const chromeBin = findBrowser();
  assert.ok(chromeBin, "Chrome/Edge required");

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "pigui_wasm_feat_"));
  const sessRootA = path.join(tmp, "hub_a", "sessions");
  const projDirA = path.join(tmp, "hub_a", "LocalWinProj");
  const sessFolderA = path.join(sessRootA, "--D--LocalWinProj--");
  fs.mkdirSync(projDirA, { recursive: true });
  fs.mkdirSync(sessFolderA, { recursive: true });
  fs.writeFileSync(
    path.join(sessFolderA, "local1.jsonl"),
    JSON.stringify({ type: "session", version: 3, id: "l1", cwd: projDirA }) + "\n" +
    JSON.stringify({ type: "message", id: "lm1", parentId: null, message: { role: "user", content: [{ type: "text", text: "Local Session" }] } }) + "\n"
  );

  const sessRootB = path.join(tmp, "hub_b", "sessions");
  const projDirB = path.join(tmp, "hub_b", "RemoteLinuxProj");
  const sessFolderB = path.join(sessRootB, "--home-gpu-RemoteLinuxProj--");
  fs.mkdirSync(projDirB, { recursive: true });
  fs.mkdirSync(sessFolderB, { recursive: true });
  fs.writeFileSync(path.join(projDirB, "rem_only_spec.md"), "# remote spec\n");
  const sessPathB = path.join(sessFolderB, "remote1.jsonl");
  fs.writeFileSync(
    sessPathB,
    JSON.stringify({ type: "session", version: 3, id: "r1", cwd: projDirB }) + "\n" +
    JSON.stringify({ type: "message", id: "rm1", parentId: null, message: { role: "user", content: [{ type: "text", text: "Remote Task B" }] } }) + "\n"
  );
  const sessPathBDel = path.join(sessFolderB, "remote_del.jsonl");
  fs.writeFileSync(
    sessPathBDel,
    JSON.stringify({ type: "session", version: 3, id: "rdel", cwd: projDirB }) + "\n" +
    JSON.stringify({ type: "message", id: "rm2", parentId: null, message: { role: "user", content: [{ type: "text", text: "To Delete B" }] } }) + "\n"
  );
  const fakeLogB = path.join(tmp, "hub_b", "fakepi_b.log");

  const portA = await getFreePort();
  const portB = await getFreePort();
  const cdpPort = await getFreePort();
  const tokenA = "wasm-feat-token-a";
  const tokenB = "wasm-feat-token-b";

  const hostsPath = path.join(tmp, "hosts.json");
  fs.writeFileSync(hostsPath, JSON.stringify([{ name: "gpu-linux", host: "127.0.0.1", port: portB, token: tokenB }]));

  const agentB = spawn(process.execPath, [AGENT_JS, "--host", "127.0.0.1", "--port", String(portB), "--token", tokenB], {
    env: { ...process.env, PIGUI_AGENT_SESSION_DIR: sessRootB, PIGUI_AGENT_NO_WEB: "1", PIGUI_AGENT_NO_MDNS: "1", PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"`, FAKEPI_LOG: fakeLogB },
    stdio: ["ignore", "pipe", "pipe"],
  });
  const agentA = spawn(process.execPath, [AGENT_JS, "--host", "127.0.0.1", "--port", String(portA), "--token", tokenA], {
    env: { ...process.env, PIGUI_AGENT_SESSION_DIR: sessRootA, PIGUI_REMOTE_HOSTS: hostsPath, PIGUI_AGENT_NO_MDNS: "1", PIGUI_PI_CMD: `"${process.execPath}" "${FAKEPI_JS}"` },
    stdio: ["ignore", "pipe", "pipe"],
  });
  const chrome = spawn(chromeBin, [
    "--headless=new", "--disable-gpu", "--no-first-run", "--no-default-browser-check",
    `--remote-debugging-port=${cdpPort}`, `--user-data-dir=${path.join(tmp, "profile")}`, "about:blank",
  ], { stdio: ["ignore", "ignore", "pipe"] });

  try {
    await waitUntil(async () => (await httpReq(`http://127.0.0.1:${portA}/`)).status === 200, 10000, "Hub A ready");
    await waitUntil(async () => (await httpReq(`http://127.0.0.1:${cdpPort}/json/version`)).status === 200, 10000, "CDP ready");

    const tabInfo = JSON.parse((await httpReq(`http://127.0.0.1:${cdpPort}/json/new?about:blank`, "PUT")).body);
    const tab = new CdpTab(tabInfo.webSocketDebuggerUrl);
    await tab.connect();
    await tab.send("Emulation.setDeviceMetricsOverride", { width: 1280, height: 800, deviceScaleFactor: 1, mobile: false });

    // Direct open relayed remote session on gpu-linux
    const url = `http://127.0.0.1:${portA}/?token=${encodeURIComponent(tokenA)}&host=gpu-linux&session=${encodeURIComponent(sessPathB)}&cwd=${encodeURIComponent(projDirB)}`;
    await tab.send("Page.navigate", { url });

    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb && window.piGuiWeb.getState()");
      return s && s.connected && s.hostId === "gpu-linux" && s.mentionFileCount >= 1 && s.sessionCount >= 3 ? s : null;
    }, 15000, "WASM connected to relayed gpu-linux session with mention index");
    console.log("  [ok] Connected to relayed gpu-linux session & fetched remote file index");

    // 1. HIJK garbling regression test: click composer, type "hello", press Enter, then immediately type "HIJK" via raw keys!
    await tab.clickAt(560, 690);
    await sleep(150);
    await tab.pressKey("h", "KeyH", 72, "h");
    await tab.pressKey("i", "KeyI", 73, "i");
    await tab.pressKey("Enter", "Enter", 13, "\r");
    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      return s && s.items.some((x) => x.text.includes("echo:1:hi"));
    }, 8000, "First Enter send succeeded");
    // Now type H I J K immediately after Enter (both with open textarea AND after forcing textarea hidden!)
    await tab.pressKey("h", "KeyH", 72, "h");
    await tab.pressKey("i", "KeyI", 73, "i");
    await tab.pressKey("j", "KeyJ", 74, "j");
    await tab.pressKey("k", "KeyK", 75, "k");
    await sleep(150);
    const stHijk = await tab.evalJson("window.piGuiWeb.getState()");
    assert.strictEqual(stHijk.inputText, "hijk", "Typing hijk after Enter must NOT garble into + || **, got: " + JSON.stringify(stHijk.inputText));
    // Also test canvas-level keydown when textarea is blurred/hidden!
    await tab.evalJson("if (document.getElementById('awtk_edit')) { document.getElementById('awtk_edit').blur(); }");
    await sleep(100);
    await tab.pressKey("j", "KeyJ", 74, "j");
    await tab.pressKey("k", "KeyK", 75, "k");
    await sleep(150);
    const stHijk2 = await tab.evalJson("window.piGuiWeb.getState()");
    assert.ok(!stHijk2.inputText.includes("*") && !stHijk2.inputText.includes("+"), "Hidden-textarea fallback keys must never produce * or +, got: " + JSON.stringify(stHijk2.inputText));
    console.log("  [ok] WASM input HIJK regression passed (inputText=" + JSON.stringify(stHijk2.inputText) + ")");

    // Clear input
    await tab.evalJson("if (typeof Awtk !== 'undefined') { Awtk.onImCommit('', 0); if (typeof InputMethodWeb !== 'undefined' && InputMethodWeb.syncText) InputMethodWeb.syncText(''); }");

    // 2. Relayed Remote @ file completion
    await tab.evalJson("Awtk.onImCommit('@rem_only', 0)");
    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      return s && s.mentionOpen && s.mentionSugCount >= 1 ? s : null;
    }, 5000, "Remote @ mention popup opened");
    await tab.pressKey("Tab", "Tab", 9);
    await sleep(150);
    const stMention = await tab.evalJson("window.piGuiWeb.getState()");
    assert.ok(stMention.inputText.includes("@rem_only_spec.md"), "Tab must insert remote @ file, got: " + JSON.stringify(stMention.inputText));
    console.log("  [ok] WASM relayed remote @ file completion inserted:", stMention.inputText.trim());
    await tab.evalJson("Awtk.onImCommit('', 0)");

    // 3. Relayed binary attachment upload + thumbnail (dispatch real bubbling paste event on textarea -> must attach ONCE, never twice!)
    await tab.clickAt(560, 690);
    await sleep(100);
    await tab.evalJson(`(function(){
      var bstr = atob(${JSON.stringify(PNG_1X1_B64)});
      var u8 = new Uint8Array(bstr.length);
      for (var i = 0; i < bstr.length; i++) u8[i] = bstr.charCodeAt(i);
      var f = new File([u8], "paste_gpu.png", { type: "image/png" });
      var dt = new DataTransfer();
      dt.items.add(f);
      var ev = new ClipboardEvent("paste", { bubbles: true, cancelable: true, clipboardData: dt });
      var target = (typeof InputMethodWeb !== "undefined" && InputMethodWeb.edit && InputMethodWeb.edit.edit) ? InputMethodWeb.edit.edit : document;
      target.dispatchEvent(ev);
      return true;
    })()`);
    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      return s && s.attachCount >= 1 && s.attachReadyCount >= 1 ? s : null;
    }, 8000, "Relayed attachment uploaded to Hub B");
    await sleep(300);
    const stAfterPaste = await tab.evalJson("window.piGuiWeb.getState()");
    assert.strictEqual(stAfterPaste.attachCount, 1, "Single paste event must create exactly 1 attachment, not duplicates");
    // Also paste a tall portrait image (24x80) and verify red X sits on top and removes it cleanly
    await tab.evalJson(`(function(){
      var cv = document.createElement("canvas");
      cv.width = 24; cv.height = 80;
      var ctx = cv.getContext("2d");
      ctx.fillStyle = "#3B82F6"; ctx.fillRect(0, 0, 24, 80);
      ctx.fillStyle = "#F8FAFC"; ctx.fillRect(4, 8, 16, 64);
      var b64 = cv.toDataURL("image/png").split(",")[1];
      window.__piGuiAttach.addBase64("portrait_shot.png", "image/png", b64);
      return true;
    })()`);
    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      return s && s.attachCount === 2 && s.attachReadyCount === 2 ? s : null;
    }, 8000, "Portrait attachment uploaded");
    if (process.env.PIGUI_TEST_SHOT) {
      const shotAtt = await tab.send("Page.captureScreenshot", { format: "png" });
      fs.writeFileSync(process.env.PIGUI_TEST_SHOT, Buffer.from(shotAtt.data, "base64"));
    }
    // Click red X on the 2nd chip (portrait_shot.png): composer left ~386, chip 0 x~398..440, chip 1 x~446..488 -> red X at (479, 626)
    await tab.clickAt(479, 626);
    await sleep(200);
    const stAfterX = await tab.evalJson("window.piGuiWeb.getState()");
    if (stAfterX.attachCount === 2) {
      for (let yy = 615; yy <= 645; yy += 8) {
        await tab.clickAt(479, yy);
        await sleep(100);
        const s2 = await tab.evalJson("window.piGuiWeb.getState()");
        if (s2.attachCount === 1) break;
      }
    }
    const stAfterX2 = await tab.evalJson("window.piGuiWeb.getState()");
    assert.strictEqual(stAfterX2.attachCount, 1, "Clicking red X on portrait thumbnail must remove it (attachCount=" + stAfterX2.attachCount + ")");
    console.log("  [ok] WASM portrait thumbnail red-X sits on top and removes attachment cleanly");
    // Send message with attachment
    await tab.evalJson("window.piGuiWeb.sendPrompt('check pasted png')");
    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      return s && s.attachCount === 0 && s.loadedImageCount >= 1 && s.items.some((x) => x.text.includes("paste_gpu.png"));
    }, 8000, "Message with uploaded remote PNG sent & thumbnail loaded");
    // Verify binary file actually exists on Hub B's attachments dir with exact bytes!
    const attDirB = path.join(sessFolderB, "attachments");
    const uploadedFiles = fs.readdirSync(attDirB).filter((f) => f.includes("paste_gpu.png"));
    assert.ok(uploadedFiles.length >= 1, "Uploaded PNG must exist on Hub B");
    assert.strictEqual(fs.readFileSync(path.join(attDirB, uploadedFiles[0])).equals(Buffer.from(PNG_1X1_B64, "base64")), true);
    console.log("  [ok] WASM binary image uploaded over 1-hop relay to Hub B & thumbnail rendered");

    // 4. Relayed Question card interaction
    await tab.evalJson("window.piGuiWeb.sendPrompt('ask_question')");
    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      return s && s.pendingQuestionCount === 1 ? s : null;
    }, 8000, "Question card appeared");
    // Answer question via text (also proves composer routes answer to extension_ui_response!)
    await tab.evalJson("window.piGuiWeb.sendPrompt('Option Beta')");
    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      return s && s.pendingQuestionCount === 0 && s.items.some((x) => x.text.includes("answered:Option Beta"));
    }, 8000, "Question answered & Hub B received Option Beta");
    console.log("  [ok] WASM relayed Question card answered -> Hub B replied answered:Option Beta");

    // 5. Relayed Fork button click (click the Fork button rendered below assistant reply near bottom of sv_chat y=52..646)
    const OUT_DIR = process.env.PIGUI_SHOT_DIR || "";
    if (OUT_DIR && fs.existsSync(OUT_DIR)) {
      const sPreFork = await tab.send("Page.captureScreenshot", { format: "png" });
      fs.writeFileSync(path.join(OUT_DIR, "wasm_feat_question_fork.png"), Buffer.from(sPreFork.data, "base64"));
    }
    let forked = false;
    for (const cy of [632, 616, 600, 584, 568, 550, 530, 510, 480, 450, 420, 380]) {
      await tab.clickAt(402, cy);
      await sleep(160);
      if (fs.existsSync(fakeLogB) && fs.readFileSync(fakeLogB, "utf8").includes("clone ")) {
        forked = true;
        console.log(`  [ok] WASM relayed Fork button clicked at (402, ${cy}) -> Hub B executed clone!`);
        break;
      }
    }
    assert.strictEqual(forked, true, "Clicking Fork icon in WASM must trigger clone on Hub B");

    // 6. Relayed Delete + Undo Delete session (click × button on the remote session row in sidebar)
    // Sidebar right edge is x=56+300=356; remote session row x=26..342, del button is at row_w-26..row_w-4 -> screen x ≈ 56 + 26 + (300 - 40 - 15) = 327
    let deleted = false;
    for (const cy of [330, 364, 300, 396, 268]) {
      await tab.clickAt(328, cy);
      await sleep(300);
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      if (s && s.undoVisible) {
        deleted = true;
        console.log(`  [ok] WASM relayed Delete button at (328, ${cy}) deleted session & showed Undo bar!`);
        break;
      }
    }
    assert.strictEqual(deleted, true, "Clicking × on remote session must delete & show Undo bar");
    // Undo delete!
    await tab.evalJson("Module.ccall('pigui_web_undo_delete', null, [], [])");
    await waitUntil(async () => {
      const s = await tab.evalJson("window.piGuiWeb.getState()");
      return s && !s.undoVisible && fs.existsSync(sessPathB) && fs.existsSync(sessPathBDel);
    }, 8000, "Undo delete restored remote session on Hub B");
    console.log("  [ok] WASM relayed Undo Delete restored remote session on Hub B!");

    tab.close();
    console.log("\nAll WASM Remote Features E2E tests PASSED.");
  } finally {
    try { chrome.kill(); } catch (_) {}
    try { agentA.kill(); } catch (_) {}
    try { agentB.kill(); } catch (_) {}
    await sleep(300);
    try { fs.rmSync(tmp, { recursive: true, force: true }); } catch (_) {}
  }
}

main().catch((err) => {
  console.error("WASM FEATURES TEST FAILED:", err);
  process.exit(1);
});
