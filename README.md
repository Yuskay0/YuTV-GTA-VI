<p align="center">
  <img src="assets/logo.jpg" alt="YuTV Logo" width="200" />
</p>

<h1 align="center">YuTV — Watch YouTube, Twitch &amp; Movies on TV</h1>

<p align="center">
  <a href="https://github.com/Yuskay0/YuTV-GTA-VI/actions/workflows/build.yml"><img src="https://github.com/Yuskay0/YuTV-GTA-VI/actions/workflows/build.yml/badge.svg" alt="Build YuTV" /></a>
  <img src="https://img.shields.io/badge/License-MIT-blue" alt="License MIT" />
  <img src="https://img.shields.io/badge/C%2B%2B20-x86__64--pc--windows--msvc-00599C" alt="C++20 x64" />
  <a href="https://libertycity.net/files/gta-6/251534-yutv-watch-youtube-twitch-movies-on-tv.html"><img src="https://img.shields.io/badge/LibertyCity.net-GTA%20VI%20Mods-2ea44f" alt="LibertyCity.net" /></a>
</p>

<p align="center">
  <img src="assets/cover.jpg" alt="YuTV Cover" width="780" />
</p>

Watch YouTube, Twitch, Kick, Netflix, movies, local video files, or any open Windows window directly on in-game televisions in **GTA VI** (Build `1.0.2.1` · VODKA / VISE) — rendered straight onto the 3D TV screen with 3D spatial sound coming from the TV speakers.

<p align="center">
  <img src="assets/screenshot_home.jpg" alt="YuTV In-Game TV Screenshot" width="780" />
</p>

---

## English

