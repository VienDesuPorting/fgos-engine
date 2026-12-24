# FGOS Engine

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C.svg)](engine/src)
[![SDL2](https://img.shields.io/badge/SDL2-frontend-1E1E1E.svg)](engine/Makefile)
[![Platform](https://img.shields.io/badge/platform-Linux-3DDC84.svg)](#groundwork-for-future-platforms)

[RU](README.md) · **EN**

**FGOS Engine** is a from-scratch reimplementation of the visual novel
engine family by FlyingShine: reverse engineering plus a clean-room rebuild
in **C++17 / SDL2**. One interpreter — two script dialects: **FGOS**
(*Sadistic Medicine*, 1998) and **Cross†Channel** (2003).

The project started as an effort to run and localize *Sadistic Medicine*
without the original Windows executable. The game is now completable from
start to finish: menus, scenario playback, sound, video and the save
system all work.

No Russian version of *Sadistic Medicine* existed before: the engine was
built for our own localization of the game — the first one in Russian.
Ready-made translations and game assets are **not** part of the repository
(see [Legal](#legal)).

A **VienDesu! Porting Team** project.

[![Screenshots](https://img.shields.io/badge/Screenshots-13_frames-3DDC84?style=for-the-badge)](docs/Screenshots.en.md)
[![Compatibility](https://img.shields.io/badge/Compatibility-1_game-blueviolet?style=for-the-badge)](docs/Compatibility.en.md)

## Screenshots

A few frames from *Sadistic Medicine* running in FGOS Engine:

![Title screen](docs/img/00_title_menu.png)

![Scenario playback](docs/img/01_first_scene.png)

The rest are in the [gallery](docs/Screenshots.en.md).

## Building

A C++17 compiler, CMake 3.16+ and SDL2 (dev) are required. Text is
rendered by our own code (stb_truetype), Ogg Vorbis by our own decoder
(stb_vorbis); no iconv needed — the CP932 table is generated into the
source.

On Debian and Ubuntu:

```bash
sudo apt install build-essential cmake libsdl2-dev
```

From the repository root:

```bash
cmake -B build -S engine && cmake --build build -j
# or
cd engine && make
```

The executable: `build/fgos` (with make — `engine/fgos`).

> Installing SDL2-dev without root: `apt-get download libsdl2-dev && dpkg
> -x libsdl2-dev*.deb sdl2dev && make SDL_PREFIX=$PWD/sdl2dev/usr` — the
> headers are picked up from the unpacked package, linking goes against
> the system libSDL2.

Linux is what we officially build and test; for Windows and Android see
[Groundwork for future platforms](#groundwork-for-future-platforms).

## Running

The engine needs an unpacked game directory; original game files are not
part of the repository.

```bash
# Sadistic Medicine: gamedir is an unpacked install of the game
./build/fgos --gamedir /path/to/SadisticMedicine

# Cross†Channel: gamedir with script/ and se/ subdirectories (unpacked .pd)
./build/fgos --gamedir /path/to/cc_game --entry cca0003
```

### Headless mode

Useful for automated checks and screenshots:

```bash
./build/fgos --gamedir /path/to/SadisticMedicine \
    --headless 300 --screenshot-dir shots
```

The remaining options — choosing a font with `--font` without a rebuild,
the `--savetest` and `--flowtest` checks, the auto-run for CI — are
documented in
[docs/TECHNICAL.en.md](docs/TECHNICAL.en.md#command-line-options).

## Localization

- **FGOS**: original CP932 scripts and translated UTF-8 ones (BOM detected
  per file);
- **Cross†Channel**: original CP932 and the Russian CP1251 patch.

Ready-made translations are not distributed: the engine picks them up when
the files are placed in the game directory. The tools are part of the
repository — the inventory and the full cycle are in
[tools/README.md](tools/README.en.md); the script extraction and
rebuild toolchain is described in the
[technical documentation](docs/TECHNICAL.en.md#translating-psf-scripts-fgos).

## Groundwork for future platforms

The engine is C++17 + SDL2 + the standard library only: a built-in CP932
table (no iconv), its own software mixer (no SDL_mixer), and the whole
frame is composited into a 640×480 software surface blitted as a single
texture — one render path for the window, headless mode and a phone
screen.

- **Android** — the groundwork is ready: what remains is the standard
  SDL2 plumbing (Gradle + `SDLActivity`); the fonts already ship in
  `engine/assets/`.
- **Windows** — planned: the code already carries `_WIN32` branches
  (`FindFirstFileA`, `_mkdir`, `_fullpath`); a MinGW build needs to be
  set up and verified.

Details in
[docs/TECHNICAL.en.md](docs/TECHNICAL.en.md#portability-android-groundwork).

## Known limitations and plans

- **Cross†Channel**: voice, music and graphics are not supported yet;
- splitting the `main.cpp` monolith (3872 lines) into screens/nvl/tests
  modules;
- reading `Fgos.ini` (currently 640×480 is a constant; both games are
  640×480);
- the kinsoku wrap set covers Japanese punctuation only (enough for
  Russian typography, but could be extended);
- Android and Windows ports (see [Groundwork for future
  platforms](#groundwork-for-future-platforms)).

## History

- **November 2026** — project start: PSF/FGF reverse engineering and the
  first headless run of *Sadistic Medicine*; NVL text matched to the PC
  reference, CD-DA, the IPA Mincho font set.
- Shared lineage with the *Cross†Channel* engine confirmed — the second
  dialect added: 60 `.dsf` commands, CP1251, the `.pd` container with a
  byte-identical round-trip.
- UI reverse engineering from the disassembly: toolbar, title menu, the
  2965-kanji IME name-entry screen, the `.SAV` save format, cascading
  context menu, Omake (CD player + CG gallery), an AVI player without
  FFmpeg.
- **December 2026** — translation toolchain (334/334 files, 17273/17273
  blocks), Russian localization of the engine (word wrap, UTF-8 saves,
  font selection from the terminal); a code audit removed shell-outs,
  UB and O(n) caches.
- The project is open under GPLv3 and continues with VienDesu! Porting
  Team.

## Credits and components

- **VienDesu! Porting Team** — reverse engineering, engine, tools, the
  Russian localization (the first one);
- **SDL2** (zlib) — window, audio, input;
- **stb_truetype, stb_vorbis** (public domain, Sean Barrett) — fonts and
  Ogg Vorbis;
- **IPAfont** (© CITPC, IPA-1 license) — mincho/gothic, as in the PC
  reference;
- **Noto Sans JP** (SIL Open Font License 1.1) — fallback font sets;
- **AE - VN Tools** (© 2007–2014 WinKiller Studio & Contributors) — the
  reference implementation of the `.pd` format, used to validate the
  round-trip.

## Legal

The repository contains only our own code and documentation. Game assets
(scripts, graphics, sound) are copyrighted and **not** part of the
repository: point `--gamedir` at your own copy. Ready-made translated
scripts and reference sources of third-party tools are not distributed
either. Exceptions:

- `engine/assets/ipam.ttf`, `engine/assets/ipag.ttf` (IPAfont © CITPC,
  IPA-1 license, terms in `engine/assets/IPA-FONT-LICENSE.txt` and
  `Readme_IPAfont00303.txt`);
- `engine/assets/NotoSansJP-Medium.ttf`,
  `engine/assets/NotoSansJP-SemiBold.ttf` (SIL Open Font License 1.1,
  text in `engine/assets/NotoSansJP-OFL.txt`);
- `engine/third_party/` — public domain (stb_truetype, stb_vorbis).

*Sadistic Medicine* and *Cross†Channel* are the works of their respective
rights holders. This project is a non-commercial engine and tooling
development; you need your own copy of the game to run it.

## License

The project code is distributed under the **GNU GPL v3** — see
[LICENSE](LICENSE). Copyleft: any derivative of the engine must stay open
and under the GPL — the license does not let anyone hide this work inside
a proprietary blob.

Copyright (C) 2026 VienDesu! Porting Team
