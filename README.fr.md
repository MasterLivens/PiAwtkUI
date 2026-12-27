<p align="center">
  <img src="docs/logo.png" alt="Logo piGui — espace de travail natif en C et client WASM ultra-léger pour l'agent de code pi" width="96" />
</p>

<h1 align="center">piGui</h1>

<p align="center">
  <strong>L'espace de travail natif en C (~6 Mo) et client WASM (&lt;1 Mo) multi-appareils pour l'agent de code <a href="https://pi.dev">pi</a>.</strong><br/>
  Zéro Electron. Zéro navigateur embarqué obèse. Synchronisation temps réel chiffrée entre bureau, serveurs Linux/GPU distants et navigateurs mobiles.
</p>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-CN.md">简体中文</a> ·
  <a href="README.ja.md">日本語</a> ·
  <a href="README.ko.md">한국어</a> ·
  <a href="README.de.md">Deutsch</a> ·
  <strong>Français</strong> ·
  <a href="README.es.md">Español</a> ·
  <a href="README.ru.md">Русский</a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/github/v/release/MasterLivens/PiAwtkUI?label=Latest%20Release&color=2ea44f" alt="Latest Release" /></a>
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS%20%7C%20WASM-blue" alt="Platforms: Windows, Linux, macOS, WASM" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="License: MIT" /></a>
</p>

<p align="center">
  <a href="https://github.com/MasterLivens/PiAwtkUI/releases/latest"><strong>⬇️ Télécharger la dernière version</strong></a> ·
  <a href="#démarrage-en-60-secondes"><strong>⚡ Démarrage rapide</strong></a> ·
  <a href="#synchronisation-multi-appareils-et-distante"><strong>📱 Sync Multi-Appareils</strong></a>
</p>

---

![Interface bureau piGui — thème sombre Carbon-Slate, Markdown, coloration syntaxique et blocs Process repliés](docs/screenshot-desktop.png)

## Pourquoi choisir piGui

La plupart des interfaces IA embarquent un navigateur Chromium complet juste pour afficher un chat—consommant des centaines de Mo de RAM avant même votre premier prompt. À l'inverse, un simple terminal rend vite pénibles les projets parallèles, les captures d'écran et les machines distantes.

**piGui offre un vrai client natif en C d'environ 6 Mo** bâti sur [AWTK](https://github.com/MasterLivens/awtk), complété par un **client WebAssembly de moins de 1 Mo** pour piloter votre poste local et vos serveurs Linux/GPU depuis un téléphone ou n'importe quel navigateur sur le réseau local.

| | CLI Terminal (`pi`) | GUI Electron classique | **piGui (C pur + WASM)** |
| --- | --- | --- | --- |
| **Taille** | CLI légère | 100–300+ Mo | **~6 Mo bureau portable / &lt;1 Mo WASM** |
| **Navigateur embarqué** | Aucun | Chromium + Node | **Aucun** |
| **Sans GPU / RDP / VM** | Texte seul | Plante ou rame souvent | **Bascule auto OpenGL → rendu logiciel** |
| **Sessions parallèles** | Onglets manuels | Lourd par fenêtre | **Tâches en arrière-plan sans interruption + file d'attente** |
| **Distant &amp; Mobile** | SSH + tmux | Souvent local uniquement | **Hub WebSocket chiffré (AES-256-GCM) + QR Code + relais 1 saut** |
| **Langues intégrées** | Anglais | 1–2 | **8 langues incluses** |

---

## Aperçu de la nouvelle interface

<table>
  <tr>
    <td width="50%">
      <strong>🌐 Client Web &amp; Mobile WASM (&lt;1 Mo)</strong><br/>
      Interface adaptative bureau &amp; mobile, streaming temps réel, complétion <code>@</code> distante, envoi d'images, Fork et cartes de questions.
      <br/><br/>
      <img src="docs/screenshot-web.png" alt="Client Web WASM piGui" />
    </td>
    <td width="50%">
      <strong>🖥️ Hôtes distants, mDNS &amp; appairage QR Code</strong><br/>
      Gérez vos hôtes Linux/macOS/Windows, découvrez le réseau local par mDNS ou activez le service local à la demande avec QR Code.
      <br/><br/>
      <img src="docs/screenshot-remote.png" alt="Dialogue Hôtes distants piGui" />
    </td>
  </tr>
