<p align="center">
  <img src="docs/logo.png" alt="piGui Logo — ultraleichter nativer C-Desktop & WASM-Workspace für den pi Coding Agent" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>Der ~6 MB native C-Desktop &amp; &lt;1 MB WASM Multi-Device-Workspace für den <a href="https://pi.dev">pi</a> Coding Agent.</strong><br/>
  Kein Electron. Keine aufgeblähte Browser-Runtime. Ende-zu-Ende-verschlüsselte Echtzeit-Synchronisation zwischen Desktop, Remote-Linux/GPU-Servern und mobilen Browsern.
</p>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-CN.md">简体中文</a> ·
  <a href="README.ja.md">日本語</a> ·
  <a href="README.ko.md">한국어</a> ·
  <strong>Deutsch</strong> ·
  <a href="README.fr.md">Français</a> ·
  <a href="README.es.md">Español</a> ·
  <a href="README.ru.md">Русский</a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/github/v/release/MasterLivens/PiAwtkUI?label=Latest%20Release&color=2ea44f" alt="Latest Release" /></a>
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS%20%7C%20WASM-blue" alt="Platforms: Windows, Linux, macOS, WASM" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="License: MIT" /></a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>⬇️ Neuestes Release herunterladen</strong></a> ·
  <a href="#schnellstart-in-60-sekunden"><strong>⚡ Schnellstart</strong></a> ·
  <a href="#multi-device--remote-sync"><strong>📱 Multi-Device-Sync</strong></a>
</p>

---

![piGui Desktop-Workspace — Carbon-Slate Dark UI mit Markdown, Syntax-Highlighting und klappbaren Denk-/Tool-Spuren](docs/screenshot-desktop.png)

## Warum Entwickler zu piGui wechseln

Die meisten KI-Coding-GUIs liefern einen kompletten Chromium-Browser mit, nur um ein Chat-Fenster zu zeichnen – und verbrauchen hunderte Megabyte RAM noch vor dem ersten Prompt. Reine Terminal-Sessions machen dagegen parallele Projekte, Screenshots und Remote-Server unnötig mühsam.