### Features
- **Real 3D TV screen rendering** — renders directly into GTA VI's TV Bink2 buffers (`1920×1080`), keeping game lighting, reflections, and perspective intact.
- **3D spatial TV audio (low-latency)** — sound plays from the in-game TV speakers (gets quieter as you walk away and shifts as you turn the camera), with a `0–400%` volume slider inside the YuTV window and low-latency RAGE movie audio sync.
- **Optional animated LED billboards mode** — enable `stream_to_billboards = true` in `yutv.toml` (or toggle it live in the `☰` / tray menu) to also stream video (silent, without TV HUD prompts) onto GTA VI's animated city billboards.
- **Built-in browser (`WebView2`)** — clean dark single-row toolbar, customizable **YuTV Home** start page with Google/YouTube search, auto-fetched site favicons, add/remove your own sites, and local cookies/logins saved on your PC (`%LOCALAPPDATA%\YuTV\Profile\`).
- **Stays hidden while playing** — press `F11`, click `_` / `X`, or simply click back into GTA VI and YuTV tucks itself invisibly behind the game while video & audio keep streaming. While YuTV is focused, your typing and mouse clicks won't move your character or camera in GTA VI.
- **Local files & window capture** — play `.mp4` / `.mkv` / `.webm` / `.mov` files from disk or stream any open window / monitor onto the TV.
- **AdBlock & browser extensions** — built-in ad blocker plus support for unpacked Chrome/Edge extensions (uBlock Origin, SponsorBlock, 7TV, etc.) in `%LOCALAPPDATA%\YuTV\Extensions\`.
- **Native GTA VI TV prompts** — when interacting with or watching a TV, native bottom-right prompts appear for playback (`[Tab]` `-5s`, `[Q]` `+5s`, `[F]` Play/Pause).
- **English & Russian UI** — auto-detected from Windows and switchable live in the `☰` menu.

### Installation
1. Download the latest archive from [Releases](https://github.com/Yuskay0/YuTV-GTA-VI/releases).
2. Copy `yutv.asi` and `yutv.toml` into your VODKA / VISE `mods` folder (usually `%LOCALAPPDATA%\VODKA\mods\`).
3. Launch GTA VI, turn on a TV in-game, and press **`F11`** to open the YuTV window.

### Controls
| Key | Action |
|---|---|
| **`F11`** | Open / hide the YuTV window |
| **`F9`** | Toggle streaming to in-game TVs on / off |
| **`Tab` / `Q`** (at TV) or **`,` / `.`** | Seek `-5s` / `+5s` |
| **`F`** (at TV) or **`P`** | Play / Pause |

All keys, default volume, language, and filters can be adjusted in `yutv.toml`.

---

## Русский

Смотрите YouTube, Twitch, VK Видео, Кинопоиск, Kick, любые сайты с фильмами, локальные видеофайлы или любое открытое окно Windows прямо на телевизорах в **GTA VI** (билд `1.0.2.1` · VODKA / VISE) — картинка выводится прямо на 3D-экран телевизора с объёмным 3D-звуком из его динамиков.

### Возможности
- **Настоящий вывод на 3D-телевизор** — видео рисуется прямо в Bink2-буфер телевизора (`1920×1080`) с сохранением освещения, отражений и перспективы игры.
- **Объёмный 3D-звук из телевизора (низкая задержка)** — звук идёт именно из колонок ТВ (затухает, когда отходишь, и меняется при повороте камеры) с минимальной задержкой и ползунком громкости от `0%` до `400%`.
- **Опциональный вывод на анимированные билборды** — включите `stream_to_billboards = true` в `yutv.toml` (или в меню `☰` / трее), чтобы картинка (без звука и без ТВ-подсказок) также выводилась на анимированные LED-билборды в городе.
- **Встроенный браузер (`WebView2`)** — минималистичная тёмная панель в одну строчку, настраиваемая главная **YuTV Home** с поиском в Google/YouTube, автоматической подгрузкой логотипов сайтов и добавлением своих закладок. Куки и входы в аккаунты сохраняются локально на ПК (`%LOCALAPPDATA%\YuTV\Profile\`).
- **Незаметная работа в фоне** — нажал `F11`, `_`, `X` или просто кликнул обратно в GTA VI — окно YuTV прячется за игру, не мешая управлять персонажем, а видео и звук продолжают идти на телевизоре. Пока окно YuTV открыто поверх игры, ввод текста и клики мышкой не передаются в GTA VI.
- **Локальные файлы и захват окон** — можно открыть фильм с диска (`.mp4`, `.mkv`, `.webm`, `.mov`) или вывести любое открытое окно / экран.
- **AdBlock и расширения** — встроенный блокировщик рекламы + поддержка распакованных расширений Chrome/Edge (uBlock Origin, SponsorBlock, 7TV и т.д.) в папке `%LOCALAPPDATA%\YuTV\Extensions\`.
- **Нативные подсказки GTA VI** — у телевизора справа внизу появляются родные подсказки игры (`[Tab]` `-5с`, `[Q]` `+5с`, `[F]` Пауза / Плей).
- **Русский и английский интерфейс** — определяется автоматически и переключается на лету в меню `☰`.

### Установка
1. Скачайте последний архив в разделе [Releases](https://github.com/Yuskay0/YuTV-GTA-VI/releases).
2. Скопируйте `yutv.asi` и `yutv.toml` в папку `mods` лаунчера VODKA / VISE (обычно `%LOCALAPPDATA%\VODKA\mods\`).
3. Запустите GTA VI, включите телевизор в игре и нажмите **`F11`**, чтобы открыть окно YuTV.

### Управление
| Клавиша | Действие |
|---|---|
| **`F11`** | Открыть / скрыть окно YuTV |
| **`F9`** | Вкл / выкл трансляцию на ТВ |
| **`Tab` / `Q`** (у ТВ) или **`,` / `.`** | Перемотка `−5с` / `+5с` |
| **`F`** (у ТВ) или **`P`** | Пауза / воспроизведение |

Все клавиши, громкость, язык и фильтры настраиваются в `yutv.toml`.

---

> Автор: **[Yuskay0](https://libertycity.net/user/Yuskay0/)**. Исходный код и свежие версии выходят здесь на GitHub.
