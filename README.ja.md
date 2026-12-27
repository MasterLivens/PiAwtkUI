<p align="center">
  <img src="docs/logo.png" alt="piGui ロゴ — pi コーディングエージェント向け軽量ネイティブ C デスクトップ & WASM クライアント" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong><a href="https://pi.dev">pi</a> コーディングエージェントのための約 6 MB ネイティブ C デスクトップ &amp; 1 MB 未満の WASM マルチデバイスワークスペース。</strong><br/>
  Electron 不使用。肥大なブラウザランタイムなし。デスクトップ・リモート Linux/GPU サーバー・スマホブラウザを暗号化リアルタイム同期。
</p>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-CN.md">简体中文</a> ·
  <strong>日本語</strong> ·
  <a href="README.ko.md">한국어</a> ·
  <a href="README.de.md">Deutsch</a> ·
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
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>⬇️ 最新リリースをダウンロード</strong></a> ·
  <a href="#60-秒クイックスタート"><strong>⚡ 60 秒クイックスタート</strong></a> ·
  <a href="#マルチデバイスリモート同期"><strong>📱 マルチデバイス同期</strong></a>
</p>

---

![piGui デスクトップワークスペース — Carbon-Slate ダーク UI、シンタックスハイライト、思考・ツール履歴の折りたたみ](docs/screenshot-desktop.png)

## なぜ piGui なのか

一般的な AI コーディング GUI はチャット画面を表示するためだけに Chromium 全体を同梱し、最初のプロンプトを打つ前から数百 MB のメモリを消費します。一方、ターミナル CLI だけでは複数プロジェクトの並行作業、スクリーンショット添付、リモートサーバー操作が煩雑になります。