**piGui bietet einen echten nativen Workspace in ~6 MB**, geschrieben in reinem C auf Basis von [AWTK](https://github.com/MasterLivens/awtk) – inklusive eines **&lt;1 MB WebAssembly-Clients**, um deinen Desktop und entfernte Linux/GPU-Maschinen direkt vom Smartphone oder jedem Browser im LAN zu steuern.

| | Terminal-CLI (`pi`) | Typische Electron-GUI | **piGui (Pure C + WASM)** |
| --- | --- | --- | --- |
| **Downloadgröße** | Schlanke CLI | 100–300+ MB | **~6 MB portabler Desktop / &lt;1 MB WASM** |
| **Eingebetteter Browser** | Keiner | Chromium + Node | **Keiner** |
| **Ohne GPU / RDP / VM** | Nur Terminal | Oft langsam oder fehlerhaft | **Auto-Fallback OpenGL → Software in einer Datei** |
| **Parallele Sessions** | Manuelle Tabs | Hoher Speicher pro Fenster | **Hintergrund-Worker, nahtlos wechseln &amp; Warteschlange** |
| **Remote &amp; Mobile** | SSH + tmux | Meist nur lokal | **Verschlüsselter WebSocket-Hub (AES-256-GCM) + QR-Code + 1-Hop-Relay** |
| **Integrierte Sprachen** | Englisch | 1–2 | **8 Sprachen direkt an Bord** |

---

## Einblicke in die neue Oberfläche

<table>
  <tr>
    <td width="50%">
      <strong>🌐 &lt;1 MB WASM Web- &amp; Mobile-Client</strong><br/>
      Responsives Desktop- &amp; Mobile-Layout, Live-Streaming, Remote-<code>@</code>-Dateivervollständigung, Bilduploads, Fork und Erweiterungs-Rückfragen direkt im Browser.
      <br/><br/>
      <img src="docs/screenshot-web.png" alt="piGui WASM Web-Client" />
    </td>
    <td width="50%">
      <strong>🖥️ Remote-Hosts, mDNS-Erkennung &amp; QR-Pairing</strong><br/>
      Verwalte Linux/macOS/Windows-Hosts, finde LAN-Agenten per mDNS oder starte den optionalen lokalen Dienst und scanne den QR-Code am Smartphone.
      <br/><br/>
      <img src="docs/screenshot-remote.png" alt="piGui Remote-Hosts Dialog" />
    </td>
  </tr>
</table>

<details>
  <summary><strong>Weitere Screenshots (Aufgeräumter Startzustand)</strong></summary>
  <br/>
  <p align="center">
    <img src="docs/screenshot-empty.png" alt="piGui Startbildschirm" />
  </p>
</details>

---

## Highlights für den Entwickleralltag

- **Nativer C-Speed ohne Ballast**: ~6 MB portables Windows-ZIP (plus `.tar.gz` / `.deb` für Linux &amp; macOS), automatisches GPU → Software-Fallback, gestochen scharf auf 1080p, 2K und 4K (HiDPI + `Ctrl+=`/`-`/`0`).
- **Multi-Device &amp; Remote-Sync**: RFC6455 WebSocket + `PIGUI2` HMAC-Authentifizierung + `AES-256-GCM`-Verschlüsselung. Der lokale Dienst startet niemals ungefragt im Hintergrund; per QR-Code (`#token=` im URL-Fragment) und **1-Hop-Relay** verwaltest du lokale und entfernte Hosts aus einem einzigen Client.
- **Unterbrechungsfreier Workflow**: Laufende Turns arbeiten im Hintergrund weiter; Folge-Prompts reihen sich sauber ein; `@`-Dateivorschläge funktionieren auch auf Remote-Maschinen; `Ctrl+V` lädt Screenshots direkt hoch; Papierkorb mit 10-Sekunden-Undo (`Ctrl+Z`), Bestätigungsdialog auf `Del` und Erkennung beschädigter `.jsonl`-Dateien.
- **8 UI-Sprachen &amp; Farb-Emoji**: Deutsch, English, 简体中文, 日本語, 한국어, Français, Español und Русский.

---

## Schnellstart in 60 Sekunden

Keine Vorinstallation nötig: Fehlen `pi` oder Node.js, öffnet sich piGui trotzdem und führt dich per Klick durch die Einrichtung.

1. Aktuelles Paket unter [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest) laden und entpacken.
2. `pigui.exe` (Windows) oder `./pigui` (Linux / macOS) starten.
3. Projektordner in der Seitenleiste wählen oder direkt per Terminal öffnen:

```sh
./pigui ~/src/my-project
./pigui ~/src/my-project --send "Fasse den letzten git diff zusammen"
```

### Smartphone in 10 Sekunden koppeln
In der linken Leiste **Remote-Hosts** öffnen → **Lokalen Dienst starten** → **QR-Code** scannen – fertig.

---

## Entstehungsgeschichte: Von 0 bis `v0.0.8` mit `qwen3.8-flash-next-iq3_s`

piGui begann als Experiment, eine vollwertige, Electron-freie C-Desktop-App mit einem KI-Coding-Assistenten von Grund auf zu bauen.

Vom ersten Commit bis einschließlich **`v0.0.8`** entstanden Interaktionsdesign, reiner C-Code, Crash-Analysen, 8-Sprachen-Lokalisierung, Tests und Dokumentation vollständig mit **`qwen3.8-flash-next-iq3_s`**. Nach dem Erreichen eines stabilen plattformübergreifenden Releases bei `v0.0.8` hat **`qwen3.8-flash-next-iq3_s` seine Mission erfüllt und sich verdient in den Ruhestand verabschiedet**; spätere Versionen bauten auf diesem Fundament die heutige Carbon-Slate-Oberfläche, den verschlüsselten Session-Hub und den &lt;1 MB WASM-Client auf.

---

## Selbst bauen &amp; Lizenz

C + [AWTK](https://github.com/MasterLivens/awtk) + FreeType + HarfBuzz + md4c + Emscripten (WASM).

Dokumentation: [Building](docs/BUILDING.md) · [Internals](docs/INTERNALS.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Third-Party Notices](THIRD-PARTY.md).

Veröffentlicht unter der [MIT-Lizenz](LICENSE). Copyright © 2026 MasterLivens.