</table>

<details>
  <summary><strong>Plus de captures (écran d'accueil épuré)</strong></summary>
  <br/>
  <p align="center">
    <img src="docs/screenshot-empty.png" alt="Écran vide piGui" />
  </p>
</details>

---

## Pensé pour le développement au quotidien

- **Vitesse native en C, zéro superflu** : archive portable Windows ~6 Mo (`.tar.gz` / `.deb` pour Linux &amp; macOS), bascule automatique OpenGL → logiciel, prise en charge nette des écrans 1080p, 2K et 4K (`Ctrl+=` / `Ctrl+-` / `Ctrl+0`).
- **Synchronisation multi-appareils et distante** : Hub WebSocket RFC6455 + authentification HMAC `PIGUI2` + chiffrement `AES-256-GCM`. Le service local est désactivé par défaut ; scannez le QR Code (`#token=` dans le fragment d'URL) pour gérer votre bureau et vos hôtes distants enregistrés via **relais chiffré à 1 saut**.
- **Flux de travail fluide et sûr** : changez de session sans interrompre une réponse en cours, file d'attente automatique, complétion `@` locale et distante, collage de captures `Ctrl+V`, Fork, corbeille réversible 10 s (`Ctrl+Z`), confirmation sur `Del` et détection des fichiers `.jsonl` endommagés.
- **8 langues intégrées** : Français, English, 简体中文, 日本語, 한국어, Deutsch, Español et Русский.

---

## Démarrage en 60 secondes

Même si `pi` ou Node.js ne sont pas encore installés, piGui s'ouvre et vous guide en un clic.

1. Téléchargez la dernière archive sur [GitHub Releases](https://github.com/MasterLivens/PiAwtkUI/releases/latest) et décompressez-la.
2. Lancez `pigui.exe` (Windows) ou `./pigui` (Linux / macOS).
3. Ouvrez un dossier projet ou lancez depuis le terminal :

```sh
./pigui ~/src/my-project
./pigui ~/src/my-project --send "Résume le dernier git diff"
```

### Connecter votre téléphone en 10 secondes
Ouvrez **Hôtes distants** dans la barre latérale gauche → **Démarrer le service** → **QR Code**, puis scannez depuis votre téléphone.

---

## Genèse : de zéro à `v0.0.8` avec `qwen3.8-flash-next-iq3_s`

piGui est né d'un défi : construire de zéro une vraie application de bureau en C pur, sans Electron, avec un assistant IA.

Du premier commit jusqu'à la version **`v0.0.8`**, le design d'interaction, l'implémentation C, le débogage, l'internationalisation en 8 langues, les tests et la documentation ont été réalisés intégralement avec **`qwen3.8-flash-next-iq3_s`**. Après avoir mené piGui jusqu'à une version bureau multiplateforme solide en `v0.0.8`, **`qwen3.8-flash-next-iq3_s` a tiré sa révérence mission accomplie** ; les versions suivantes ont poursuivi l'évolution sur cette base avec l'interface Carbon-Slate, le Session Hub chiffré et le client WASM de moins de 1 Mo.

---

## Compilation &amp; Licence

C + [AWTK](https://github.com/MasterLivens/awtk) + FreeType + HarfBuzz + md4c + Emscripten (WASM).

Guides : [Building](docs/BUILDING.md) · [Internals](docs/INTERNALS.md) · [Troubleshooting](docs/TROUBLESHOOTING.md) · [Third-Party Notices](THIRD-PARTY.md).

Distribué sous [licence MIT](LICENSE). Copyright © 2026 MasterLivens.
