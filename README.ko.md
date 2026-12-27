<p align="center">
  <img src="docs/logo.png" alt="piGui 로고 — pi 코딩 에이전트를 위한 초경량 네이티브 C 데스크톱 및 WASM 워크스페이스" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong><a href="https://pi.dev">pi</a> 코딩 에이전트를 위한 ~6 MB 네이티브 C 데스크톱 &amp; &lt;1 MB WASM 멀티 디바이스 워크스페이스.</strong><br/>
  Electron 없음. 무거운 내장 브라우저 없음. 데스크톱, 원격 Linux/GPU 서버, 모바일 브라우저 간 종단간 암호화 실시간 동기화.
</p>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-CN.md">简体中文</a> ·
  <a href="README.ja.md">日本語</a> ·
  <strong>한국어</strong> ·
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
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>⬇️ 최신 릴리스 다운로드</strong></a> ·
  <a href="#60초-빠른-시작"><strong>⚡ 60초 빠른 시작</strong></a> ·
  <a href="#멀티-디바이스-및-원격-동기화"><strong>📱 멀티 디바이스 동기화</strong></a>
</p>

---

![piGui 데스크톱 워크스페이스 — Carbon-Slate 다크 UI, 문법 강조 코드 블록, 접이식 사고/도구 트레이스](docs/screenshot-desktop.png)

## 왜 piGui 인가요

대부분의 AI 코딩 GUI는 채팅창 하나를 띄우기 위해 Chromium 전체를 번들링해 첫 프롬프트 전부터 수백 MB의 RAM을 차지합니다. 반면 터미널 CLI만으로는 병렬 프로젝트 관리, 스크린샷 첨부, 원격 GPU 서버 조작이 번거롭습니다.

