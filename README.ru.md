<p align="center">
  <img src="docs/logo.png" alt="Логотип piGui — ультралёгкий нативный C-клиент и WASM-рабочее пространство для агента pi" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>Нативный C-клиент (~6 МБ) и WASM-веб-интерфейс (&lt;1 МБ) для ИИ-агента программирования <a href="https://pi.dev">pi</a>.</strong><br/>
  Без Electron и тяжёлого встроенного браузера. Сквозная зашифрованная синхронизация между ПК, удалёнными Linux/GPU-серверами и мобильными браузерами.
</p>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-CN.md">简体中文</a> ·
  <a href="README.ja.md">日本語</a> ·
  <a href="README.ko.md">한국어</a> ·
  <a href="README.de.md">Deutsch</a> ·
  <a href="README.fr.md">Français</a> ·
  <a href="README.es.md">Español</a> ·
  <strong>Русский</strong>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/github/v/release/MasterLivens/PiAwtkUI?label=Latest%20Release&color=2ea44f" alt="Latest Release" /></a>
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS%20%7C%20WASM-blue" alt="Platforms: Windows, Linux, macOS, WASM" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="License: MIT" /></a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>⬇️ Скачать последний релиз</strong></a> ·
  <a href="#быстрый-старт-за-60-секунд"><strong>⚡ Быстрый старт</strong></a> ·
  <a href="#синхронизация-между-устройствами-и-удалёнными-хостами"><strong>📱 Мульти-устройства</strong></a>
</p>

---

![Десктопный интерфейс piGui — тёмная тема Carbon-Slate, подсветка кода, свёрнутые блоки рассуждений и инструментов](docs/screenshot-desktop.png)

## Почему разработчики выбирают piGui

Большинство GUI для ИИ-агентов тянут за собой целый Chromium ради одного окна чата, съедая сотни мегабайт ОЗУ ещё до первого запроса. С другой стороны, чистый терминал неудобен для параллельных проектов, вставки скриншотов и управления удалёнными серверами.

**piGui — это нативное приложение на чистом C (~6 МБ)** поверх [AWTK](https://github.com/MasterLivens/awtk) со встроенным **WebAssembly-клиентом размером &lt;1 МБ**: работайте на десктопе и управляйте локальной машиной и удалёнными Linux/GPU-серверами с телефона или любого браузера в локальной сети.

| | Терминальный CLI (`pi`) | Обычный Electron GUI | **piGui (Чистый C + WASM)** |
| --- | --- | --- | --- |
| **Размер дистрибутива** | Лёгкий CLI | 100–300+ МБ | **~6 МБ портативный десктоп / &lt;1 МБ WASM** |
| **Встроенный браузер** | Нет | Chromium + Node | **Нет** |
| **Без GPU / RDP / ВМ** | Только текст | Часто тормозит или не запускается | **Автопереход OpenGL → программный рендер** |
| **Параллельные сессии** | Ручные вкладки | Высокий расход ОЗУ | **Фоновые воркеры без прерывания + очередь сообщений** |
| **Удалённый и мобильный доступ** | SSH + tmux | Обычно только локально | **Шифрованный WebSocket Hub (AES-256-GCM) + QR + 1-hop ретрансляция** |
| **Встроенные языки** | Английский | 1–2 | **8 языков из коробки** |

---

## Обзор нового интерфейса

<table>
  <tr>
    <td width="50%">
      <strong>🌐 Веб- и мобильный WASM-клиент (&lt;1 МБ)</strong><br/>
      Адаптивный интерфейс для ПК и смартфонов, потоковая синхронизация, удалённое автодополнение <code>@</code>, загрузка изображений, Fork и карточки вопросов.
      <br/><br/>
      <img src="docs/screenshot-web.png" alt="Веб-клиент piGui WASM" />
    </td>
    <td width="50%">
      <strong>🖥️ Удалённые хосты, mDNS и QR-подключение</strong><br/>
      Управляйте хостами Linux/macOS/Windows, находите агенты в локальной сети через mDNS или включайте локальный сервис по желанию и сканируйте QR-код.
      <br/><br/>
      <img src="docs/screenshot-remote.png" alt="Окно удалённых хостов piGui" />
    </td>
  </tr>
</table>

<details>
  <summary><strong>Ещё скриншоты (чистый стартовый экран)</strong></summary>
  <br/>
  <p align="center">
    <img src="docs/screenshot-empty.png" alt="Стартовый экран piGui" />
  </p>
</details>

---

## Ключевые возможности

- **Нативная скорость C**: портативный архив ~6 МБ для Windows (`.tar.gz` / `.deb` для Linux и macOS), автоматический фолбэк OpenGL → software, чёткое масштабирование на 1080p, 2K и 4K (`Ctrl+=` / `Ctrl+-` / `Ctrl+0`).
- **Синхронизация между устройствами и удалёнными хостами**: WebSocket RFC6455 + взаимная HMAC-аутентификация `PIGUI2` + шифрование `AES-256-GCM`. Локальный сервис не запускается автоматически; QR-код (`#token=` в URL-фрагменте) и **1-hop ретрансляция** позволяют управлять всеми машинами из одного клиента.
- **Удобство в реальной работе**: переключение сессий без прерывания генерации, очередь сообщений, автодополнение файлов `@` (локально и удалённо), вставка скриншотов через `Ctrl+V`, Fork, обратимое удаление в корзину с 10-секундной отменой (`Ctrl+Z`), подтверждение клавиши `Del` и обнаружение повреждённых `.jsonl`.
- **8 языков интерфейса**: Русский, English, 简体中文, 日本語, 한국어, Deutsch, Français и Español.

---

## Быстрый старт за 60 секунд

Предварительная установка не требуется: если `pi` или Node.js отсутствуют, piGui откроется и поможет установить их в один клик.

1. Скачайте последнюю сборку со страницы [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest) и распакуйте архив.
2. Запустите `pigui.exe` (Windows) или `./pigui` (Linux / macOS).
3. Выберите папку проекта в боковой панели или запустите из терминала:

```sh
./pigui ~/src/my-project
./pigui ~/src/my-project --send "Кратко опиши последний git diff"
```

### Подключение телефона за 10 секунд
Откройте **Удалённые хосты** на левой панели → **Запустить сервис** → **QR-код** и отсканируйте смартфоном.

---

## История создания: от нуля до `v0.0.8` с `qwen3.8-flash-next-iq3_s`

piGui начинался как эксперимент по созданию настоящего нативного C-приложения без Electron силами ИИ-ассистента программирования.

От самого первого коммита до релиза **`v0.0.8`** весь дизайн взаимодействия, чистый C-код, поиск и исправление сбоев, локализация на 8 языков, тесты и документация были выполнены с помощью **`qwen3.8-flash-next-iq3_s`**. Доведя проект с нуля до стабильного кроссплатформенного релиза `v0.0.8`, **`qwen3.8-flash-next-iq3_s` достойно завершил свою миссию**; последующие версии продолжили развиваться на этом фундаменте, добавив новый дизайн Carbon-Slate, зашифрованный Session Hub и &lt;1 МБ WASM-клиент.

---

## Сборка и лицензия

C + [AWTK](https://github.com/MasterLivens/awtk) + FreeType + HarfBuzz + md4c + Emscripten (WASM).

Документация: [Building](docs/BUILDING.md) · [Internals](docs/INTERNALS.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Third-Party Notices](THIRD-PARTY.md).

Распространяется под [лицензией MIT](LICENSE). Copyright © 2026 MasterLivens.
