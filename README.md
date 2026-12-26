<p align="center">
  <img src="assets/logo.jpg" alt="YuTV Logo" width="220" />
</p>

<h1 align="center">YuTV — Smart 3D TV for GTA VI</h1>

<p align="center">
  <a href="https://github.com/Yuskay0/YuTV-GTA-VI/actions/workflows/build.yml"><img src="https://github.com/Yuskay0/YuTV-GTA-VI/actions/workflows/build.yml/badge.svg" alt="Build YuTV" /></a>
  <img src="https://img.shields.io/badge/License-MIT-blue" alt="License MIT" />
  <img src="https://img.shields.io/badge/C%2B%2B20-x86__64--pc--windows--msvc-00599C" alt="C++20 x64" />
  <a href="https://libertycity.net/user/Yuskay0/"><img src="https://img.shields.io/badge/LibertyCity.net-GTA%20VI%20Mods-2ea44f" alt="LibertyCity.net" /></a>
</p>

<p align="center">
  <img src="assets/cover.jpg" alt="YuTV Cover" width="760" />
</p>

Watch YouTube, Twitch, Kick, Netflix, movies, local video files, or any open Windows app directly on in-game televisions in **GTA VI** (Build `1.0.2.1` · VODKA / VISE) — rendered onto the real 3D TV screen with native 3D spatial sound coming from the TV speakers.

---

## English

### Features
- **True 3D in-game TV rendering** — outputs directly into GTA VI's TV Bink2 buffers (`1920×1080`), keeping lighting, reflections, and occlusion intact.
- **Native 3D spatial TV audio** — audio routes through the TV's in-game 3D emitter (gets quieter when you walk away, directional when you turn around), with an adjustable `0–400%` volume slider.
- **Built-in browser (`WebView2`)** — clean dark single-row toolbar, customizable **YuTV Home** start page with Google/YouTube search, auto-fetched site favicons, add/remove your own sites, and persistent local cookies/logins (`%LOCALAPPDATA%\YuTV\Profile\`).
- **Local files & window capture** — play `.mp4` / `.mkv` / `.webm` / `.mov` files from disk or stream any open window / monitor onto the TV.
- **AdBlock & browser extensions** — built-in ad blocker plus support for unpacked Chrome/Edge extensions (uBlock Origin, SponsorBlock, 7TV, etc.) in `%LOCALAPPDATA%\YuTV\Extensions\`.
- **Native GTA VI TV prompts & hotkeys** — control playback right from the couch with native bottom-right GTA VI prompts (`[Tab]` `-5s`, `[Q]` `+5s`, `[F]` Play/Pause, `[V]` YuTV Menu) plus configurable keyboard shortcuts.
- **Bilingual UI** — English and Russian (auto-detected from Windows, switchable live in the `☰` menu).

### Installation
1. Download the latest archive from [Releases](https://github.com/Yuskay0/YuTV-GTA-VI/releases).
2. Copy `yutv.asi` and `yutv.toml` into your VODKA / VISE `mods` folder (usually `%LOCALAPPDATA%\VODKA\mods\`).
3. Launch GTA VI, turn on a TV in-game, and press **`F11`** to open the YuTV browser window.

### Controls
| Key | Action |
|---|---|
| **`F11`** | Open / hide the YuTV window |
| **`F9`** | Toggle streaming to in-game TVs on / off |
| **`Tab` / `Q`** (at TV) or **`,` / `.`** | Seek `-5s` / `+5s` |
| **`F`** (at TV) or **`P`** | Play / Pause |
| **`V`** (at TV) | Open YuTV window from native TV prompt |

All keys, volume, language, and filters can be customized in `yutv.toml`.

---

## Русский

Смотрите YouTube, Twitch, VK Видео, Кинопоиск, Kick, любые сайты с фильмами, локальные видеофайлы или любое открытое окно Windows прямо на телевизорах в **GTA VI** (билд `1.0.2.1` · VODKA / VISE) — прямо на 3D-экране телевизора и с настоящим 3D-звуком из его динамиков.

### Возможности
- **Настоящий вывод на 3D-телевизор** — картинка рисуется прямо в Bink2-буфер телевизора (`1920×1080`) с сохранением освещения и отражений игры.
- **Объёмный 3D-звук из телевизора** — звук идёт из динамиков самого ТВ (затухает, если отойти, и позиционируется при повороте камеры). Громкость регулируется прямо в окне от `0%` до `400%`.
- **Встроенный браузер (`WebView2`)** — минималистичная тёмная панель в одну строчку, настраиваемая главная страница **YuTV Home** с поиском Google/YouTube, автоматической подгрузкой логотипов сайтов и добавлением своих закладок. Куки и аккаунты сохраняются локально на ПК (`%LOCALAPPDATA%\YuTV\Profile\`).
- **Локальные файлы и захват окон** — можно открыть фильм (`.mp4`, `.mkv`, `.webm`, `.mov`) с диска или транслировать любое открытое окно / экран.
- **AdBlock и расширения** — встроенный блокировщик рекламы + поддержка распакованных расширений Chrome/Edge (uBlock Origin, SponsorBlock, 7TV и т.д.) в папке `%LOCALAPPDATA%\YuTV\Extensions\`.
- **Нативные подсказки GTA VI** — при просмотре телевизора справа внизу появляются родные подсказки игры (`[Tab]` `-5с`, `[Q]` `+5с`, `[F]` Пауза/Плей, `[V]` Меню YuTV), плюс работают обычные хоткеи.
- **Русский и английский язык** — подбирается автоматически по системе и переключается на лету в меню `☰`.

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
| **`V`** (у ТВ) | Открыть окно YuTV |

Все клавиши, громкость, язык и фильтры настраиваются в `yutv.toml`.

---

> Автор: **[Yuskay0](https://libertycity.net/user/Yuskay0/)**. Исходный код и свежие сборки всегда выходят здесь на GitHub.