**piGui는 순수 C와 [AWTK](https://github.com/MasterLivens/awtk)로 만든 ~6 MB 네이티브 데스크톱 앱**에 **1 MB 미만의 WebAssembly 웹/모바일 클라이언트**까지 내장해, 데스크톱과 원격 서버, 스마트폰을 하나의 빠르고 깔끔한 워크스페이스로 연결합니다.

| | 터미널 CLI (`pi`) | 일반 Electron GUI | **piGui (Pure C + WASM)** |
| --- | --- | --- | --- |
| **배포 크기** | 경량 CLI | 100–300+ MB | **포터블 데스크톱 ~6 MB / WASM &lt;1 MB** |
| **번들 브라우저** | 없음 | Chromium + Node 런타임 | **없음** |
| **무GPU / RDP / VM 환경** | 텍스트 전용 | 렌더링 오류/지연 잦음 | **단일 바이너리 자동 OpenGL → 소프트웨어 폴백** |
| **병렬 세션 작업** | 수동 탭 전환 | 창마다 높은 메모리 | **실행 중인 턴 중단 없이 백그라운드 지속 &amp; 메시지 큐** |
| **원격 &amp; 모바일 제어** | SSH + tmux | 주로 데스크톱 전용 | **암호화 WebSocket Hub (AES-256-GCM) + QR 페어링 + 1-홉 릴레이** |
| **내장 UI 언어** | 영어 | 1–2개 | **8개 언어 기본 탑재** |

---

## 새로운 UI 미리보기

<table>
  <tr>
    <td width="50%">
      <strong>🌐 &lt;1 MB WASM 웹 &amp; 모바일 클라이언트</strong><br/>
      데스크톱 와이드 및 모바일 반응형 레이아웃, 실시간 스트리밍 동기화, 원격 <code>@</code> 파일 자동완성, 이미지 업로드, Fork, 확장 질문 카드 지원.
      <br/><br/>
      <img src="docs/screenshot-web.png" alt="piGui WASM 웹 클라이언트" />
    </td>
    <td width="50%">
      <strong>🖥️ 원격 호스트, mDNS 자동 탐색 &amp; QR 페어링</strong><br/>
      Linux/macOS/Windows 원격 호스트 통합 관리, LAN mDNS 탐색, 필요할 때만 켜는 로컬 서비스와 QR 코드 스캔 연결.
      <br/><br/>
      <img src="docs/screenshot-remote.png" alt="piGui 원격 호스트 및 로컬 서비스 대화상자" />
    </td>
  </tr>
</table>

<details>
  <summary><strong>추가 스크린샷 (초기 빈 상태 화면)</strong></summary>
  <br/>
  <p align="center">
    <img src="docs/screenshot-empty.png" alt="piGui 초기 빈 상태 화면" />
  </p>
</details>

---

## 실제 개발 워크플로우를 위한 핵심 기능

### ⚡ 순수 C 네이티브의 가벼움
- **Windows 포터블 zip 약 6 MB**(Linux `.tar.gz`/`.deb`, macOS `.tar.gz` 제공). 압축만 풀면 바로 실행되며 콘솔 창이 깜빡이지 않습니다.
- **GPU 없는 환경에서도 안정 실행**: OpenGL을 우선 시도하고 RDP·VM·드라이버 미설치 환경에서는 자동으로 소프트웨어 렌더러로 전환합니다.
- **2K / 4K 고DPI 완벽 대응**: 모니터 DPI와 OS 텍스트 크기를 자동 반영하며 `Ctrl+=` / `Ctrl+-` / `Ctrl+0`으로 자유롭게 확대/축소할 수 있습니다.

### 📱 멀티 디바이스 및 원격 동기화
- **종단간 암호화 Session Hub (`pigui-agent.js`)**: RFC6455 WebSocket + `PIGUI2` HMAC 상호 인증 + `AES-256-GCM` 암호화. 평문 연결 및 빈 토큰은 시작 시 차단됩니다.
- **기본 비활성화 로컬 서비스**: 원할 때만 직접 시작하고, 토큰이 HTTP 로그에 남지 않는 `#token=` QR 코드로 모바일과 안전하게 연결합니다.
- **1-홉 릴레이로 한 곳에서 여러 머신 관리**: 스마트폰이나 다른 PC에서 데스크톱 Hub에 연결하면 로컬 세션뿐 아니라 등록된 원격 Linux/GPU 호스트의 세션까지 한 번에 제어할 수 있습니다.
- **세션당 단일 `pi` 프로세스 공유**: 재연결 시 `fromSeq` 기반 누락 이벤트 자동 복구, 기기별 독립적 사고 과정 접기/펼치기, 다중 구독자 크로스토크 방지를 지원합니다.

### 🧠 작업 흐름을 끊지 않는 코딩 경험
- **백그라운드 병렬 실행**: 응답 생성 중에도 다른 프로젝트/세션으로 자유롭게 전환 가능하며 완료 시 알림을 띄웁니다. 실행 중 보낸 메시지는 안전하게 대기열에 쌓입니다.
- **엔지니어 친화적 Markdown**: 깔끔한 제목, 표, 복사 버튼이 달린 문법 강조 코드 블록, 인라인 코드, 자동 접힘 `Process`(사고+도구 호출) 그룹.
- **로컬·원격 `@` 파일 자동완성 &amp; 이미지 첨부**: `@` 입력으로 원격 서버 파일까지 즉시 검색, 드래그 앤 드롭 및 `Ctrl+V` 스크린샷 붙여넣기 지원.
- **안전한 세션 관리**: 턴별 Fork, 이름 변경(`F2`), 파일 유지 프로세스 중지, 10초 실행 취소(`Ctrl+Z`) 휴지통, 손상된 `.jsonl` 자동 감지.
- **8개 언어 &amp; 컬러 이모지**: 한국어, English, 简体中文, 日本語, Deutsch, Français, Español, Русский 기본 지원.

---

## 60초 빠른 시작

`pi`나 Node.js가 없어도 piGui는 바로 열리며 하단 안내 바에서 원클릭 설치를 도와줍니다.

1. [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest)에서 최신 빌드를 내려받아 압축을 풉니다.
2. `pigui.exe`(Windows) 또는 `./pigui`(Linux / macOS)를 실행합니다.
3. 사이드바에서 프로젝트 폴더를 열거나 터미널에서 바로 실행합니다:

```sh
./pigui ~/src/my-project
./pigui ~/src/my-project --send "최근 git diff 요약해줘"
./pigui path/to/session.jsonl
```

### 10초 만에 모바일 연결하기
왼쪽 레일의 **원격 호스트** → **로컬 서비스 시작** → **QR 코드**를 열고 스마트폰으로 스캔하면 **1 MB 미만 WASM 클라이언트**가 즉시 열립니다.

---

## 개발 스토리: 처음부터 `v0.0.8`까지 완주하고 물러난 `qwen3.8-flash-next-iq3_s`

piGui는 "Electron 없이 AI 코딩 어시스턴트만으로 본격적인 순수 C 데스크톱 앱을 만들 수 있을까?"라는 실험에서 출발했습니다.

첫 커밋부터 **`v0.0.8`** 릴리스까지 인터랙션·비주얼 설계, 순수 C 구현, 크래시 디버깅, 8개국어 국제화, 테스트 스크립트, 문서 작업 전부를 **`qwen3.8-flash-next-iq3_s`** 하나로 완성했습니다. 무에서 안정적인 크로스플랫폼 데스크톱 버전을 완성한 `v0.0.8`을 기점으로 **`qwen3.8-flash-next-iq3_s`는 임무를 완수하고 명예롭게 은퇴**했으며, 이후 버전은 그 탄탄한 기반 위에서 Carbon-Slate UI, 암호화 Session Hub, 1 MB 미만 WASM 멀티 디바이스 클라이언트로 계속 진화하고 있습니다.

---

## 소스 빌드 및 문서

C + [AWTK](https://github.com/MasterLivens/awtk) + FreeType + HarfBuzz + md4c + Emscripten(WASM) 기반으로 빌드됩니다.

- English: [Building](docs/BUILDING.md) · [Internals](docs/INTERNALS.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Third-Party Notices](THIRD-PARTY.md)
- 简体中文: [构建与运行](docs/BUILDING.zh-CN.md) · [架构与内部实现](docs/INTERNALS.zh-CN.md) · [排查与踩坑](docs/TROUBLESHOOTING.zh-CN.md)

## 라이선스

[MIT License](LICENSE)로 배포됩니다. Copyright © 2026 MasterLivens.