**piGui は純粋な C と [AWTK](https://github.com/MasterLivens/awtk) で作られた約 6 MB のネイティブデスクトップアプリ**に加え、**1 MB 未満の WebAssembly クライアント**を内蔵。PC でもスマホでも、ローカルとリモート Linux/GPU ホストを一つの快適なダーク UI から操作できます。

| | ターミナル CLI (`pi`) | 一般的な Electron GUI | **piGui (Pure C + WASM)** |
| --- | --- | --- | --- |
| **配布サイズ** | 軽量 CLI | 100–300+ MB | **ポータブルデスクトップ約 6 MB / WASM &lt;1 MB** |
| **同梱ブラウザ** | なし | Chromium + Node | **なし** |
| **GPU なし / RDP / VM 環境** | テキストのみ | 描画崩れ・重い場合あり | **1 バイナリで OpenGL → ソフトウェア描画へ自動切替** |
| **並行セッション** | タブ手動切替 | ウィンドウ毎に高負荷 | **実行中ターンを止めずにバックグラウンド継続 &amp; 自動キュー** |
| **リモート &amp; モバイル操作** | SSH + tmux | デスクトップ限定が多い | **暗号化 WebSocket Hub (AES-256-GCM) + QR ペアリング + 1 ホップ中継** |
| **対応言語** | 英語 | 1–2 言語 | **8 言語標準搭載** |

---

## 新しい UI プレビュー

<table>
  <tr>
    <td width="50%">
      <strong>🌐 1 MB 未満の WASM Web / モバイルクライアント</strong><br/>
      デスクトップ幅とスマホ幅の両方にレスポンシブ対応。リアルタイム同期、リモート <code>@</code> ファイル補完、画像アップロード、Fork、拡張質問カードに対応。
      <br/><br/>
      <img src="docs/screenshot-web.png" alt="piGui WASM Web クライアント" />
    </td>
    <td width="50%">
      <strong>🖥️ リモートホスト管理・mDNS 自動検出・QR ペアリング</strong><br/>
      保存した Linux/macOS/Windows ホストの一元管理、LAN 内 mDNS 検出、オプトインのローカルサービス起動と QR コード接続。
      <br/><br/>
      <img src="docs/screenshot-remote.png" alt="piGui リモートホスト管理ダイアログ" />
    </td>
  </tr>
</table>

<details>
  <summary><strong>その他のスクリーンショット（クリーンな初期画面）</strong></summary>
  <br/>
  <p align="center">
    <img src="docs/screenshot-empty.png" alt="piGui 初期画面" />
  </p>
</details>

---

## 毎日の開発を支える主な機能

### ⚡ 純 C ネイティブの軽快さ
- **Windows ポータブル版は約 6 MB**（Linux `.tar.gz` / `.deb`、macOS `.tar.gz` も提供）。解凍するだけですぐ起動し、黒いコンソール画面も一瞬たりとも表示されません。
- **GPU なし環境でも確実に動作**：OpenGL が使えない RDP や VM では自動的にソフトウェアレンダラーへフォールバック。
- **2K / 4K 高 DPI 対応**：モニター DPI と OS テキスト拡大率に追従し、`Ctrl+=` / `Ctrl+-` / `Ctrl+0` でいつでもズーム調整可能。

### 📱 マルチデバイス・リモート同期
- **エンドツーエンド暗号化 Session Hub (`pigui-agent.js`)**：RFC6455 WebSocket + `PIGUI2` HMAC 相互認証 + `AES-256-GCM` 暗号化。平文接続および空トークンは起動時に拒否されます。
- **ローカルサービスはデフォルト停止（オプトイン）**：必要な時だけ起動し、URL フラグメント（`#token=`）を使った QR コードで安全にスマホとペアリング。
- **1 ホップ中継で複数マシンを一括管理**：デスクトップ Hub に接続するだけで、ローカルプロジェクトと登録済みリモート Linux/GPU サーバーの両方をスマホや別 PC から操作できます。
- **1 セッション 1 `pi` プロセスをリアルタイム共有**：再接続時は `fromSeq` で取りこぼしイベントを自動補完。思考ブロックの開閉状態はデバイスごとに独立保持されます。

### 🧠 コーディングエージェントに特化した操作性
- **作業を止めないバックグラウンド実行**：応答生成中でも別セッションへ自由に移動でき、完了時に通知。生成中の追加入力は自動でキューに入ります。
- **エンジニア向け Markdown 表示**：見出し、テーブル、コピーボタン付きシンタックスハイライトコードブロック、インラインコード、`Process`（思考＋ツール呼び出し）の自動折りたたみ。
- **`@` ファイル補完 &amp; 添付**：ローカル・リモート問わず `@` でプロジェクトファイルを補完。ドラッグ＆ドロップや `Ctrl+V` スクリーンショット貼り付けにも対応。
- **安全なセッション管理**：任意ターンからの Fork、名前変更（`F2`）、ファイル保持のままプロセス停止、10 秒間取り消し可能なゴミ箱削除（`Ctrl+Z`）、破損 `.jsonl` の自動検出と誤操作防止。
- **8 言語 UI &amp; カラー絵文字**：日本語、English、简体中文、한국어、Deutsch、Français、Español、Русский を標準搭載。

---

## 60 秒クイックスタート

`pi` や Node.js が未インストールでも起動でき、画面下部のガイドバーからワンクリックで導入できます。

1. [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest) から最新ビルドをダウンロードして展開。
2. `pigui.exe`（Windows）または `./pigui`（Linux / macOS）を起動。
3. サイドバーからプロジェクトフォルダを開くか、CLI から直接起動：

```sh
./pigui ~/src/my-project
./pigui ~/src/my-project --send "最新の git diff を要約して"
./pigui path/to/session.jsonl
```

### スマホから 10 秒で接続
左レールの **リモートホスト** → **ローカルサービスを起動** → **QR コード** を表示し、スマホで読み取るだけで **1 MB 未満の WASM クライアント** が開きます。

---

## 開発秘話：`v0.0.8` までを支え役目を終えた `qwen3.8-flash-next-iq3_s`

piGui は「Electron を使わない本格的な純 C デスクトップアプリを AI コーディングアシスタントで作り切る」という挑戦から始まりました。

最初のコミットから **`v0.0.8`** リリースまで、UI/UX 設計、純 C 実装、クラッシュ解析、8 言語対応、テストスクリプト、ドキュメントのすべてを **`qwen3.8-flash-next-iq3_s`** が一貫して構築しました。ゼロから実用的なクロスプラットフォーム版を完成させた `v0.0.8` をもって **`qwen3.8-flash-next-iq3_s` は見事に役目を終えて勇退（功成身退）** し、以降のバージョンはその強固な土台の上に、Carbon-Slate デザイン、暗号化 Session Hub、1 MB 未満の WASM マルチデバイス連携へと進化を続けています。

---

## ビルドとドキュメント

C + [AWTK](https://github.com/MasterLivens/awtk) + FreeType + HarfBuzz + md4c + Emscripten (WASM) で構成されています。

- English: [Building](docs/BUILDING.md) · [Internals](docs/INTERNALS.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Third-Party Notices](THIRD-PARTY.md)
- 简体中文: [构建与运行](docs/BUILDING.zh-CN.md) · [架构与内部实现](docs/INTERNALS.zh-CN.md) · [排查与踩坑](docs/TROUBLESHOOTING.zh-CN.md)

## ライセンス

[MIT License](LICENSE) の下で公開されています。Copyright © 2026 MasterLivens.
