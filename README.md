<p align="center">
  <img src="docs/logo/rekhcom-logo.svg" alt="ReKHCoM: native source port, widescreen" width="560">
</p>

<p align="center">
  <img alt="Platforms: desktop, Android, browser" src="https://img.shields.io/badge/platforms-Desktop%20%2F%20Android%20%2F%20Web-253958">
  <img alt="Display: widescreen and ultrawide" src="https://img.shields.io/badge/display-Widescreen%20%2B%20Ultrawide-52689c">
  <img alt="Cartridges: EU, US, JP" src="https://img.shields.io/badge/cartridges-EU%20%2F%20US%20%2F%20JP-a5b6cc">
  <img alt="Status: active development" src="https://img.shields.io/badge/status-active%20development-253958">
  <img alt="License: source-available" src="https://img.shields.io/badge/license-source--available-red">
</p>

[![ReKHCoM project overview: native Chain of Memories, widescreen, optional HD enhancements and configurable controls.](docs/showcase/overview.png)](docs/showcase/overview.png)

**ReKHCoM** is a native port of **Kingdom Hearts: Chain of Memories** (Game Boy Advance),
built from the [matching decompilation by Pheenoh/khcom](https://github.com/Pheenoh/khcom).
It runs the game's own code on Windows, Linux, Steam Deck, Android and supported consoles,
with a browser edition too. Widescreen and ultrawide views, optional HD text and imported
ReMIX media, achievements and configurable controls expand the original presentation
while preserving the cartridge's game pace.

<p align="center">
  <a href="https://github.com/MatyMeatBoy/ReKHCoM/releases/latest"><b>⬇ Download the latest release (v2.2.5)</b></a>
  &nbsp;·&nbsp; <a href="https://matymeatboy.github.io/ReKHCoM/"><b>▶ Play in your browser · Beta</b></a>
  &nbsp;·&nbsp; <a href="CHANGELOG.md">Changelog</a>
  &nbsp;·&nbsp; <a href="https://github.com/MatyMeatBoy/ReKHCoM/tags">Previous version tags</a>
</p>

Works with the **European, US and Japanese** cartridges (your own dump; no ROM is
included), in all five European languages, English (US) and Japanese.

## Project showcase

[![Comparison of the original GBA game and ReKHCoM's optional presentation, media and control enhancements.](docs/showcase/comparison.png)](docs/showcase/comparison.png)

These are illustrated feature summaries; see the sections below for current platform and feature details.

## What's new in v2.2.5

The 2.2.5 update focuses on launcher font readiness, Android startup recovery,
Linux keyboard/audio packaging and HD media controls. See the
[changelog](CHANGELOG.md) for the complete scope and remaining device checks.

Windows and Linux desktop/Steam Deck retain their stable release status. Android,
browser, PS4, PS5, Vita, Switch and Anbernic remain beta; features and physical-device
coverage vary by platform. See the [changelog](CHANGELOG.md) and [open reports](https://github.com/MatyMeatBoy/ReKHCoM/issues).

- **Desktop stability:** guard empty/single-page menu ranges and preserve the desktop32 zero-divisor compatibility behavior in Windows/Linux64 game code, with bounded fault recovery and original exception reporting.
- **HD gameplay polish:** corrected card-frame seam pixels, synthesis presentation and world-map contours at the full white-fade endpoint, preserving transparent requirements and original artwork.
- **Audio continuity:** improved intro/title priming, pause/resume and bounded underrun recovery while preserving game timing and sample production.
- **Linux HD video:** remove artificial waits after successful partial reads; use pause/skip confirmation and a separate video FPS display.
- **Import reliability:** accept verified short MP4 alignment tails without relaxing container bounds; distinguish Android ROM ZIPs from HD archives and preserve failed-import recovery.
- **Desktop cursor:** hide after four seconds of inactivity and restore it on movement or the appropriate focus/entry transition.
- **Automatic architecture after updates:** prefer a compatible 64-bit runtime once per release; retain explicit session overrides and subsequent manual choices, with 32-bit available for compatibility.

The established v2 features remain available:

- **Optional HD mod:** import your own ReMIX music, movies and **97 story scenes**, with separate movie/cutscene switches. [HD mod](port/progress/HD_MOD.md).
- **Sharper HD presentation:** cards, title and Options, smooth warm menu lights, and cached fonts/posters that reduce first-open work. [HD graphics](port/progress/HUD_HD_RECOM.md).
- **Three graphics presets:** HD, GBA Enhanced and GBA Classic, with reset-to-preset defaults. [Options](#launcher-and-in-game-options).
- **Scene gallery:** GBA, HD and ReKHCoM lists with **199 clean static posters**, imported-HD selection and native fallbacks. [Gallery details](port/progress/GALLERY_RECOVERY_20261026.md).
- **CRT output:** native 320×240, horizontal-only 1920×240/2560×240, or exact 640×480, with nearest filtering. [CRT modes](https://github.com/MatyMeatBoy/ReKHCoM/issues/202).
- **More consistent controls:** keyboard/gamepad/trigger remapping, clean binding resets and reliable press/release handling. [Control details](port/progress/CONTROLADOR_LOGICA.md).
- **Linux 64-bit and Steam Deck:** a native 64-bit host and automatic GPU rendering on Deck. [Downloads](#downloads).
- **Optional quick states:** off by default, with an explicit warning that achievements pause while enabled. [Achievements](#achievements).
- **Portable HD packs:** export your imported mod for supported Android/console hosts; updated ports retain their beta labels. [Platform downloads](#downloads).
- **Game-wide fixes:** battle, startup and audio fixes, synchronized deck transitions and better widescreen scene borders. [Changelog](CHANGELOG.md).

<p align="center"><img src="docs/screenshots/v2-gallery.png" width="49%" alt="Scene gallery with a clean GBA poster showing Sora, Donald and Goofy"> <img src="docs/screenshots/v2-options.png" width="49%" alt="Options panel with HD title artwork"></p>
<p align="center"><em>Scene gallery with a clean character poster (left); Options with HD artwork (right). Real v2.0 feature captures, shown in Spanish.</em></p>

<p align="center"><img src="docs/screenshots/battle.png" width="49%"> <img src="docs/screenshots/field.png" width="49%"></p>

## Downloads

The current stable PC release is **v2.2.5**. Choose the package for your platform on the
[release page](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest); previous versions
remain listed under [tags](https://github.com/MatyMeatBoy/ReKHCoM/tags).
The [v2.2.5 publication record](port/progress/v225-publication.md) links every package,
its SHA-256, the Web deployment and the checks still awaiting physical devices.

| Platform | Download | Status |
|---|---|---|
| Windows | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Stable |
| Linux (x86 / x86-64) | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Stable |
| Steam Deck | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Stable |
| Android | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Beta |
| Browser | [Play online](https://matymeatboy.github.io/ReKHCoM/) | Beta |
| PS5 | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Beta |
| PS4 (GoldHEN) | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Beta |
| Nintendo Switch (Atmosphère) | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Beta |
| PS Vita (HENkaku) | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Beta |
| Anbernic (RG34XX and similar) | [Latest release](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest) | Beta |

Betas are still being debugged: reports are welcome.

## What's new in v1.9.14

- **Android:** phones that keep the game's usual memory range busy (Poco F8 Ultra, Huawei Mate XT)
  load the game elsewhere (#22, #34); the error box can share its log; remapping a key can be
  cancelled from a gamepad (#37); "Hide touch controls" hides every touch button (#38).
- **Windows:** faster widescreen drawing, spread over several CPU cores.
- **Nintendo Switch and PS Vita betas**, **Discord status**, **Return to title screen** from Options,
  and the **HD mod** (beta: Re:Chain of Memories' music, movies and subtitles imported from your own
  KINGDOM HEARTS HD 1.5+2.5 ReMIX), all from the v1.9.13 test build.

## Achievements

The official RetroAchievements set of the European cartridge (90 achievements, by its authors
at [retroachievements.org](https://retroachievements.org/)). From v1.9.11 they are earned as
you play, **with or without an account**, and kept on your computer; each one was checked
against the official definitions in the situation it rewards. The launcher, the web page and
the in-game Options list show the set with its badges. Signing in to RetroAchievements in the
launcher is optional: while you are signed in, each unlock is also sent to your RetroAchievements
account the moment it pops (softcore), so it shows up on your profile, and the launcher shows your
account's progress. Unlocks earned without an account stay on your computer.

Three more lists from RetroAchievements are kept on your device only, never sent:

- Chain of Memories, Level 1 (39): [set 40413](https://retroachievements.org/game/40413), authorship on the set's page.
- Re:Chain of Memories (43 of 49), for Re:CoM games: [set 19290](https://retroachievements.org/game/19290), authorship
  on the set's page.
- Re:Chain of Memories, Proud Level 1 (37 of 38): [set 21479](https://retroachievements.org/game/21479), by Delmaru.

The achievements left out ask for something this game does not have; the reason of each one is in
`port/achievements/ra_rules/`.

<p align="center"><img src="docs/screenshots/achievement_unlock.png" width="49%"> <img src="docs/screenshots/achievement_unlock2.png" width="49%"></p>

Two real unlocks from beating Axel on the first floor, with their badges and the game's language.

The gameplay, menu, language and launcher screenshots below were captured from
v1.8.3. The unchanged new-game selection screens remain reference images.

<p align="center"><img src="docs/screenshots/mapcards.png" width="49%"> <img src="docs/screenshots/status.png" width="49%"></p>

## Highlights

- **16:9 and ultrawide without stretching.** Fields and battles show more of
  the world on any window shape, 16:10 to 32:9; the menus that stay GBA-sized
  get margins drawn from the screen's own art (bars, boxes, panels, stipple,
  checkerboards) on the picture's exact pixel grid at any scale. An *Aspect
  ratio* option keeps the picture at 16:9 or 21:9 on wider monitors.
- **Original pace, smoother sound.** Play at the cartridge's original speed,
  with optional audio smoothing and native movie playback.
- **Launcher.** Installs and checks your dump (SHA-1), picks the version,
  language, graphics, sound, controls and saves; imports GBA saves.
- **Two ways to play.** New Game asks for the version: the original, exactly
  as on the cartridge, or Re:Chain of Memories, with PS2-inspired difficulty
  levels, HD text and one-button dodge and stock.
- **HD text and smooth audio** as optional enhancements.

<p align="center"><img src="docs/screenshots/deck.png" width="32%"> <img src="docs/screenshots/status.png" width="32%"> <img src="docs/screenshots/worldcards.png" width="32%"></p>
<p align="center"><img src="docs/screenshots/journal.png" width="32%"> <img src="docs/screenshots/worldmap.png" width="32%"> <img src="docs/screenshots/vortex.png" width="32%"></p>

### Ultrawide monitors

The view expands to 21:9 and 32:9 screens: the world gets wider, the HUD
stays in the corners and the menus carry their own art out to the edges.

<p align="center"><img src="docs/screenshots/ultrawide.png" width="98%"></p>
<p align="center"><img src="docs/screenshots/ultrawide_menu.png" width="98%"></p>

### Original or Re:Chain of Memories

Every new game starts by asking which version to play. **Original** is the Game
Boy Advance game exactly as on the cartridge. **Re:Chain of Memories** brings
improvements from the PS2 remake: a choice of difficulty, faster dialogue, HD
text and one-button dodge and stock. Each save remembers its version, and
everything can be changed later with START + SELECT.

| Difficulty | Effect |
|---|---|
| Beginner | Sora takes half damage and deals a quarter more. |
| Standard | As the original: the cartridge's damage. |
| Proud | Sora takes half again as much damage and deals less. |

<p align="center"><img src="docs/screenshots/newgame_version.png" width="49%"> <img src="docs/screenshots/newgame_difficulty.png" width="49%"></p>

### Movies, as large as your screen allows

In *Fill height* mode the movies are cropped to the video, without their
letterbox, and scaled up at their own proportions. With HD text on, the
subtitles use a crisp font at the window's resolution.

<p align="center"><img src="docs/screenshots/movie_extended.png" width="49%"> <img src="docs/screenshots/subtitles_hd.png" width="49%"></p>

### Pixel text or HD text

<p align="center"><img src="docs/screenshots/moogle_px.png" width="49%"> <img src="docs/screenshots/moogle_hd.png" width="49%"></p>

### Every language of every cartridge

| English (US) | Français | Deutsch |
|---|---|---|
| ![](docs/screenshots/lang_us.png) | ![](docs/screenshots/lang_fr.png) | ![](docs/screenshots/lang_de.png) |
| **Español** | **Italiano** | **日本語** |
| ![](docs/screenshots/lang_es.png) | ![](docs/screenshots/lang_it.png) | ![](docs/screenshots/lang_jp.png) |

### Launcher and in-game options

<p align="center"><img src="docs/screenshots/launcher.png" width="49%"> <img src="docs/screenshots/options.png" width="49%"></p>

### Compatible cartridges

Use your own cartridge dump with the launcher or the browser player:

| Version | Code | SHA-1 |
|---|---|---|
| Europe (EN, FR, DE, ES, IT) | `B8CP` | `8db73586cdb11b3795907edebf43228dbcd3e6b2` |
| USA | `B8CE` | `10729bd884f8fdca7a310b6d606c52e46657aa48` |
| Japan | `B8CJ` | `59ec0a0a4ccd1e6acb3bbd7bfb21d63988958cfa` |

Each region uses its own save file; the launcher picks the matching version.

## How it works

- The 269 decompiled C units are compiled for 32-bit x86, so pointers keep their GBA size.
- The GBA address space (work RAM, I/O, palette, VRAM, OAM, ROM, SRAM) lives at its original
  addresses inside the executable image; register writes and ROM pointers work unchanged.
- Asset data is read straight from your ROM: 61k data symbols are pinned to their ROM
  addresses, and the few ROM tables that point at code are patched at start-up.
- `port/` holds the platform layer: software PPU (all modes, affine, windows, blending,
  mosaic, HBlank effects), m4a sequencer/mixer in C, PSG emulation, BIOS, DMA, input,
  settings and the wide-view renderer.
- Where the original game reads stray memory (harmless on the GBA's open bus), the port
  answers as the GBA bus would instead of crashing.

## Play in your browser

Open [ReKHCoM Web · Beta](https://matymeatboy.github.io/ReKHCoM/), select your ROM and
press **Play**. Your ROM stays on your device. The web beta supports keyboard,
gamepad and centered touch controls, optional HD text with the PC fonts, and normal save import
and export. The website starts in English and also offers Spanish; game language
is selected separately. Fullscreen and embedded views readjust automatically.
Export a backup before clearing browser data.

[Development version tags](https://github.com/MatyMeatBoy/ReKHCoM/tags).

<p align="center"><img src="docs/screenshots/web-player.jpg" width="90%"></p>

## Running (Windows)

Generic USB controllers and N64 adapters can use an imported SDL mapping;
the direct SDL build also offers raw joystick bindings.
See [controller setup and build-specific support](docs/controllers.md).

1. Download the [latest stable ZIP](https://github.com/MatyMeatBoy/ReKHCoM/releases/latest)
   and extract `ReKHCoM-v1.9.14-windows-x86.zip` into a writable folder of its own
   (for example `ReKHCoM`).
2. Run `ReKHCoM.exe` and install your cartridge dump with **Install ROM...** (or drag
   the file onto the window). The dump is checked by SHA-1 and copied to `roms/`.
3. Press **Play**. The launcher starts `khcom_eu.exe`, `khcom_us.exe` or `khcom_jp.exe`
   for the version you chose.

To update, extract the new ZIP over the same folder and replace the files: the package carries
no saves, settings or ROM, so those are kept (Quiver Launcher updates the same way). An install
from v1.9.10 or older lives in a versioned folder (`ReKHCoM-v1.9.10-windows-x86`): if the new
version ends up next to it instead, its launcher brings the saves, settings, ROMs and HD mod over
on the first start.

**Create a desktop shortcut** (below **Play**) makes a shortcut that starts the game
directly, without the launcher.

The launcher also sets the European game's language, shows each version's save
(open its folder, or back it up to `backups/` with a date stamp), and edits the
graphics, sound, enhancement and control settings shared with the game.

The ZIP includes SDL3; you do not need to install it separately. The executables
are 32-bit x86. The Linux and Steam Deck packages carry their own launcher script and
libraries; they have been tested in virtual machines, not yet on every device.

Settings (`kh_com.ini`), your cartridge saves (`kh_com.sav`, `kh_com_us.sav`,
`kh_com_jp.sav`), and the diagnostic log (`kh_com.log`) are stored next to the
executables. Back up your saves before trying new builds. Save states are specific
to the build that created them.

### Known limitations

- Some HD text can overlap the Deck View submenu; that separate issue is still open.
- Movie transitions during events and the ending still need verification.
- Neither Sora's story nor Reverse/Rebirth has a verified full playthrough.
- Some rendering, audio streaming, and widescreen scenes still need verification.
- macOS builds are not available.

## Building (Windows)

Requirements: Python 3 with PyYAML, [llvm-mingw](https://github.com/mstorsjo/llvm-mingw),
[SDL3 mingw devel](https://github.com/libsdl-org/SDL/releases) and [ninja](https://ninja-build.org).
By default the tools are looked up in `../toolchain/`.

```sh
git clone https://github.com/MatyMeatBoy/ReKHCoM.git
cd ReKHCoM
python -m pip install pyyaml
# Copy your dumps to roms/B8CP.gba, roms/B8CE.gba and/or roms/B8CJ.gba first.
python port/configure_pc.py              # European game + launcher, build/pc; --debug for a console build
python port/configure_pc.py --version us # USA game, build/pc-us
python port/configure_pc.py --version jp # Japanese game, build/pc-jp
ninja -f build/pc/build.ninja
build/pc/ReKHCoM.exe                     # launcher (decompui); or run a khcom.exe directly
```

The launcher, `ReKHCoM.exe` (source in `port/decompui`, Dear ImGui), installs your
dumps after checking their SHA-1, edits the game's settings and enhancements
and starts the executable built for the chosen version.

Use `--toolchain PATH --sdl PATH` when your dependencies are outside
`../toolchain/`. The SDL package must include `i686-w64-mingw32/`.
Build from the repository root. Asset glue and text are generated locally from
your dump during the first configure step.

To make a distributable ZIP without ROMs, saves or local settings:

```sh
python port/tools/package_release.py --version v1.9.14 --sdl ../toolchain/SDL3-3.4.18
```

## Controls

| GBA | Keyboard | Gamepad |
|---|---|---|
| A | X / K | A (south) |
| B | Z / J | B (east) |
| L / R | A / S | LB / RB, triggers |
| L + R (stock a card / sleight) | D | Y (north) |
| Dodge roll | C | X (west) |
| Start / Select | Enter / Backspace | Start / Back |
| D-pad | Arrows, W | D-pad, left stick |
| Change card / stock | | Right stick: left / right = L / R, up = L + R |

These are the defaults; every action takes two keys and a gamepad button, edited
on the launcher's Controls page (or `kb_*` / `pad_*` in `kh_com.ini`). The one-button
stock and dodge roll can be turned off in the options; their gamepad buttons then
act as A and B.

F11 or Alt+Enter toggles fullscreen.

F1, Esc, or Start + Select (keyboard or controller, as bound) opens the options
overlay anywhere; at the title screen Select alone opens it. Quick states are off by
default (a run plays as on the cartridge); turned on in Options > Cheats, F5 saves a
state, F8 loads it and F6/F7 change the slot, and no achievements unlock while they
are on. Save states do not include
cartridge SRAM.

During the opening movie, A shows a prompt; A again skips the movie.

## Development

See [CONTRIBUTING.md](CONTRIBUTING.md) for the project layout and verification
workflow.

## Credits

- Decompilation: [Pheenoh/khcom](https://github.com/Pheenoh/khcom) and contributors (CC0).
- Third-party asset credits: [NOTICE.md](port/assets/fonts/NOTICE.md).
- PC port: ReKHCoM contributors.

The original decompilation README is kept in [docs/README.decomp.md](docs/README.decomp.md).

This is an independent fan project, unaffiliated with Square Enix, Disney or
Nintendo. Their game content and trademarks are not covered by the source
code's source-available licence ([LICENSE.md](LICENSE.md): personal use only, no redistribution or ports without written permission). SDL3 is distributed under its own license,
included in the Windows package.
