<p align="center">
  <img src="docs/logo.png" alt="Logo de piGui — espacio de trabajo nativo en C y cliente WASM ultraligero para el agente pi" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>Espacio de trabajo nativo en C (~6 MB) y cliente WASM (&lt;1 MB) multidispositivo para el agente de programación <a href="https://pi.dev">pi</a>.</strong><br/>
  Cero Electron. Cero navegador embebido pesado. Sincronización en tiempo real cifrada entre escritorio, servidores Linux/GPU remotos y navegadores móviles.
</p>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-CN.md">简体中文</a> ·
  <a href="README.ja.md">日本語</a> ·
  <a href="README.ko.md">한국어</a> ·
  <a href="README.de.md">Deutsch</a> ·
  <a href="README.fr.md">Français</a> ·
  <strong>Español</strong> ·
  <a href="README.ru.md">Русский</a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/github/v/release/MasterLivens/PiAwtkUI?label=Latest%20Release&color=2ea44f" alt="Latest Release" /></a>
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS%20%7C%20WASM-blue" alt="Platforms: Windows, Linux, macOS, WASM" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="License: MIT" /></a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>⬇️ Descargar última versión</strong></a> ·
  <a href="#inicio-rápido-en-60-segundos"><strong>⚡ Inicio rápido</strong></a> ·
  <a href="#sincronización-multidispositivo-y-remota"><strong>📱 Sync Multidispositivo</strong></a>
</p>

---

![Espacio de trabajo piGui — interfaz oscura Carbon-Slate, Markdown con resaltado de sintaxis y trazas de pensamiento colapsables](docs/screenshot-desktop.png)

## Por qué elegir piGui

La mayoría de las GUIs de programación con IA empaquetan un navegador Chromium entero solo para dibujar un chat, consumiendo cientos de megabytes de RAM antes de tu primer prompt. Por otro lado, trabajar solo en terminal complica gestionar proyectos en paralelo, capturas de pantalla y servidores remotos.

**piGui ofrece un cliente nativo en C de ~6 MB** sobre [AWTK](https://github.com/MasterLivens/awtk), más un **cliente WebAssembly de menos de 1 MB** integrado para controlar tu máquina local y servidores Linux/GPU remotos desde tu móvil o cualquier navegador en la LAN.

| | CLI de terminal (`pi`) | GUI Electron típica | **piGui (C puro + WASM)** |
| --- | --- | --- | --- |
| **Tamaño** | CLI ligera | 100–300+ MB | **~6 MB escritorio portátil / &lt;1 MB WASM** |
| **Navegador embebido** | Ninguno | Chromium + Node | **Ninguno** |
| **Sin GPU / RDP / VM** | Solo texto | Frecuentes fallos o lentitud | **Respaldo automático OpenGL → render por software** |
| **Sesiones paralelas** | Pestañas manuales | Alto consumo por ventana | **Workers en segundo plano sin interrupciones + cola de mensajes** |
| **Control remoto y móvil** | SSH + tmux | Normalmente solo local | **Hub WebSocket cifrado (AES-256-GCM) + QR + relay de 1 salto** |
| **Idiomas integrados** | Inglés | 1–2 | **8 idiomas incluidos** |

---

## Recorrido visual

<table>
  <tr>
    <td width="50%">
      <strong>🌐 Cliente Web &amp; Móvil WASM (&lt;1 MB)</strong><br/>
      Diseño adaptable a escritorio y móvil, streaming en vivo, autocompletado <code>@</code> remoto, subida de imágenes, Fork y tarjetas interactivas.
      <br/><br/>
      <img src="docs/screenshot-web.png" alt="Cliente Web WASM de piGui" />
    </td>
    <td width="50%">
      <strong>🖥️ Hosts remotos, descubrimiento mDNS y código QR</strong><br/>
      Administra equipos Linux/macOS/Windows, descubre agentes en la LAN vía mDNS o activa el servicio local bajo demanda y escanea el QR.
      <br/><br/>
      <img src="docs/screenshot-remote.png" alt="Diálogo de hosts remotos de piGui" />
    </td>
  </tr>
</table>

<details>
  <summary><strong>Más capturas (vista inicial limpia)</strong></summary>
  <br/>
  <p align="center">
    <img src="docs/screenshot-empty.png" alt="Vista vacía de piGui" />
  </p>
</details>

---

## Diseñado para programar sin fricción

- **Velocidad nativa en C**: zip portátil de ~6 MB en Windows (`.tar.gz` / `.deb` en Linux y macOS), cambio automático OpenGL → software y nitidez total en pantallas 1080p, 2K y 4K (`Ctrl+=` / `Ctrl+-` / `Ctrl+0`).
- **Sincronización multidispositivo y remota**: WebSocket RFC6455 + autenticación mutua HMAC `PIGUI2` + cifrado `AES-256-GCM`. El servicio local no arranca solo; empareja tu móvil con QR (`#token=` en el fragmento URL) y controla tanto tu PC como tus hosts remotos mediante **relay cifrado de 1 salto**.
- **Flujo de trabajo seguro**: cambia de proyecto sin cortar respuestas en curso, cola automática, menciones `@` locales y remotas, pegado de capturas con `Ctrl+V`, Fork, papelera reversible 10 s (`Ctrl+Z`), confirmación en `Del` y detección de `.jsonl` dañados.
- **8 idiomas integrados**: Español, English, 简体中文, 日本語, 한국어, Deutsch, Français y Русский.

---

## Inicio rápido en 60 segundos

No requiere instalación previa: si faltan `pi` o Node.js, piGui abre igual y te guía para instalarlos con un clic.

1. Descarga la última compilación en [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest) y descomprímela.
2. Ejecuta `pigui.exe` (Windows) o `./pigui` (Linux / macOS).
3. Abre una carpeta de proyecto desde la barra lateral o desde tu terminal:

```sh
./pigui ~/src/my-project
./pigui ~/src/my-project --send "Resume el último git diff"
```

### Empareja tu móvil en 10 segundos
Abre **Hosts remotos** en la barra izquierda → **Iniciar servicio** → **Código QR**, y escanéalo desde tu teléfono.

---

## Historia de origen: de cero a `v0.0.8` con `qwen3.8-flash-next-iq3_s`

piGui nació como un experimento para construir desde cero una aplicación de escritorio real en C puro, sin Electron, usando un asistente de código IA.

Desde el primer commit hasta **`v0.0.8`**, el diseño de interacción, el código C, la depuración de fallos, la localización en 8 idiomas, las pruebas y la documentación fueron construidos íntegramente con **`qwen3.8-flash-next-iq3_s`**. Tras llevar el proyecto de cero a una versión de escritorio multiplataforma sólida en `v0.0.8`, **`qwen3.8-flash-next-iq3_s` se retiró con la misión cumplida**; las versiones posteriores evolucionaron sobre esa base hacia la interfaz Carbon-Slate, el Session Hub cifrado y el cliente WASM de menos de 1 MB.

---

## Compilación y licencia

C + [AWTK](https://github.com/MasterLivens/awtk) + FreeType + HarfBuzz + md4c + Emscripten (WASM).

Guías: [Building](docs/BUILDING.md) · [Internals](docs/INTERNALS.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Third-Party Notices](THIRD-PARTY.md).

Publicado bajo [Licencia MIT](LICENSE). Copyright © 2026 MasterLivens.
