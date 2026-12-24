# FGOS Engine — format and internals documentation

> Language: **EN** · [RU](FORMATS.md)

> Everything known about the FGOS engine (Fgos.exe), established by reverse-engineering
> the game **Sadistic Medicine** (files dated 1997-10 — 1998-01). This document is
> the working reference of the fgos-engine project. Addresses are given for `Fgos.exe`
> (PE32, image base 0x400000, 142 848 bytes, MSVC, not packed).
> Every fact has been verified against real data; approximations are marked with the
> word "approximately".

## Table of contents

1. [Overview and game files](#1-overview-and-game-files)
2. [Scripts .psf](#2-scripts-psf)
3. [The script language and command table](#3-the-script-language-and-command-table)
4. [Boot chain and runtime semantics](#4-boot-chain-and-runtime-semantics)
5. [Graphics archives .fgf](#5-graphics-archives-fgf)
6. [Sound, video, saves](#6-sound-video-saves)
7. [Code map of Fgos.exe](#7-code-map-of-fgosexe)
8. [Sadistic Medicine script statistics](#8-sadistic-medicine-script-statistics)
9. [Data anomalies](#9-data-anomalies)
10. [Legacy and Cross†Channel](#10-legacy-and-crosschannel-the-lineage-is-confirmed)

---

## 1. Overview and game files

FGOS stands for "FGOS System" (see `Fgos.ini`: `//FGOS System INI`), a windowed
640×480 engine for visual novels. The architecture is object-oriented (C++);
the classes can be read in the exe's debug strings: `CBaseWindow`, `CBmp`
(`Load`, `CopyBits`, `MapColorsToPalette`), `CBootWindow`,
`CWallWIndow::DisplayPopupMenu`, `CFgosCompiler`, `CFgosData`, `CCmdWM`,
`CCmdCAL`, `CCmdLABEL`.

| Resource | Path | Format | Size |
|---|---|---|---|
| Engine | `Fgos.exe` | PE32 GUI, i386, MSVC | 142 848 B |
| Launcher | `Main.exe` | plays `logo.avi`, launches Fgos.exe | 24 576 B |
| Config | `Fgos.ini` | `ScreenWidth/Height=640/480`, `GRP=./` | 98 B |
| Scripts | `script/*.psf` | obfuscated CP932 text | 334 files |
| HiColor graphics | `16Bit/*.fgf` | 24-bit BMP container | 8 archives, 137.7 MB |
| 256-color graphics | `8Bit/*.fgf` | 8-bit BMP container (palette) | 8 archives, 47.0 MB |
| Sound | `Sound/*.wav` | PCM 22050 Hz, 16 bit, mono | 117 files |
| Video | `opening/ending.avi`, `LOGO.AVI` | AVI RLE 8bpp + ADPCM | 45 MB |
| Saves | `System/*.SAV` | flags with the FGOS signature | 3 files |
| Help | `SM.HLP` | WinHelp (Win95 on-line manual) | 1.3 MB |

**Releases.** Per VNDB (v8106), the game has exactly two releases, both Windows: the
original `SADISTIC MEDICINE` (1998-02-13, FlyingShine/PIL, r16389) and `Nabiki No Kajitsu
-Sadistic Medicine Plus-` (2000-12-08, r16390); no PC-98 version exists.
The analyzed dump is the **original 1998 release**: all files are dated
1997-10 — 1998-01, and there are no files dated 2000+. The reference screenshots on VNDB were
taken, in all likelihood, from Plus: the click indicator is 25×21 (in our `system.fgf`
the `sf-001/002` sprites are 40×26), and there is furigana over 禍々しい — the kanji
禍 does not occur even once in the dump's scripts (the release texts were partly rewritten).

## 2. Scripts .psf

### 2.1. Obfuscation

The only protection is **bitwise inversion of every byte (XOR 0xFF)**:

```
disk:  d0 7d 9d 7d ae 7d af | f2 f5
XOR:   2f 82 62 82 51 82 50 | 0d 0a
text:  / Ｃ ２ １ \r\n      (scene header label)
```

Confirmed in code: the loader `0x406A70` reads the file into a 0x80000 buffer,
inserts a start marker `0x01` and an end marker `0x02`, then the loop at **`0x406AC8`**
performs `not dl` on every byte.

### 2.2. Line-splitting rules (per the engine code)

After deobfuscation the engine scans the buffer (`0x406AD3`):

- `0D 0A` (CRLF) → replaced with `00 00` — the line separator;
- a lone `0xFF` byte → also replaced with `00 00` (the second separator);
- `0x02` — end of the buffer;
- `0x00` bytes at the start of the buffer are skipped (this is the `0x01` marker + alignment).

The text encoding is **CP932 (Windows-31J)**. Decoder: `bytes ^ 0xFF`, then
CP932 → Unicode.

### 2.3. Tokenizer (`0x406BF0`)

Line parsing order (fully reproduced in fgos-engine):

1. the line starts with `/` → a comment;
2. the line starts with `:` → a label definition;
3. the first two bytes are a valid CP932 pair (checked against the lead/trail byte
   table at `0x426D71`) → **text** (narrative/dialogue line);
4. the line starts with `&` → text with a player-name marker;
5. otherwise: the first word is matched against the table of 25 tokens
   (pointer array `0x4208D8..0x42093C`, strings at `0x420870`). Matching is
   **prefix-based** (an strstr search at `0x414440` + the requirement that the
   position be 0, see `0x406BC0`); the index goes into the jump table `0x408A74`;
6. **unknown commands are silently skipped** (the function `0x406B80` returns
   a pointer to the next line) — this is the original's behavior.

## 3. The script language and command table

### 3.1. Syntax

```
/ＳＤ２６                      ← comment (often full-width characters)
　この商社が絡んだ大規模麻薬密輸ルートの… ← text (CP932 line)
TL                              ← append the accumulated block to the NVL window + wait for a click
CDP 3 1                         ← music
GO 0 / GL 153 0 / GI 1          ← CG #153
:smm                            ← label
IF $CD = 1 :smm                 ← conditional branch
JF s1a                          ← jump to the file s1a.psf
CS 質問 《選択肢１》 《選択肢２》 ← fork → $B = 1|2
$F6 = 1                         ← assignment
&姓& と &名&                    ← player name substitution
```

### 3.2. Command table (25 tokens, found at `0x420870`)

Frequencies are across all 334 Sadistic Medicine scripts.

| # | Token | Frequency | Purpose |
|---|---|---|---|
| 0 | `TO` | implicit | text-line handler (CP932 lines and `&`); never occurs literally |
| 1 | `TC` | 8 | centered text (the next block is drawn centered) |
| 2 | `TH` | 1069 | append the block to the NVL window **without** waiting for a click (lines come in one batch followed by a TL) |
| 3 | `END` | 1 | end of the script |
| 4 | `:` | — | label prefix |
| 5 | `JP` | 50 | `JP :label` — jump to a label |
| 6 | `IF` | 118 | `IF $X = V :label` — a condition (equality; V is a number or `$Y`) |
| 7 | `$` | — | `$X = V` — assignment |
| 8 | `WM` | 8 | `WM <title> <type>` — system window/menu (see §4.2) |
| 9 | `#G` | 72 | marks the next assignment as persistent (SYSTEM.SAV); in scripts as the pair `#G $CM` + `$CM = 1` |
| 10 | `GL` | 1236 | `GL NNN M` — load CG #NNN from event.fgf (the name `NNN.bmp`) |
| 11 | `GI` | 1236 | `GI 0|1` — show the CG: 1 = transition with a fade (954 uses), 0 = immediately (280 uses); see §3.2.1.1 |
| 12 | `CDP` | 353 | `CDP N M` — BGM: **CD-DA track #N** via MCI `cdaudio` (M is the loop flag; BGM has no file path, see §6.1) |
| 13 | `CDS` | 489 | stop BGM |
| 14 | `WVP` | 657 | `WVP N M` — sound/voice #N (`Sound/NN.wav`) |
| 15 | `WVS` | 179 | stop sound |
| 16 | `JF` | 401 | `JF file` — jump to the file `file.psf` |
| 17 | `GO` | 1235 | `GO 0` — reset the current graphics |
| 18 | `AW` | 3 | `AW $X` — apply a setting (after a WM selector) |
| 19 | `TL` | 11647 | append the text block to the NVL window + wait for a click |
| 20 | `TP` | 4142 | end of the NVL window page: wait for a click → clear the window |
| 21 | `CS` | 36 | fork: question + 2 options in 《…》; **the result → $B**. Reverse engineering: stub 0x40895d → 0x405860 → parse 0x4058e0 with the format `'%s %s %s %s'` (0x420618) — option tokens are saved WHOLE (the leading `　`, the `《》` brackets, and the author's padding — the script itself aligns the closing-bracket column). Execution: vtable[0] 0x405880 → 0x40fd20 — the choice window clears the text window (0x40fa00), the question → row 0, the options → rows 1/2 of the buffer (+0x510/+0x54c/+0x588), selection = −1 (+0xd28): there is NO highlight before input. Geometry (1998 reference): question — text row 1 from x=16, options from x=40 (the leading `　` is rendered), baselines 34/66/96, pitch 30. The backdrop is a CG without a scrim (O0.psf: GL 238 — a black 640×394 CG with a baked-in "several alternatives" label and a double underline, CG rows 338–357/363/366 → screen 369–388/394/397, the core 255−64=191 vs 188 in the reference) + GI 1 plays over the choice. Font 24px (24 cell: the O0 variant = 24 cells = 576px, measured 575±3), pitch 30 |
| 22 | `FC` | 0 | not used |
| 23 | `RM` | 2 | apply settings / restart the mode |
| 24 | `MVP` | 1 | `MVP ending` — video (ending.avi) |

**Dead commands** (present in scripts, absent from the engine table → skipped):
`RL` (3), `CO` (2), `WPS` (3), `TTL` (1), `FLOG` (1), `ENDING_FLOG` (1).
The exe contains the strings `CmdCal::Run` without a `CAL` token — the class was compiled, but
never wired up.

### 3.2.1. NVL mode of the text window (checked against the VNDB reference)

The game renders text in **NVL** mode ("novel", not an ADV box at the bottom of the
screen) — confirmed by screenshots from VNDB (640×480 frames, CG #104/105, the
laboratory scene from `s2.psf`, block `GL 105`; the screenshots were taken from the
2000 Plus release — see "Releases" in §1):

- text **accumulates** in the window from TL to TL (the reference frame shows lines
  from two different TL blocks); the window holds **13 lines** — exactly
  `G_TEXT0..G_TEXT12` from the exe's global list (`0x4206E8+`);
- **TP** — end of page: wait for a click, then clear the window;
- **TH** — append without a click (a hypothesis from structure: always stands between
  two text lines, ~1/11 of TL's frequency);
- auto-wrap: 4239 of 4299 pages fit within 13 lines; overflow (60 pages,
  including one 94-line page in an end block) requires an implicit page break
  (click → clear → continue);
- rendering parameters (measurements on reference frames, the engine reproduces
  them): white font ~23px — mincho (in the original ＭＳ 明朝, see §3.2.2) — with a
  dark 1px outline, top of the first line
  y≈11, line pitch 30px, left margin ~11px (lines with a leading full-width
  space from the scripts start at x≈35), the whole screen evenly dimmed
  ~40% toward almost-black (α≈0.38–0.39, color (0,0,10));
- the "click to continue" indicator (checked against screenshots of the
  1998 original and the disassembler): **inline after the end of the current line**,
  not at a fixed point of the screen. Position (script window, `0x40fac0`/
  `0x40fc20`): x = margin + column·char_width (= the text cursor); vertically
  **the cell's top aligns with the top of the line's glyphs** — measured on a
  PC reference capture (2×, calibrated against the text): row 0 (baseline 31,
  glyphs from y=12) → dst.y ≈ 12.5, i.e. **baseline − 19** (the
  disassembler's "margin + row·height" formula gives 20 — the discrepancy is
  explained by a different origin, verified pixel-wise). The sprite's ink in the
  26×26 cell: x=1..24, y=1..24 — the icon covers the line's strip entirely: the
  antenna at the glyph tops, the CLICK caption at the bottom edge (naive
  drawing from the baseline makes it sag by the line height — as in the port's
  first iteration). **sf-001** ("CLICK", 40×26) is shown while waiting after TL
  (window states 2/3), **sf-002** (a sheet of paper) — while waiting after TP and
  on page overflow (states 4/5: "a click will turn the page"); blinking — the
  counter `[obj+0xd5c]` counts from zero upon entering the wait (`0x40fa8a`),
  toggling at
  ≥10 ticks of the 30-ms UI ticker (states 2/3 → `0x40e97e` = **300 ms**)
  and >10 ticks (4/5 → `0x40e9a8` = **330 ms**). On reference
  frames of the 2000 Plus release
  a 25×21 document icon is visible — an inter-release graphics difference;
- furigana (ruby) over kanji is visible on reference frames (まがまが over 禍々しい);
  in our dump's scripts (the 1998 original) no ruby encoding was found, and the
  kanji 禍 does not occur even once — the Plus release's text was partly rewritten
  and is longer.

### 3.2.1.1. The CG display transition — the `GI` command (reverse engineering of the shipped Fgos.exe)

The PC reference's (Plus) user frame with the lantern's "erased top" is a
**mid-transition snapshot**, not a permanent filter over the backgrounds: static frames
of the same scene (VNDB, CG #200) show an even dim without the black top.

The chain in the exe (dispatcher table `0x408a74`, confirmed byte-for-byte against
the shipped binary):

- the `GI` token handler `0x40879f` → `operator new(0x10)` `0x413620` →
  the constructor `0x4059f0` (vtable `0x41e088`, id in `+4`, the `%d` argument in
  `+0xc`; parsing — slot `[vtable+4]` = `0x4059b0`, `sscanf("%s %d")`);
- execution — the run stub of slot 0 (`0x405a10`): `0x410770(gfx, mode)`;
- `0x410770`: mode 1 → `0x402560` case 1 → **`0x401f90`** (fade-in);
  mode 0/2 → the same call + a 640×456 blit (`0x280×0x1c8`) of layer 0 → screen;
- `0x401f90`: state `gfx+0xdc = 6`; palette sync — over 236 entries
  (= 256 − 20 system ones), each channel's starting value is **`target & 0xF`**
  (the low nibble), three copies (context/screen/layer); in the truecolor branch
  (flag `ds:0x425928 == 0`) the screen buffer is zeroed with `rep stos`;
  (flag `ds:0x425928 == 0`) the screen buffer is zeroed with `rep stos`;
  `SetTimer(hwnd, 0, 3ms, NULL)` — the ticker for fades/movies (an engine one);
  **the UI ticker is a separate `SetTimer(hwnd,0,30ms,0)` @`0x40234d`, id in
  `[obj+0xd4]`** (started from 7 UI entry points, killers `0x40ea2b/
  0x40f1ca/0x40f7ed`): the CLICK blink lives on it (10×30 = 300 ms,
  the earlier "Win9x calibration ~50 ms → 500 ms" was an error —
  wine honors the 30-ms ticker, which is exactly what the user observes);
- the state-6 tick (`0x402170`): each channel of each entry **+16 with clamping to
  the target**, mirrored into the screen palette, RealizePalette; the counter `gfx+0xd8`,
  on the 15th tick → state 9 (`0x40232b`) — KillTimer, EnableWindow(hwnd,1)
  (input is blocked while the window is in transition), resumption of the executor
  (`0x40a130`). Total: **15 ticks ≈ 0.75 s**, the image "develops"
  in steps of 16 levels per channel; dark colors reach the target sooner than
  bright ones;
- state 7 (`0x402340`, SetTimer 30 ms) — the reverse fade (−16 toward zero),
  started at scene-change points; mode 2 (`0x40259f`) — an instant switch
  (a shared palette applied to layers 1–15 and the screen + a blit). Layers 1–15
  (`gfx+0x4c[i*4]`,
  `0x401f60` — indices 0..15) are the mechanism of the Plus release's smooth
  crossfades (what the Plus reference frame shows is precisely the spatial variant —
  an "expanding glow" from the lantern, per-pixel α from 0 to 1.0);
  the details of how they are filled were not carried to completion in the
  reverse engineering of the 1998 binary.

**The same ticker — the WM window fades**: every WM window's
constructor ends with the pattern `EnableWindow(hwnd,0)` + `push 1; call 0x402560`
(the router: case 1 → `0x401f90` fade-in; case 2 — instant; case 0 — a
snapshot object) + the global marker `0x4253cc=6` — call sites: `0x404a03` (the
type-10 menu), `0x40c923` (name input, type 6), `0x40aa77` (補足説明 15),
`0x40afd3` (ロード 14), `0x410b95` (設定 13), `0x411d29` (おまけ 12),
`0x412b91` (the toolbar, 11). **The script window (type 9, ctor `0x40df10`) is
the only one without a fade on creation.** Closing is `0x402340` (state 7, the
tick at `0x402380`: channel `v ≥ 0x10 ? v−0x10 : 0`, the truecolor branch — the same
math on RGB bytes; the 15th tick → state 10 → KillTimer, `0x40a130`, destroy
`0x401390` + PostMessage): menu item activation `0x405318` (after
EnableWindow(0)), the 戻る buttons `0x40ad84` (補足説明)/`0x40b159` (ロード)/
`0x410d30` (設定)/`0x412990` (おまけ), 決定 in name input `0x40d6c1`, closing the
script window `0x4100fb`. The fade-in is symmetric: the channel's starting value is
`target&0xF`, the tick at `0x402170` (+0x10 with clamping to the target; the truecolor branch
`0x40227c` — per-pixel), the 15th tick → state 9 → KillTimer +
`EnableWindow(hwnd,1)` + a repaint. The Win9x WM_TIMER period is ~50 ms (the same
calibration) → **~750 ms per direction**, with the screen fully black between windows.
Popups (the context menu, confirmation dialogs) are not faded.
Dark channels reach the target sooner than bright ones (fade-in) and die first
(fade-out) — a stepped curve, not an alpha scrim.

CG placement and scene dimming (reverse engineering of the binary + photometry of a
reference frame of the 1998 release supplied by the user):

- **Geometry — 1:1, no scaling.** The exe has no Stretch function at all;
  `CBmp::CopyBits` (`0x4042e0`, rep movsd) copies
  per-pixel. The 640×394 event CGs land into the 640×456 layer as-is,
  vertically centered: **y=31**, with black letterbox bars 0..30 and 425..455
  (the layer blitted to the 640×456 screen, the toolbar occupying rows 456..479). Confirmed
  by 2-D correlation of the reference (capture at ~×1.975, a toolbar fiducial): native
  placement centered at (322,227); the 640×394→640×480 stretch the
  engine applied earlier was an error (see also "Plus" below).
- **Scene dimming is subtractive**: `0x4027f0(level)` — for every channel of every
  palette entry 0..235 (8-bit) / of every pixel (the truecolor loop
  `0x402970`, stride 3): `v < 16·level → 0, otherwise v − 16·level` (in the code —
  `v += byte(240·level)`, since 240 ≡ −16 mod 256). The scene runs at
  **level 4** ("push 0x4" before the calls at `0x40e9ea`, `0x40eca0`,
  `0x4027b8`) = **−64 clamped to zero**: shadows collapse into pure black,
  the CG's warm midtones survive. The reference frame's LUT: raw−ref =
  63.5–64.4 across the entire brightness range (the linear approximation
  0.906·v−50.8 is a blur artifact of the capture). Entries 236+ (the static
  text colors 246+) and the toolbar (a separate child window) are untouched by the dim.
- **The canonical VNDB frames are another release**: a dim of ×0.615 toward (0,0,9),
  without black collapse and without a letterbox — the render path of the 2000
  Plus release; calibrating the dim from them was done against
  someone else's binary. The
  user's reference (the same md5 `f71ce7a1…`) shows −64 + a letterbox.

The engine reproduces the 1998 release's mechanism: `GI 1` →
`Host::show_cg(1)` starts a fade of `min(target, (target&15)+16·t)` on 50-ms ticks; it is
applied to the CG+dim−64 composition (text and the toolbar are not dimmed — in the
8-bit original the fade touches palette entries 0..235, the static text colors 246+
are untouched; photometry of the toolbar in a mid-transition reference frame
confirms it: marble at full brightness, RGB (139,120,101) vs our
(136,119,101)). The CG is placed 1:1 centered in the 640×456 layer (letterbox).
The final check of a resting frame against the user's reference (in capture
coordinates, without the text zone): **mean|diff| = 0.4/255, p95 = 2**; the toolbar
(132,117,99) vs (131,115,98). The executor **is not paused** — `0x410770`
returns control immediately (eax=1), and the script proceeds to the first text
wait while the transition plays: the reference frame shows line 1
「薄暗い水銀灯。」 over the still-developing CG #200 (in S1.psf `GI 1` stands
BEFORE the text). Input is blocked — the analog of `EnableWindow(hwnd,0)` in state 6 /
`EnableWindow(hwnd,1)` in state 9: the CLICK indicator is hidden and clicks
are ignored until the 15th tick. `GI 0` — immediate. Screenshot hooks: with
`--screenshot-dir`, at the middle of the transition a `fade_mid` frame is written
(check: implied tick 6.94 on the tick-7 frame); `FGOS_FADE_SHOTS=1` captures all ticks
`fade_t0..t15`. A note about dark CGs: the clamp only affects channels brighter than
16·t, so the dark CG #200 after the −64 dim (values ≤ 128) reaches its
target by about tick ~7 — the visible development fits into the first ~5 ticks.

### 3.2.2. The text font

The original engine **contains no font of its own** — there is not a single font file
on disk. Text is drawn via GDI: the imports of `Fgos.exe`
list `CreateFontIndirectA`, `TextOutA`, `SetTextColor` (GDI32), and in the
string table next to the `CFontText` class's methods (`CFontText::
OutPutString()`) lies the typeface name — **`ＭＳ 明朝`** (MS Mincho, file offset
`0x1E960`). In other words, on a 1998 player's machine text was drawn by the Windows
system mincho font.

The port uses the closest freely available counterpart — **IPA Mincho** (IPAfont Ver.3,
TrueType, JIS X 0213:2004 coverage), shipped with the engine in `engine/assets/ipam.ttf`
(IPA-1 license, texts — in `engine/assets/`). The lookup chain: `--font` /
`FGOS_FONT` → the bundled `ipam.ttf` → the system `ipafont-mincho` → `ipafont-gothic`
(a fallback with a different style) → unifont → `msmincho.ttc` on Windows.
`NotoSansSC` was removed from the chain deliberately: a Chinese font silently
substitutes Chinese glyph variants for kanji.

### 3.3. Variables

- `$A` — the WM selector's result; `$B` — the CS result; `$I` — the main-menu item;
- `$F1..$F12` — route flags (checked in the `C*.psf` files);
- `$CD` — the episode number, `$CN/$CM/$CB` — ending flags, `$J`, `$I`, `$B` — choice counters;
- `$TOOL`, `$NOVEL` — interface settings (window/speed);
- `&姓&`/`&名&` — the player's surname/given name (input via WM type 6).

## 4. Boot chain and runtime semantics

### 4.1. The startup chain (reconstructed from start.psf)

```
start.psf
  WM メインメニュー 10        → the user's choice is written into $I
    $I=1 :NEWGAME → WM 名前設定 6 (name input) → JP :MAIN
    $I=2 :LOADGAME / 3 :OMAKE / 4 :SYSTEM / 5 :HOSOKU / 6 :QUITGAME(END)
  :MAIN
    WM ウィンドウだ 9  → $NOVEL = $A
    WM ウィンドウだ 11 → $TOOL = $A
    AW $NOVEL
    JF co1
co1.psf:  IF $CN = 1 :co2 (best-end flag) → co2 | JF s1
s1.psf:   scene 1 (CDP 11, GL 200, text, …)
```

The command handler classes create objects (see the jump table `0x408A74`):
for example, cmd[0] `TO` → malloc(0x110) + ctor `0x4062E0` — a text object with
a buffer for ~256 characters; the global text slots — `G_TEXT0..G_TEXT12`,
`G_NAME1/2`, `G_TEXTLINE`, `G_TEXTFIGUR` (strings `0x4206E8..0x4207D8`).

### 4.2. WM types

| type | Screen | Result |
|---|---|---|
| 6 | 名前設定 — player name input (type-6 window, CTextWindow) | surname/given name for `&姓&`/`&名&` |
| 9, 11 | novel style / toolbar selector | `$A` |
| 10 | メインメニュー — the main menu (type-10 window, see §7.2) | `$I` (1..6) |
| 12 | おまけ — CD player + CG gallery (type-12 window) | — (`JP :HEAD`) |
| 13 | システム設定 — settings (type-13 window) | — (`JP :HEAD`) |
| 14 | ロード — loading a save (type-14 window) | — (`JP :HEAD`) |
| 15 | 補足説明 — help (type-15 window) | — (`JP :HEAD`) |

Main-menu routing — start.psf `:HEAD`: 1→new game (WM 6 → WM
9/11 → `JF co1`), 2→WM 14, 3→WM 12, 4→WM 13, 5→WM 15, 6→exit (handled inside the
menu window, see §7.2).

### 4.3. Sound mapping

`WVP N` → the file `Sound/NN.wav` (single-digit numbers are zero-padded to two
digits: `WVP 71` → `71.wav`; the range `00.wav`–`123.wav`, with gaps;
formatted by the engine as `sound/%s.WAV`). `CDP N` is **not a file**, but a
physical CD-DA track number (MCI `cdaudio`, TMSF; "track 1" is the silence
slot, the music tracks are 2–17). Details and addresses — §6.1.

## 5. Graphics archives .fgf

A container with a fixed header of **0x13A14 bytes** (the same for any
number of entries):

| Offset | Size | Contents |
|---|---|---|
| `0x0000` | 4 | entry count N (DWORD) |
| `0x0004` | 0x4B0 | reserved (zeros; in 16-bit files padding with 0xFF from 0x18) |
| `0x04B4` | 4×N | entry sizes (DWORD) |
| `0x0960` | 0x104×N | names: DWORD(0) + a name NUL-padded to 0x100 |
| `0x13A14` | … | data: BMP files back-to-back; entry i starts at the cumulative sum of the sizes |

- Names in `event.fgf`: `000.bmp`…`238.bmp`; in `system.fgf`: `sf-001.BMP`…`sf-030.BMP`.
  The separate "screen" archives are not title screens, but **confirmation dialogs**:
  `title.fgf` = `tf-001` (a 240×120 panel "タイトル画面に戻ります。/ Return "Main
  Title" ?...") + `tf-002/003` (YES × 2 states) + `tf-004/005` (NO × 2
  states); load/save/name/quit.fgf are built the same way (§9). The screens themselves
  (title, load, settings) are drawn by engine windows from `system.fgf` sprites
  (§7.2). GL references entries by number.
- The BMPs are standard (BITMAPINFOHEADER): `16Bit/` — 24-bit 640×394 (CGs) and UI;
  `8Bit/` — 8-bit with a palette. No compression.
- `event.fgf` has 239 slots, of which 168 are real CGs, the rest are 1×1
  stubs (the engine treats them as "no CG").

## 6. Sound, video, saves

### 6.1. Audio architecture of the original Fgos.exe

The `WINMM.dll` import contains **only** `mciSendCommandA`, `mciGetErrorStringA`,
`auxGetNumDevs`, `auxGetDevCapsA`, `waveInGetNumDevs`. No `waveOut*`, no
`midiOut*`, no DirectSound, no `PlaySound`: the engine has no PCM output of its
own at all — all sound goes through MCI. There are exactly three paths:

| Path | MCI device | Source | Commands | Implementation |
|---|---|---|---|---|
| BGM | `cdaudio` (OPEN_TYPE 0x2002; `MCI_SET` TMSF=0xA) | **a physical CD-DA track** | `CDP N M`, `CDS` | `0x40bb80`; the loop — MM_MCINOTIFY `0x40bd40` per the flag `[obj+0x414]` |
| SE/voice | `waveaudio` (OPEN_TYPE\|OPEN_ELEMENT 0x2200) | the file `sound/NN.wav` | `WVP N M`, `WVS` | `0x40bec0` (a singleton object `0x42580c`, one device at a time); the loop — `0x40c0c0` per the flag `[obj+0x110]` |
| video | an auto device by the `.avi` extension | `opening.avi`, `ending.avi` (LOGO.AVI — launcher only) | `MVP ending`, autoplay | windows of the classes `MOVIE` (320×240 @160,120, WinMain `0x40957d`) / `MOVIE2` (640×480 @0,0, `0x410840`); WndProc `0x409ab0`/`0x409b70` — the end on MM_MCINOTIFY or a **left-click skip**; the format — §6.3 |

Opcode handlers: `CDP` `0x40a0d0` (writes the current track into the global `0x4257ec`),
`CDS` `0x40a130`, BGM restart `0x40a180` (replays the track from `0x4257ec`),
`WVP` `0x40a220` (receives the ready-made file name), `WVS` `0x40a290`. Each
handler queries the options manager before calling the player (`0x4071e0`,
object `0x4259d4`) with a descriptor from `.data`: BGM — `0x420118` (the label 「ＣＤＤＡ」,
the choice 「ＯＦＦ」/「ＯＮ」), SE — `0x420128` (「ＷＡＶＥ」); when the option is off
the MCI call is simply skipped, but the track number is still remembered.
The title music is also CDP, but not from a script: the menu window, once created,
calls the handlers themselves — CDS (`0x404c14`) and **CDP 7 1** (`0x404c2a`),
i.e. the title theme = **CD-DA track 7** on a loop (§7.2).

**Conclusion:** the original has no file path for BGM — music exists only
as Red Book tracks 2–17 on the disc (`Sound/` — 117 short mono SEs at 22050 Hz,
max. ~20 s). Playing the music without a physical CD is possible only from the
outside: a virtual drive with Red Book (cdemu/DAEMON Tools + cue/bin), or a patch/
hook of `mciSendCommandA` (IAT) emulating `cdaudio` via WAV. Our port solves this
in a regular way — the mixer reads `CDDA/trackNN.wav` (README, "Music").

**The hook is implemented**: `tools/winmm_proxy/` — a local
32-bit `winmm.dll` (placed next to `Fgos.exe`; the loader picks it from the
application directory before the system one). `mciSendCommandA` intercepts
OPEN `cdaudio` → a fake id `0xC0DA0001`, `MCI_SET`/`MCI_STATUS` (track
LENGTH → a TMSF "till the end", NUMBER_OF_TRACKS → 17) are emulated, `MCI_PLAY`
(from = track) plays `CDDA\trackNN.wav` through the real MCI waveaudio, and
when the track ends it sends `MM_MCINOTIFY` to the engine (lParam = the fake id) —
the engine replays play itself, i.e. the `CDP N 1` loop works as on a CD.
Everything else (WVP/AVI/aux/waveIn) is transparently forwarded to the system winmm
(loaded by full path). Built without the CRT (only kernel32+user32),
the routing core is covered by a native test. Details —
`tools/winmm_proxy/README.md`.

**The full export set is mandatory**: the fake takes over the
name "winmm.dll" for the whole process, so kernelbase (delay-load
`DefDriverProc`) and mciwave (`mciSetDriverData`) resolve their imports
into it as well — the first version with 5 exports crashed both the game and the harness.
Now the DLL exports all 186 named winmm functions (the reference —
the `winmm.spec` builtin Wine module): 181 generated jmp-thunks into the
real library + 5 C functions; `check_exports.py` compares the export
table against the spec one-to-one after every build.

### 6.2. Miscellaneous

- **WAV**: PCM 22050 Hz, 16 bit, mono — no conversion needed.
- **DSF**: the exe has `CFgosCompiler::Start`, `.DSF` and `.\%s\%s%s` — the engine
  compiles PSF into memory; no .dsf cache ships with the game.

### 6.3. The AVI format (full reverse engineering + implementation)

Both movies are AVI 1.0 without index tricks; **LOGO.AVI needs no touching** —
only the launcher `Main.exe` uses it.

| | opening.avi | ending.avi |
|---|---|---|
| size | 320×240, 15 fps, 900 frames (60 s) | 640×480, 15 fps, 3420 frames (228 s) |
| video | `vids`/handler `RLE `, BI_RLE8 (comp=1), 8 bpp, bottom-up DIB, a 256-color palette in strf (40+1024 B) | the same |
| frames | 628 non-empty keyframe chunks `00dc` (all with AVIIF_KEYFRAME) + 272 zero ones (AVIIF_LASTFRAME, "frame unchanged"); the first 15 are static | 3406 + 14 |
| audio | `auds`, **MS ADPCM** (tag 2), stereo 22050 Hz, blockAlign 1024, 60 chunks `01wb` of 22528 B (22 blocks) | mono 22050, blockAlign 512, 228 chunks of 11264 B |
| strf audio | 50 B = WAVEFORMATEX(18) + 32 B of MS ADPCM extension: wSamplesPerBlock=**1012** + 7 coefficient pairs (the standard 256/0, 512/−256, 0/0, 192/64, 240/0, 460/−208, 392/−232) | the same |

**The MS ADPCM block** (verified byte-by-byte against ffmpeg, a 100% match on
both files): the header fields alternate per channel rather than running consecutively —
`[predL][predR][deltaL:i16][deltaR:i16][s1L:i16][s1R:i16][s2L:i16][s2R:i16]`
(stereo, 14 B; mono — `[pred][delta:i16][s1:i16][s2:i16]`, 7 B; total 7 B per
channel, which gives wSamplesPerBlock = (blockAlign/ch − 7)·2 + 2). The first two
samples per channel are s2, then s1. The nibble area: **one byte = one moment
in time** — stereo packs L into the high nibble and R into the low one; mono — two
adjacent samples (the high one first). The predictor = (s1·c1 + s2·c2)/256 **with
truncation toward zero** (a >>8 shift gives a ±1 discrepancy on negative
sums); the delta adapts via the table {230,230,230,230,307,409,512,614,
768,614,512,409,307,230,230,230} with a >>8 shift, minimum 16.

**RLE8 frames are independent** (every non-empty chunk is a full bitmap: EOL per
row + EOB), zero chunks are a repeat of the previous one; random access and
frame-desync recovery are trivial (idx1 provides keyframe flags).

**Playback in the original** (disasm): WinMain, right after creating the main
window (class `FGOS`, "SadisticMedicine"), creates a child window of the class
`MOVIE` 320×240 at (160,120) — native size, centered — and plays
`opening.avi` (the string `0x420ca0`, the call @`0x40957d`) through the player object
`0x4257f0`: MCI_OPEN(element, auto device by extension) → MCI_WINDOW
(0x840) → MCI_PLAY (0x806, MCI_NOTIFY) @`0x40b8e0`, with a blocking
GetMessage pump. The script command `MVP <name>` (internal id 9,
handler `0x405e50`) does an sprintf `"%s.avi"` (`0x4212b0`) and opens a window
of the class `MOVIE2` 640×480 at (0,0) — full-screen (@`0x410840`), without its
own pump: the app state `0x4253cc=4` gates input until the end. The WndProc of both windows
(`0x409ab0`/`0x409b70`): **MM_MCINOTIFY (a natural end) and
WM_LBUTTONDOWN (skip) are treated identically** → DestroyWindow + MCI stop (`0x40b9b0`)
+ close (`0x40b8c0`) + PostMessage to the main window (0x401 for opening / 0x402 for
MVP). In the shipped scripts the MVP command is not used even once — ending.avi
is not started from a PSF.

**The port** (`engine/src/movie.cpp`, without FFmpeg/pl_mpeg — its own mini-stack):
a RIFF demuxer (hdrl/strl/movi + keyframe flags from idx1), an RLE8 decoder,
an MS ADPCM decoder (both verified against ffmpeg: video pixel-exact on 10 control
frames of both movies, audio byte-exact on all 7.7 million samples). Output:
the software mixer's `Movie` slot (a full PCM buffer, Q8 resampling),
the video master clock is the audio channel's position (no drift over 228 s); when
no device is present — the wall clock. `GameHost::play_movie` — a blocking
loop like wm_fade_run: a 1:1 blit (opening centered on black, MVP — the
full frame), left-click skip as in the original (+Esc as a port convenience),
headless — a no-op (`FGOS_MOVIE_SHOTS=1` captures frames 0/middle/last).
Hooks: a boot-opening before the menu (the FGOS dialect, `FGOS_NO_MOVIE=1` — an
opt-out the original does not have), `MVP name` → `<name>.avi` from the game root;
the CC loop flag is reproduced, but playback is blocking for now (in cc.exe
MVP/MVS are presumably concurrent — to reconsider when Cross Channel data
becomes available).

### 6.4. The .SAV format (fully reverse-engineered; the CFgosData class)

All four save files are one container (verified on the PC reference's live
saves; the writing is byte-compatible):

```
"FGOS <KIND> DATA FILE V1.0" 0x00      ; header, ASCII+NUL
DWORD count                            ; number of slots
count * 120 bytes                      ; entries
```

An entry (120 bytes):

| offset | field |
|---|---|
| +0 | DWORD type: 0 = slot not occupied, 1 = int, 2 = a CP932 string |
| +4 | name, NUL-padded, up to 31 characters ("G_SCRIPT", "A", "CG_17"…) |
| +36 | value: int — a DWORD; string — CP932, NUL, up to 83 bytes |

The four kinds (`CFgosData` holds two live variable tables: this+0x00 —
the system one with 26 slots, this+0x20 — the game one with 256; Fgos.exe 0x4076b0/0x407960):

| file | slots | names | meaning |
|---|---|---|---|
| `System/SYSTEM.SAV` | 26 | `A`..`Z` | script variables that live between runs; read on startup (created if missing), **written on exit** (0x4096b3 case 2). `C`/`D` — the protagonist's surname/given name (name input commits here: the options 0x420c20/0x420c1c) |
| `System/GAME%d.sav` | 256 | `G_*` and others | state for resuming; `%s%d.sav` with "./SYSTEM/GAME", d = 1..10 on the screen (FILE01–FILE10), d = 0 — the toolbar's "<<" quickload slot |
| `System/CLEAR.SAV` | 26 | `CA`..`CZ` | cleared-endings flags |
| `System/CG.SAV` | 100 | `CG_00`..`CG_99` | viewed-CG gallery flags |

The game entry's contents (the orchestrator 0x407e80 + the reference's live
save):
`G_SCRIPT` (the script file name), `G_STEP` (the index of the last executed
node — the original's parser keeps one node per meaningful line; comments/
empty lines/`:label` are skipped; the seek on load — 0x408ae0, walking
the linked list), `G_FGFNAME`, `G_GRPINDEX`/`G_GRPNAME` + `G_GRPLASTLOAD` (which
CG to show: with G_GRPLASTLOAD=1 — by the index from **event.fgf**, a hardcoded
sprintf "%s.fgf","event" @0x408402), `G_CDTRACK` (the CD-DA track), `G_TIME`
(the save's unix time), `G_NAME1`/`G_NAME2` (a snapshot of the name for the slot list),
`G_TEXT0..G_TEXT12` (the 13 lines of the NVL page), `G_TEXTFIGUR`, `G_TEXTLINE`
(the number of lines on the page), `G_FIG`, `G_LIN` (the text window's internal
counters), `TOOL` (the toolbar), `NOVEL` (auto mode). The slot-list line:
`"%s %s%s %d/%02d/%02d %02d:%02d"` (0x421090) = a FILE label, the name, the date;
an empty slot — `"%s ｜データがありません｜"` (0x421074). A check of the reference's
control save: s1, node 6 (CDS,CDP,GO,GL,GI,text+TL), the page
`　薄暗い水銀灯。`, CG 200, track 11 — reproduced by our implementation
one-to-one (`--savetest`).

The screens: the right-button context menu — a **real Win32 owner-draw
popup**: the builder `0x402b40` (5×CreatePopupMenu +
InsertMenuA MF_OWNERDRAW, the menu is rebuilt on every click),
TrackPopupMenu @`0x403278` (TPM_RIGHTBUTTON, the click point), WM_DRAWITEM
`0x403582`; the 100×20 rows from sf-022 (col.0/1/2 = normal/hover/pressed,
srcy = 140 − rcItem.top, a DIB flip), the submenu's 120×20 options from sf-023
(col.0 without a mark / col.1 hover / col.2 the current one with a mark),
the 310×20 slot rows from sf-025/026 (the window's x=2..312 of the sheet, natural
20px slicing — **the baked-in labels ファイル 1..10 (x=27..93) are visible
and serve as row labels**: the strokes match the PC reference 1:1 at
x0=2; the "pure marble" — a threshold-scan error
on the texture), the runtime draws ONLY the data column x≈110:
"%s%s %d/%02d/%02d %02d:%02d" @`0x421090` (surname+name concatenated,
a raw tm_year — 126 on a 2026 machine, confirmed by the reference),
empty — "－－データがありません－－" @`0x421250`; the FILE01..FILE10
table @`0x420fd8` and the format with the `%s` label @`0x421074` — of the
full-screen list, not the cascade. The font — the system ＭＳ 明朝 ~14px, solid
dark; **the hovered row's highlight is the WHITE data text**
(a capture of the save cascade with hover: the row label matches
the base sheet pixel-for-pixel in the ink; only the
data column switches); the frame — a pure-white 1px border on all sides; without
submenu arrows. Win32 placement: flush against the right of the
parent row, on overflow — shifted left to the edge (it may
overlap the menu); vertically the original flips the panel WHOLE above
the parent row (capture: the panel's bottom = the row's top − 20px); our
port, at the user's request, shifts it up MINIMALLY (top =
item_top, then top = H−201) — the panel stays at the bottom of the screen,
closer to the cursor. A left click outside the menu and the panel closes
everything (TrackPopupMenu behavior, the event is swallowed). The command map (base 0x9ca4, the classes — a byte
table @`0x40ef10` → handlers @`0x40eed4`): 0x9ca4-a7 speed E,
0x9ca8-a9 効果音 G, 0x9caa-ab BGM H, 0x9cac-bb the セーブ slots (sf-026!),
0x9d14-1d the ロード slots (sf-025), 0x9d7b WinHelpA("SM.HLP", HELP_FINDER),
0x9d7c ヘルプ, 0x9d7d 終了, 0x9d7e-7f スクリーン (F +
ChangeDisplaySettingsA, recreating the window as WS_POPUP). The dialog factory
`0x40c1a0`(parent, "IDD_DIALOG1", 0, 'save'|'load'|'title'|'quit'):
a 240×120 panel svf/lf/qf/tf-001 + YES/NO buttons 100×24 (svf-002..005,
identical in all archives); the セーブ/ロード slots are clicked in a submenu →
a dialog → YES = the action; 終了 → tf-001 "Return "Main Title"?" → the title
(the "quit" qf-001 — the window-close path 0x40978f / the ゲーム終了 of the title
menu 0x40527a). In the engine — the module `src/sav.cpp`,
`Interpreter::node_index()/resume()`, the context menu in `GameHost`
(`--savetest`, `--flowtest`, `--load-slot N`, `FGOS_OVERLAY_SHOTS=1`).

## 7. The code map of Fgos.exe

### 7.1. The toolbar — CToolbarWindow

The bottom bar is a child window of the class **CToolbarWindow** (the string
`CToolbarWindow::Create` @ `0x421400`, the window factory `0x409e12`: type 11,
allocation 0x560, ctor `0x412a90`; vtable `0x41e2d8` — 10 methods; WndProc
`0x412bb0`):

- geometry (ctor): 640×24 at **y=456** (`0x1C8`), i.e. the whole bottom strip;
- graphics: the base — **sf-006** (system.fgf, slot 0 via `0x401aa0(this,5,0)`):
  a white strip with "S/M" logos at both ends; the buttons — the sheet **sf-005**
  (slot 1, `0x401aa0(this,4,1)`): 160×192 = 4 buttons × a 48px strip
  (24px normal + 24px pressed), marble cells 145×24 with a white color key;
- hit test (`Create` `0x412b1d`): 4 rectangles x = 30+i·145 (0x91),
  width 144 (0x90), y 0..23 — the grey ends 0..30 and 606..640 are not clickable;
  the buttons' state `+0x510` (4×DWORD), the rects `+0x520` (4×16 bytes);
- drawing (`0x412e10`): per frame — `CBmp::CopyBits` (`0x4042e0`,
  a `rep movsd` blitter, the color key via the 8th argument) of the cell (0, i·48[+24])
  of the sf-005 sheet → (30+i·145, 0) of the face `+0xcc`;
- LButtonDown (`0x412e90`, a PtInRect-like `0x412fc0` ×4) sets the
  pressed state (the cell's second row is drawn), LButtonUp (`0x412f40`,
  jump table `0x412fa8`) performs the action:
  - **btn.0 "◀◀"** `0x412df0`: quickload — if `./system/game0.sav` exists
    (the `_access` wrapper `0x41c640` = GetFileAttributesA), find the script window
    (type 9), reset it (`0x40fa00`), load the variables and restore the
    page (13 entries G_TEXT0..12 of 0x3C bytes each, `0x408220`);
  - **btn.1 "◀"** `0x412d10`: `PostMessageA(hWnd_script_window, WM_LBUTTONDOWN,
    0, 0)` — a synthetic "advance" click (the window is in state 2..5);
  - **btn.2 "◀▶"** `0x412de0`: the skip flag `0x4253d0=1` + the same as btn.1;
    the flag is consumed in the script window's WndProc (`0x40ede0`: PostMessage
    WM_LBUTTONUP + reset) and in the state setters (`0x40fa40`/`0x40fbc0`:
    when the flag is set — an immediate click);
  - **btn.3 "✕"** `0x412d70`: toggle the text window's visibility (the window's flag
    `+0xd24`; hide = `0x402a20`, show = `0x4027f0(win,4)`; afterwards —
    `0x410150(win, toggle)` repaints per the state), the guard counter
    `0x426cd8` (inc/dec) against re-entrancy;
- the script window (**type 9**, ctor `0x40df10`, 0xd60 bytes) — the receiver of the toolbar's
  clicks; the window manager @ `0x4253b8` (app+0x2AC): objects `0x424340[5]`,
  hWnd `0x424358[5]`, types mgr+4; the type factory: 6=CTextWindow (`0x40c730`),
  9=the script window, 11=CToolbarWindow, 7/8 unused.

The script window's states (`+0xdc`) — pairs of setters: `0x40fa40` (2/3, TL)
and `0x40fbc0` (4/5, TP/overflow); when set, the indicator is shown
immediately (`0x426c60=1`). Indicators: `0x40fac0` (sf-001, slot 3) and
`0x40fc20` (sf-002, slot 4) — see §3.2.1. Auto mode: the WM_TIMER counter
`+0xd5c`, a tick ≥ 10 — toggle the blink; when the delay `+0xd58` ≠ −1 — an auto-click
(`0x40f150`).

### 7.2. The window factory and the main menu

The window factory `0x409e12`: type minus 6 → the jump table `0x409fa0` (10 entries,
types 6..15), each block does `malloc(size)` + a ctor call; the unused
types 7/8 lead to a common exit. The window manager `0x4253b8` (app+0x2AC): objects
`0x424340[5]`, hWnd `0x424358[5]` (see §7.1). The sprite loader —
`0x401aa0(this, slot, idx)`: slot 0..15 = the window's surface (`GetSurface`
`0x401f60`, up to 16), idx = the 0-based entry of system.fgf (idx N → sf-(N+1)).

| Type | alloc | ctor | Window (the start.psf route) | Sprites: slot ← system.fgf |
|---|---|---|---|---|
| 6 | 0xbe0 | `0x40c730` | CTextWindow: 名前設定 | 0←sf-007 (640×480 background), 1←sf-008, 2←sf-009, 3←sf-010, 4←sf-011, 5←sf-012, 6←sf-027 |
| 7, 8 | — | — | unused | — |
| 9 | 0xd60 | `0x40df10` | the script window (§7.1) | 3←sf-001, 4←sf-002, 6←sf-022, 7←sf-023, 8←sf-025, 9←sf-026 |
| 10 | 0x588 | `0x4047f0` | **メインメニュー** | 0←sf-003 (background), 1←sf-004 (the button sheet), 6←sf-022, 7←sf-023, 8←sf-025, 9←sf-026 |
| 11 | 0x560 | `0x412a90` | CToolbarWindow (§7.1) | 0←sf-006, 1←sf-005 |
| 12 | 0xd08 | `0x411640` | おまけ (the WM after `$I`=3) | 0←sf-013 (the "S.M SOUND OPERATING SYSTEM" background), 1←sf-014, 2←sf-015, 3←sf-016, 4←sf-024 (504×806) |
| 13 | 0x600 | `0x4108e0` | システム設定 (`$I`=4) | 0←sf-017 (background), 1←sf-018, 2←sf-019 |
| 14 | 0x8c8 | `0x40ae80` | ロード (`$I`=2) | 0←sf-020 (background), 1←sf-021, 2←sf-028 |
| 15 | 0x524 | `0x40a9a0` | 補足説明 (`$I`=5) | 0←sf-029 (background), 1←sf-030 |

Button routing (start.psf, the `:HEAD` block): `$I` 1 → `WM 名前設定 6` →
`:MAIN` → WM 9/11 → `JF co1`; 2 → `WM ウィンドウだ 14`; 3 → `WM ウィンドウだ
12`; 4 → `WM ウィンドウだ 13`; 5 → `WM ウィンドウだ 15`; all the screens, once
finished, do `JP :HEAD` (the menu is shown again); 6 (ゲーム終了) — a
scriptwriter's comment: handled **inside the menu window**, never reaching
the script. Screen compositions (VLM on the unpacked BMPs): 12 = a CD player + a CG gallery
(sf-014 — the player's button column, sf-015 — ▶, sf-016 — the "Page 1..4" buttons,
sf-024 — a thumbnail mosaic; there is no 戻る button); 13 = three sliders
(クリックセーブ速度 / 効果音 / ＢＧＭ); 14 = 10 save slots in two columns;
15 = help text. Types 13/14/15 share the same 「タイトルに戻る」 button
160×24 (the sheets sf-019/028/030, normal y=0 / pressed y=24) at **(240, 382)**
(the blit `0x41114a`; the hit rects (240,382,400,406) — the fields +0x590 for 13, +0x634 for
14, +0x510 for 15).

**The type-14 window — ロード** (checked against a PC reference capture):

- sprite slots: 0←sf-020 (the background with the header 「ロードするファイルを選択して
 下さい。」/"> Please select datafile to load ...", ten black
  capsule pills and RED indicator spheres — all baked in),
  1←sf-021 (green spheres), 2←sf-028 (the 戻る button);
- pills: the left column x=47..310, the right one x=343..606, rows y=105..131
  with a step of 50 (FILE01-05 on the left, 06-10 on the right); the indicator spheres stand to the left of
  the pills (the center of the red one ≈(43,118), by row 0); the green sphere sf-021
  cell 0 (30×30, the orb at the center ~(13,14)) is blitted over the red one on
  occupied slots — in the reference it covers it completely;
- text drawn at runtime (white mincho): the labels `FILE01..FILE10` (the table
  0x420fd8) with pill-rel x=24 (~16px), the data column from x=85 (~13px for us —
  a port fix, see below; in the original ~15px): name+date `"%s %s%s %d/%02d/
  %02d %02d:%02d"` (0x421090) or `"%s －データがありません－"` (0x421074);
  the ink y pill_top+6..+20, the baseline +19;
- a click on an occupied pill → the confirmation dialog `0x40c1a0` ('load',
  lf-001 "ロードします。Load ?") → YES = the `0x408220` load; the empty pills
  are inert. **An original bug** (confirmed on the capture): the fixed
  columns + the raw tm_year — on a 2026 machine ("126/11/22 …") the time
  slides past the pill's rounded right edge. A port fix at the user's request:
  the data is drawn in 13px and clipped at the capsule's flat
  edge (pill-rel 249) — the whole name+date+time line fits.

**The type-10 window — the main menu** (checked against a PC reference capture):

- the ctor `0x4047f0`: vtable `0x41e028`, the window 640×480 (the fields +0x1c/+0x20 and
  +0x2c/+0x30), type +0x34=10; before the sprites it queries the 「ＷＡＶＥ」 option
  (`0x4071e0`, the descriptor `0x420128`) — the menu has sound;
- the loop `0x40493a` builds 6 hit rects in `+0x528` (16 bytes: x1,y1,x2,y2):
  **(240, 256+i·24, 399, 256+i·24+23)** — 160×24 strips with a step of 24;
  the items' states — the DWORD array `+0x510` (all 0 when opened);
- **music**: right after the window is created, the engine calls CDS (stop,
  `0x404c14`) and then **CDP 7 1** — CD-DA track 7 on a loop (`0x404c2a`,
  a call of the handler `0x40a0d0` with N=7, M=1); when the window closes (the
  WM_TIMER state machine, state 3 → `0x404dec`) — CDS again. start.psf has no
  CDP — the music is started precisely here;
- **sf-003** — the full-screen background of the title: the "SADISTIC MEDICINE" logo
  in a silver frame, a blurred inscription behind, blood stains, the copyright
  "(C) PIL / STONE HEADS / FLYING SHINE 1998"; no buttons on the background;
- **sf-004** — the 168×288 button sheet: item i = a pair of 24px cells — the normal one at
  y=i·48, the highlighted one at y=i·48+24 (最初から始める / 続きから始める / おまけ /
  システム設定 / 補足説明 / ゲーム終了 — the text is embedded in the sprite; the blit
  takes 160px from x=0, the sheet's right 8px are padding);
- drawing `0x404ff0`: `GetSurface(1)`, a loop of 6 (edi += 0x30): `CopyBits`
  (`0x4042e0`) of the 160×24 cell from (0, i·48 [+24 if state]) → (240,
  256+i·24) of the window's face; the cells are effectively opaque (the capsule's corners in the reference
  are indistinguishable from the background, a divergence ≤23/765 RGB — no color key needed);
- **highlight — only while the mouse button is held** (the WndProc dispatcher
  `0x404c00`-ish): the base `0x4033a0` on WM_MOUSEMOVE puts wParam into
  `[+0xe0]` (MK_LBUTTON=1 when the left button is held) and the coordinates into
  `[+0xe4]/[+0xe8]`; the handler `0x4050d0` (MOUSEMOVE): `state[i] =
  PtInRect && wParam` — merely moving the mouse does NOT highlight an item;
  `0x405080` (LBUTTONDOWN): `state[i] = PtInRect` unconditionally — a press
  highlights the item under the cursor; `0x405130` (LBUTTONUP): activation.
  The classic press-drag-release: the button is "pressed" while the left
  button is held; releasing it over an item selects it;
- activation `0x405130`: the first `state[i]==1` → the index (0-based, 6 = a miss);
  item 2 (おまけ) is gated by a check of 26 flags via the options manager
  (`0x4071e0`, the name `0x420498`); with an empty set — a MessageBox (the strings
  `0x420484/0x420490`), the item does not fire; item 5 (ゲーム終了) — a
  separate branch (a confirmation from quit.fgf); the result → `$I` (1..6);
- WM_TIMER `[+0xdc]` 6..10 (jump table `0x404fd8`) — the state machine of the
  window's smooth appearance/closing (the base methods 0x401f9b/0x402363/
  0x40232b/0x4024d3 set the states; state 3 closes the window).

**The type-6 window — name input (CTextWindow, start.psf after `$I`=1):**
an IME-like name composer of 2 kanji (surname) + 2 kanji (given name).

- the ctor `0x40c730`: vtable `0x41e230`, CP932 buffers `[+0x630]`(surname) and
  `[+0x640]`(given name), 2 WORDs each; **the default name 外崎史也** (0x8a4f/0x8de8/
  0x8e6a/0x96e7), `[+0x654]`=4 (all 4 slots filled — 決定 is available
  immediately), the lengths in the globals 0x426c38/0x426c3c; the text
  widget sub-object at `+0x510` (ctor `0x40a5b0`, 20×20 cells, white);
- the layout (the rect init `0x40cbb0`): 7 mode buttons 100×24 in a diagonal cascade
  on the right — **平仮名(497,85) 片仮名(467,115) 英数字(437,145)
  漢字(407,175) 後退(525,175) 取消(495,205) 決定(465,235)** (the sheets
  sf-008/sf-009, normal/active); the reading grid 10×5×30px at **(306,
  292)** (sf-011 normal / sf-012 blinking / sf-027 red = the selected
  group); the candidate window **16×6×20px at (72,132)** — text, 96 cells;
  the page arrows 30×30 at (18,317)=forward / (18,107)=back (sf-010);
- the candidate hit test `0x40d0cd` (division by 20 — the magic 0x66666667 sar 3):
  column + row×16, the character from the table `[+0x570]` (WORD×96), written into
  the buffer `[(state&1) + (state/2)*8 + 0x318]*2`, state++ (0..4);
- **the kanji dictionary** `0x40db60`+`0x40dae0`: 50 groups by the reading's
  first character (gojūon; the grid cell (row, column) → the group `row + 5*(9-column)`),
  the JIS bases `0x4210f8` (WORD×50), the lengths `0x421160` (DWORD×50), the sum
  **2965 = the whole of JIS X 0208 Level 1**; the encoding is compact with column
  overflow (0x3177+8=0x317F → CP932 0x899F 押 — the converter `0x40dae0`
  absorbs it), the row transitions — ladders of cases `0x40dbc1..0x40de51`
  (the jump table `0x40de58`, 25 entries, the indices `0x40debc`, 0x18=default);
  the candidate pages = a flat slice `[+0x56c .. +96)` (a click on the reading
  grid sets `+0x56c` = the sum of the previous groups' lengths, the arrows ±96,
  the button dispatcher `0x40d3a0`, cases 0/1);
- the mode keyboards (the builders): 平仮名 JIS 0x2420+i (96, cells 0 and 84+
  empty — `0x40d910`), 片仮名 0x2520+i (`0x40d990`), 英数字 0x2330+i
  (80, the full-width ０-９Ａ-Ｚａ-ｚ — `0x40da10`); 漢字 — the dictionary
  (`0x40d890`; when the window opens, the 漢字 mode with the page ア);
- 決定 `0x40d598`: validation (both fields non-empty), writing the surname/name into
  the options manager (`0x407170`, the descriptors 0x420c20/0x420c1c) — this is
  where `&姓&`/`&名&` come from; 取消 `0x40d548` — reset to 外崎史也 (not an exit);
  後退 `0x40d48e` — delete the last character; the WM result is
  not used in start.psf (`JP :MAIN` unconditionally).

### 7.3. Summary address table

| Address | Purpose |
|---|---|
| `0x4010D6` | loading `System.fgf` (the string `0x420084`) |
| `0x405A70` | graphics manager selection, opening `%s.fgf` |
| `0x405AF0` | the format `%s %03d %d` (a graphics-load log) |
| `0x406A70` | PSF loader: a 0x80000 buffer, the 0x01/0x02 markers, deobfuscation |
| `0x406AC8` | **`not dl` — the XOR 0xFF loop** |
| `0x406AD3` | replacing CRLF and 0xFF with the `00 00` line separators |
| `0x406B50` | counting the number of lines |
| `0x406B80` | skipping a line (an unknown command → a no-op) |
| `0x406BC0` | the token matcher (an strstr-like `0x414440`, position 0) |
| `0x406BF0` | the tokenizer: a ctype check → TO / '&' → TO / the 25-token table |
| `0x408580` | the command dispatcher (the jump table `0x408A74`, 25 handlers) |
| `0x412FF0` | reading 2 bytes as a word (for the ctype check) |
| `0x4144C0` | validating a lead+trail pair against the table `0x426D71` |
| `0x420870` | **the command token string table** (25 items) |
| `0x4208D8` | the token pointer array (0x4208D8..0x42093C) |
| `0x420960` | `CFgosCompiler::Start` (a debug string) |
| `0x426D71` | the CP932 lead/trail table (an analog of `_mbctype`) |
| `0x40a0d0`/`0x40a130`/`0x40a180` | the `CDP`/`CDS`/BGM-restart handlers (the track from the global `0x4257ec`) |
| `0x40a220`/`0x40a290` | the `WVP`/`WVS` handlers |
| `0x40bb80` | the CD player: MCI_OPEN `cdaudio` → MCI_SET TMSF → MCI_PLAY (the object `0x4253d4`) |
| `0x40bec0` | the WAV player: MCI_OPEN `waveaudio` + the element `sound/NN.wav` (the object `0x42580c`) |
| `0x40bd40`/`0x40c0c0` | MM_MCINOTIFY (msg `0x3B9`): the BGM loop `[obj+0x414]` / the SE loop `[obj+0x110]` |
| `0x4071e0` | querying the options manager (the object `0x4259d4`); descriptors: `0x420118` 「ＣＤＤＡ」 (BGM on/off), `0x420128` 「ＷＡＶＥ」 (SE on/off) |
| `0x4206E8+` | the names of the global variables G_LIN, G_FIG, G_TEXT0..12, G_NAME1/2, G_TIME, G_CDTRACK, G_GRPNAME, G_GRPINDEX, G_GRPLASTLOAD, G_STEP, G_SCRIPT |
| `0x412a90` | CToolbarWindow: ctor — 640×24 @ y=456, the sf-005 button sheet, the sf-006 base |
| `0x412bb0` | CToolbarWindow: WndProc (LButtonDown/Up/MouseMove, WM_PAINT) |
| `0x412e10` | CToolbarWindow: drawing the buttons (CopyBits of the sf-005 cells) |
| `0x412f40` | CToolbarWindow: the button dispatcher (the jump table `0x412fa8`) |
| `0x412df0`/`0x412d10`/`0x412de0`/`0x412d70` | button actions: quickload / a PostMessage click / skip+click / hiding the text |
| `0x409e12` | the window factory: the jump table `0x409fa0` (types 6..15; 9=the script window, 11=the toolbar) |
| `0x409fa0` | the factory's jump table: types 6..15 → ctor + alloc (the full map — §7.2) |
| `0x4047f0` | the main menu (type 10): ctor — 640×480, sf-003/sf-004, the hit rects `+0x528` |
| `0x404c14`/`0x404c2a` | the menu: after the window is created — CDS (stop) + **CDP 7 1** (the title music) |
| `0x404ff0` | the main menu: drawing — CopyBits of the sf-004 cells (state=1 → the cell +24px) |
| `0x405080` | the main menu: LBUTTONDOWN — PtInRect ×6 → state[] unconditionally |
| `0x4050d0` | the main menu: MOUSEMOVE — state[i] = PtInRect && `[+0xe0]` (wParam) |
| `0x4033a0` | the window base: MOUSEMOVE — wParam → `[+0xe0]`, x/y → `[+0xe4]/[+0xe8]` |
| `0x405130` | the main menu: LBUTTONUP — activation → `$I`; the omake gate (26 flags + a MessageBox) |
| `0x41114a` | type 13: blitting the 「タイトルに戻る」 button 160×24 → (240, 382), state → the row y=24 |
| `0x40c730` | name input (type 6): ctor — 外崎史也, the widget `+0x510`, vtable `0x41e230` |
| `0x40cbb0` | name input: the rect init — buttons/grid/arrows (see §7.2) |
| `0x40d0cd` | name input: a click on a candidate → the buffer `[+0x630/0x640]`, state++ |
| `0x40d3a0` | name input: the button/arrow dispatcher (the jump `0x40d750`) |
| `0x40d598` | name input: 決定 — the options 0x420c20/0x420c1c (`&姓&`/`&名&`) |
| `0x40d548` | name input: 取消 — reset to 外崎史也 |
| `0x40db60`+`0x40dae0` | the kanji dictionary: 50 groups, JIS→CP932, compact overflow |
| `0x40d910`/`0x40d990`/`0x40da10` | the 平仮名/片仮名/英数字 keyboards (JIS 0x2420/0x2520/0x2330) |
| `0x40fac0`/`0x40fc20` | the wait indicators: sf-001 CLICK / sf-002 sheet, 26×26 at the text cursor |
| `0x40fa40`/`0x40fbc0` | the script window's state setters 2/3 (TL) and 4/5 (TP/overflow) |
| `0x4042e0` | `CBmp::CopyBits` — the blitter (rep movsd, clipping, an optional color key) |
| `0x401aa0` | the sprite loader: `SetSurface(slot, system.fgf[idx])` |
| `0x401f60` | `GetSurface(slot)` — the window's surfaces (+0x4C, up to 16) |
| `0x408a74` | the dispatcher's jump table: 25 token handler addresses (reconstructed from the binary's bytes; `GI` → `0x40879f`) |
| `0x4059f0`/`0x4059b0`/`0x405a10` | the CmdGI constructor (vtable `0x41e088`, id `+4`, arg `%d` → `+0xc`) / the `sscanf("%s %d")` parse / the run stub |
| `0x410770` | the `GI` action: mode 1 → the transition, mode 0/2 → + a 640×456 blit of layer0 → screen |
| `0x402560` | the transition router: case 0 = a 0x18-byte snapshot object + state 10; case 1 = the fade-in `0x401f90`; case 2 = instant (the palette onto layers 1–15 + a blit) |
| `0x401f90` | fade-in start: state 6 (`gfx+0xdc`), the 236-entry palettes = `target&0xF` (truecolor: the buffer zeroed), `SetTimer(3ms)`, the counter `gfx+0xd8`=0 |
| `0x402170` | the state-6 tick (WM_TIMER): +16 per channel with clamping to the target, mirrored into the screen palette; the truecolor branch — the same on RGB bytes (`0x4022c6`, stride 3) |
| `0x402317` | the fade's end: `+0xd8`++, at 15 → state 9; `0x402340` — fade-out start (state 7, SetTimer 30 ms, the window → state 4) |
| `0x402380` | the state-7 tick: −16 toward zero (the reverse fade) |
| `0x410120` | the `GL` action: queueing a load into `gfx+0xcc0` (the flag `0x1000000`), `gfx+0xd20`=1; `0x410150` — GO: reset, `0x40fac0` (queue processing) + InvalidateRect |
| file `0x1E960` | the string `ＭＳ 明朝` — the font name for `CreateFontIndirectA` (next to it `CFontText::OutPutString()`); GDI32 imports: `CreateFontIndirectA`, `TextOutA`, `SetTextColor` |

### 7.4. The omake window type 12 — CD player + CG gallery

| Address | Purpose |
|---|---|
| `0x411640` | the constructor: vtable `0x41e2b0`, type `[+0x34]`=12, layer `+0x510`, track `[+0x56c]`=0, the is-playing flag `[+0x570]`=0, 16 titles from .data `0x4212f4..0x4213f0` (reverse order in `[+0x574+idx*0x40]`, idx0 = 綾－string－ = track 2), 64 CG flags `[+0x980+i*4]` from the options manager `0x4259d4` (`0x4071e0`), the CG-mosaic rects `+0xb10` (rows 3+5+5+3, y 20/104/188/271, cell 100×62) |
| `0x411c60` / `0x411d40` | v-methods: creation (the sf-012/013/014/015/023 sprites) / WndProc (WM_PAINT: the lazy title; WM_TIMER states `0x412058`: 2=fade-in, 3=tick, 5=show, 6=closing) |
| `0x4123e0` / `0x4128d0` | WM_LBUTTONDOWN (rects, CG clicks) / WM_LBUTTONUP — button activation, the table `0x4129e4` |
| `0x412917`–`0x4129ac` | buttons: PREV → PostMessage 0x41f; NEXT → 0x41e; STOP `[0x570]`=0+CDS; EXIT (CDS+fade-close, SetTimer 30 ms `0x402340`); PLAY → CDP(idx+2, loop) |
| `0x411f8d` / `0x411fc0` | the 0x41f/0x41e handlers: CDS + `[0x56c]`−−/++ (the bounds 0..15) + replay if `[0x570]`=1 |
| `0x4122b0` | the current track's title: layer-text at **(360, 426)**, y = **baseline** (the reference capture = a window with a 29px title bar, the client 640×480 in the image at (4,29): the ink **y 411..427**, x from ~357, pure white, the 0x808080 shadows do not show); 16 names (綾－string－ … 断片－piece－, tracks 2..17) |
| `0x413620(0x18)` | the CG viewer on a click on an unlocked cell (the flags from the options manager) |

The player buttons (LTBR, from the ctor; they double as the drawing rects of 0x412070): PREV
(12,378,48,414), NEXT (33,417,69,453), STOP (71,440,107,476), EXIT
(117,442,153,478), PLAY (89,375,148,426); the CG pages Page1..4: (14,32,129,87),
(14,273,129,328), (515,32,630,87), (515,273,630,328) → `[+0x978]` = 0/16/32/48.
**Press frames:** sf-014 = 8 frames 36×36 (normal `i*72`, pressed `i*72+36`,
the flags [obj+0xce0..0xcf0]); sf-015 = PLAY 59×51 ×2 (pressed = the second frame);
sf-016 = 2×4 of 115×55 each, column 115 — the current page (the radio flags
[obj+0xcf4..0xd00], switching on mouse-down 0x412688); the CG-button blit
goes with the 8th argument 0x1 (transparency, a white key over sf-016); the A–D/E buttons
are opaque (the frame's background = the strip's color). Pressing: DOWN 0x4123e0 (flag=1),
MOUSEMOVE 0x412860 (the flag follows the cursor while the button is held), UP 0x4128d0
(flag=0 + the action). In the PC reference sf-016 is not drawn (0 green pixels
in the frame; in the archive it is the only button sheet with a .bmp extension — apparently,
it failed to load; a NULL slot is skipped silently), while the hit rects keep working.
All the sound goes through the CDP
`0x40a0d0`/CDS `0x40a130` handlers of the global interpreter (there is no separate
MCI path — the wine crash on opening the player is not MCI-related).

## 8. Sadistic Medicine script statistics

- 334 `.psf` files, 24 949 narrative lines;
- name prefixes: `S*` scenes, `SD*` epilogues, `C*` flag checks, `O*` prologues,
  `CP*` connectors, `ED*/END*` endings, `SP*` special episodes, `OP*` the opening, `staff`;
- 36 CS forks (exactly 2 options each), 401 JF jumps;
- the transitions/labels/variables/CG map: `tools/analysis/flow_map.txt`,
  the forks in JSON: `tools/analysis/choices.json`.

## 9. Data anomalies

- `8Bit/quit.fgf`: the header declares 12 entries, of which 4 are non-BMP garbage
  (a build artifact: an append without updating the name table).
- Scriptwriter typos the engine silently skips: `GO O` (a Latin O),
  `GI １` (a full-width one), `GI 1 ` (a trailing space).
- Dead commands: see §3.2.
- In `16Bit/` the files `load/save/name/quit/title.fgf` are byte-for-byte the same size
  (195 884) — one UI template with different content; the composition (VLM on
  the unpacked BMPs): a 240×120 dialog panel + YES/NO buttons 100×24 in two
  states, the text embedded (title.fgf = "Return "Main Title"?", see §5).

## 10. Legacy and Cross†Channel: the lineage is confirmed

Sadistic Medicine (1998) predates the studio FlyingShine (founded ~2002; Cross†Channel —
26.09.2003, bankruptcy — 2019). A binary comparison (the original `cc.exe`
of 2003-09-25 09:16, the Eng./Russ. patched exes, `script.pd`, the Russ. `.dsf` texts
from the patch) yields the verdict: **the CC engine is a rewritten descendant of FGOS**. Inherited:
the script language and the content pipeline; the code base — brand new.

| Level | FGOS (SM, 1998) | Cross†Channel (2003) | Verdict |
|---|---|---|---|
| Dispatcher tokens | 25 (`0x420870`→strings `0x1e270`) | 58: 48 named + 10 numeric (inline `0x9f0f0`) | **14 shared**: `TH TL TP TC GL GI GO WVP WVS MVP JF IF` + the special tokens `$` and `:` — variables and labels as elements of the command table, the same parsing scheme |
| `$B` | the fork's result `CS → $B` | `system.def`: `NUM $B 0` — a system variable | the convention is the same |
| Script obfuscation | XOR 0xFF + CP932 (`.psf`) | XOR 0xFF + CP932 (`.dsf`) | identical |
| Script organization | `script/*.psf`, 334 files | `script.pd` (PackPlus), 311 `.dsf` + 4 `.def` | one file per scene; an archive and variable declarations appeared |
| Code base | GDI, MCI (wave + cdaudio), the classes `CCmd*::Run`, `CFgosCompiler` | DirectDraw/Direct3D8, DirectSound + ogg files; of winmm — only the timers; in the exe string intersection — only CRT/Win32 boilerplate, not a single engine one | rewritten |

The language has grown, though: `CDP/CDS` died together with CD-DA (BGM is now
`WVP 1 bgmNNN.ogg` — the arguments became file names: `GL 0 bgcc0002`,
the voices `WVP 0 vfCCB1101msa000p`); subroutines `CALL/RET` appeared,
`SWITCH` with numeric cases and `ELSE`, the windows `WOPEN/WCLOSE`, the font
`FSZ/FCO`, the wait `WT`; `CS→CSQ`, `JP→JMP`, `WM→WOPEN/WCLOSE`,
`TO→TEXT`; conditions: `IF $X = V :label` → `IF $X ==|!= V JMP label`.
The full semantics of all the commands — §10.2 (from the disassembler);
the frequencies are there too.

The engine's system labels (strings of `cc.exe`): `KAISOU STATUS PMENUM PMENU
SAVE LOAD OMAKE MENU BATTLE 3D SYSTEM TITLE MOVIE DEMO SINARIO` (sic — a
scriptwriter's typo) `BACK DIALOG_QLOAD DIALOG_TAIKEN DIALOG_CSQ
DIALOG_OMAKE DIALOG_LOAD DIALOG_SAVE DIALOG_RET{,2}`.

### 10.1. PackPlus / PackOnly (`*.pd`) — a container of the PackPlus family

```
0x00         signature: "PackPlus" (script.pd) or "PackOnly" (se.pd)
             + 56 zeros up to 0x40
0x40         u64 entry count (315 / 121)
0x48+i*0x90  entry i: name (a C string, field 0x80 = 128) | +0x80 u64 offset | +0x88 u64 size
```

The data is uncompressed. **The reference implementation**: AE - VN Tools (the unit
`AA_PD_CrossChannel.pas`, dsp2003, © 2007-2014 WinKiller Studio) following the
Edward Keyes / insani documentation
(`sekai.insani.org`) — sent by the
user; it confirms our reverse engineering byte-for-byte, including
the XOR $FF by signature. Two data layouts: the original FlyingShine packer
reserves **a fixed table area for 16384 entries**
(0x48 + 16384×0x90 = `0x240048`, the tail — zeros; both of the game's archives are
built this way, the data contiguous in table order); AnimED `SA_PD` writes
compactly — the data right after the table (0x48+N×0x90). The reader takes the
offsets from the table, so both layouts are equivalent. The difference in
signatures — a difference in the payload's obfuscation:

- **PackPlus** (`script.pd`, 315 entries): every entry is an XOR-0xFF
  CP932 text (311 `.dsf` + 4 `.def`, the tail coverage byte-for-byte,
  2 219 568 bytes);
- **PackOnly** (`se.pd`, 121 entries, 9 080 442 bytes): packing only,
  the payload is clean — 121/121 oggs with the plain `OggS` magic. Names: `se001`…`se108`,
  `se200`…`se209`, `se300`, `se093a`, `seeye001/002` and one entry with a
  capital — `SE107.ogg` (the case is resolved insensitively). All at 44100 Hz;
  118 stereo + 3 mono; in total 355.6 s of PCM after decoding
  (stb_vorbis, 121/121).

A check against the corpus: **WVP on slots 2/3 (SE) is covered by se.pd 100%** (all
89 names occurring in it; the exception — two voice `vf*` files inadvertently
launched by the scripts on the SE slots — they are from voice.pd). **SEF** (a system
sound by number): `se%03d` covers 9/10/99/101, but `0/109/152/153/155`
are absent from se.pd — those are sounds of the installation directory `\sound\` (109 —
a click, 1202 uses in the corpus; conclusion: the Sound/ directory from the disc is needed). The tool:
`tools/cc/pd_unpack.py` — unpacking (XOR by signature, `--xor/--no-xor`
override) and **packing** (`--pack`; the signature/layout/order from the
manifest). Proof of fidelity: a round-trip identity test
(`scripts/pd_roundtrip.py`) — unpack → pack in the original layout
with the entries' order from the table yields files **byte-identical** to both
archives (md5 `3d03e9ac…` / `81695c71…`), i.e. the archives we assemble are
indistinguishable from the factory ones and usable as a drop-in replacement (e.g.,
script.pd with translated files); the compact layout (like AnimED)
round-trips too. Public counterparts: **AE - VN Tools / AnimED**
supports the Cross+Channel PD (which was confirmed by the units received from the
user); arc_unpacker (archived in 2022) has no FlyingShine among its decoders,
and neither do GARbro/arc_conv (checked against their lists).

#### 10.1.1. SE in the skeleton

`Audio` got the CC slots (0=voice, 1=BGM, 2/3=SE — per the WVP handler
`0x4158c0`): four channels over one software mixer, a `RIFF`/`OggS` format
sniffer, Ogg Vorbis decoding via `src/ogg.cpp` (third_party/
stb_vorbis.c — public domain, of the stb_truetype family; no system
codecs, Android-safe), the Q8 resampling was already there. `GameHost` scans
`<game>/se` (the unpacked se.pd), slots 2/3 play ogg (flag 1 = loop,
ambient sounds like `WVP 2 SE035 1 0` + `WVS 2`), `SEF n` → `seNNN.ogg` if
present, otherwise an honest log; voice/BGM are not supported yet — there are
no voice.pd/bgm.pd to verify against (the container is the same — PackOnly). The FGOS regression: a build
and a test run without changes.

### 10.2. The .dsf language: the full command semantics

The parser mechanics (cc.exe): the dispatcher `0x417a60` — GetStringTypeExA on
the first byte (a CP932 lead → immediately handler 0 = TEXT), then a linear
strcmp over the array of name pointers `0x49f208` (CSQ…GEF); an unmatched
string → index 59 = **the same TEXT handler** `0x415490` — an unknown first
word is treated as text. The handlers are registered by the interpreter's
constructor `0x417d40` (60 push_backs into a vector at `this+0x41100`,
the order = the token indices). The sscanf format strings — `0x4908c0`–
`0x490adc`; the file extensions: `.png` (GL), `.dsf` (CALL/JF), `.ogg`
(WVP without a dot); the audio lives in the PackPlus archives `voice.pd`/`bgm.pd`/
`se.pd`. Entry points (strings of the exe): `start.dsf`, `adstart.dsf`,
`tdemo.dsf`, `zkaisou.dsf` (the 回想 mode).

| Command | Format (sscanf) | Handler | Semantics |
|---|---|---|---|
| (text) | — | `0x415490` | a line into the NVL window (an instant append) |
| TP / TL / TH | — | `0x415620/e0/a0` | end of page (click+clear) / wait for a click / append without a click |
| TC | — | `0x415660` | a window method (1 use in the corpus) |
| TN | — | `0x415680` | resetting the window buffer, no arguments |
| TWS / TWP / TS | `%d` | `0x4156a0/f0/730` | text-output settings (TS: an argument ==1 toggles the object's speed flag) |
| FSZ | `%d` | `0x415790` | font size |
| FCO | `%d %d %d` | `0x4157e0` | the font color RGB |
| SCL | `%s` | `0x415840` | (0 uses) |
| SCM | — | `0x4158a0` | (0 uses) |
| BC | `%d %d %d` | `0x414e30` | clearing with a 24-bit RGB color |
| GL | `%d %s` | `0x414e90` | a CG onto a layer: the name + `.png`; the engine also sets the viewed flag `$CG<name>=1` (only `ev*`, the declarations in `omake.def`) — the omake gallery |
| GI / GO / GS | `%d %d` | `0x414f80/ff0/5060` | show / remove / the layer's status |
| GP | `%d %d %d %d` | `0x4150f0` | the layer's position x y (the 4th argument is rare) |
| GD | — | `0x4150b0` | no arguments (0 uses) |
| CIN | `%d`×5 | `0x4152b0` | an appearance effect (0 uses) |
| CR | `%d` | `0x415270` | (0 uses) |
| CSI / CSO | — | `0x415320/340` | trivial (0 uses) |
| CSC | `%d %d %d` | `0x415360` | an RGB color (0 uses) |
| SEF | `%d %d` | `0x415420` | the system sound #n (109 — a click), mode 0/1/2 (clamped to ≤2) |
| CP | `%d %d` | `0x4153d0` | writes 2 int globals `0x541c78/0x541c7c` (1 use) |
| AL | `%d` | `0x415220` | the effect level (0/4) before `GL ef*` scenes |
| WVP | `%d %s %d %d %d` | `0x4158c0` | slot 0=voice / 1=BGM / 2,3=SE + the file (`.ogg`); the voice is duplicated into the history `0x4e9bc0` (replay) |
| WVS | `%d %d %d` | `0x415990` | stopping a slot |
| MVP | `%s %d` | `0x4159f0` | video (`ccop_a/b`, `FS_LOGO`) + a flag |
| MVS | — | `0x416ed0` | stopping the video |
| SWITCH | `%s %d` | `0x4165d0` | `SWITCH $var N`: N case lines of `K label`; on a match → a jump to the label; otherwise a scan up to `DEFAULT ` (0 uses in the shipped set) |
| 0–9, ELSE, RD, `:` | — | `0x4165c0` | a shared **no-op**: the case labels are scanned by SWITCH itself, `:` is indexed at load time |
| IF | `IF %s %s %s %s` | `0x4162b0` | `IF $var OP val JMP label` or `IF $var OP val $x = v`; OP: `== != < >` |
| `$` | `$%s %s %d` / `$%s %s $%s` | `0x415f90` | assignment: `= + - * / %` (single-character), the right side — a number or `$var` |
| JMP | `%s` | `0x415df0` | a jump to a label |
| JF | `%s` | `0x415cd0` | a jump to a file (`.dsf`) |
| CALL | `%s` | `0x415ae0` | calling a file; stack ≤7 (deeper — ignored) |
| RET | — | `0x415c50` | return (at depth 0 — a no-op) |
| WT | `%d %d` | `0x416840` | waiting ms + a flag (in skip mode the engine skips it) |
| WOPEN | `%d %s %d %d %d %d` | `0x416990` | a window: id, the mode `NOVEL/DEMO/TITLE/MOVIE/SINARIO/SKIP/AUTO/COM`, x y w h |
| WCLOSE | `%d` | `0x416a50` | closing the window id |
| DST | — | `0x416a90` | a direct import call via a pointer (0 uses) |
| GEF | `%d %d %d` | `0x415190` | a graphics effect (0 uses) |
| CSQ | `%d`×7 | `0x415530` | a choice: `CSQ 0 f1..fN` (a flag per option), the options — the following lines with `・` (in the Russ. patch `-`), the result → **`$B`**, 1-based — the same convention as SM's `CS` (confirmed: `CALL cca0004` → `IF $B == 1 JMP LA0005A`) |
| NUM | `NUM $%s %d` | (.def) | a variable declaration in `*.def` |
| SYSTEMSET | `%d`×7 | — | system settings |

Frequencies across the 311 original `.dsf` files (CP932): TP 41606, WVP 11758,
GL 6272, GI 4083, GS 3542, SEF 2343, GP 918, AL 114, WVS 622, WT 582,
CALL 413, IF 235, TS 42, GO 275, JMP 179, CSQ 55, TWS 19, WOPEN 16,
TL 22, MVP/MVS 5, JF 4, TC 1, FSZ 2; TEXT/TN/TWP/FCO/SCL/SCM/BC/GD/
CIN/CR/CSI/CSO/CSC/CP/SWITCH/ELSE/RD/DST/GEF — **0 in the shipped set**
(engine capabilities unused by the shipped scripts — like
`FC`/`CAL` in SM).

#### 10.2.1. Implementation in the skeleton

The interpreter got dialects (`Dialect::Auto` is sniffed by the presence of
`.dsf` in `script/`). The loader sniffs both the XOR obfuscation (`0xF2 0xF5`
against CRLF: russcr ships as plain text) and the encoding:
CP932/CP1251 by the heuristic "≥3 occurrences of 0x82/0x83 with a valid trail =
CP932; there are 0xC0–0xFF = CP1251" (`cp932.cpp::detect_encoding`,
the CP1251 table generated from the reference codec). The CC commands
are implemented in `script.cpp` (a table of 48 tokens + a text fallback as in the
engine, a CALL stack ≤7, CSQ→`$B` with the options `・`/`-`, IF with four
operators and an assignment action, `$` with `= + - * / %`, SWITCH with
a DEFAULT scan, GL sets `$CG<name>=1`); `Host` was extended with default
hooks (audio_play/load_cg_file/window_open/…), main.cpp — the flags
`--dialect/--encoding/--entry`, the CC mode works without event.fgf.
Verified (`tools/cc/smoke.sh`): the CP932 original and the russcr CP1251
play the same scene cca0003 in sync (220 steps / 40
clicks for both; the text decode checked in both encodings), the real entry
`start.dsf` passes the title chain (WOPEN DEMO→MOVIE→TITLE,
MVP FS_LOGO, JF maketwin), a CSQ→`$B`→RET choice; the FGOS regression is
unchanged (SM: 174 steps, start→co1→s1→fc00). CC audio/graphics —
stubs with logs until voice/bgm/se.pd and the png archives are unpacked.

### 10.3. `.def` — variable declarations

```
// システム予約済み変数      ← comments in C++ style
NUM $B 0                    ← type NUM, name, default value
NUM $KAISOU 0
// 以降に変数定義            ← "below are the user definitions"
NUM $WORK 0
```

The Russian patch added `global-allages.def` / `global-ero.def` — two
age variants of `global.def`; the other `.dsf` names match `script.pd`
one-to-one (311/311).

### 10.4. The eng/rus patches (`cc-eng.exe`, `cc-rus.exe`)

Both are built from the same 2003-09-25 09:16 build: `.text` of the original
length, 71 bytes of edits in 18 places (call redirections, `jnz→jmp`),
`.rsrc` extended, a `.Silvana` section added (0x10e bytes): the strings
`ccHook.dll` + `HookText` and an RVA table for the import table strings
(DDRAW/WINMM/GDI32/ADVAPI32/IMM32) — i.e. an IAT hook: the text is rendered
by an external `ccHook.dll` (included in the patch package). The Russian patch ships
the translation as plain-text `.dsf`/`.def` (the `russcr` directory).

## Tools (tools/)

- `fgos_tool.py` — PSF decode/encode (roundtrip 334/334), fgf-list/extract,
  selftest (including the psf_translate roundtrip);
- `psf_translate.py` — **the text injector-repacker for translation**:
  `extract INPUT... out` — text into `>original / <translation`. Input = one
  or more .psf files and/or directories. Output = a .txt file (everything into one)
  OR a directory — one .txt per .psf with text, the names the same
  (S1.psf → S1.txt; the mode = an existing directory or a path without .txt).
  .txt files with ready translations are not overwritten (`--force` — forcibly),
  so extract can be safely run over a translated directory.
  Over the full set, 17273 blocks: narrative + CS questions/options;
  files with no displayable text — 36 of them, routers like
  C1.psf, — are skipped; only the
  developer comments `/…` go into the `# [N] …` context (scene headers, CG descriptions — the player
  does not see them; do not translate); engine commands (TL/CDS/GO/…), labels and
  unknown lines are not written to the file at all.
  `rebuild script/ trans out_psf/ --enc utf8|cp932|cp1251 [--all]` —
  assemble the translated .psf: trans — a .txt file OR a .txt directory
  (the `@@` sections are merged); by default only the files from the `@@`
  sections are written; an empty `<` = the original; byte fidelity 298/298 over all
  with text; `check` — integrity, `stats` — progress (both also
  accept a file or a directory). UTF-8 mode: the whole file in UTF-8 with a BOM
  (the first byte after XOR obfuscation), the engine detects the BOM →
  `Enc::UTF8`, the BOM is stripped on load; Japanese and
  any language can be mixed in one file. The `!!file:LINE` markers catch
  the originals drifting when edited; a Latin translation must
  preserve the full-width indent `\u3000` (otherwise the first ASCII byte →
  the line goes into the command matcher and is lost — rebuild warns);
- `gemini_translate.py` — **translating the translation file via the Gemini API**
  (Google AI Studio, free tier): `gemini_translate.py s1.txt --api-key
  AIza…` fills the empty `<` with Russian translations (the filled ones it
  leaves untouched — resume). The argument — a .txt file OR a .txt directory (the result
  of extract with a directory output): all the files are translated in turn,
  a shared RPM/RPD counter, resume per each. Batches of ~15 blocks with
  scene context, a prompt with format rules (indent, &姓&/&名&,
  《》 for CS, the number of lines), per-block validation before writing
  (invalid ones stay empty): the indent 　 — the original's leading spaces are carried
  into the translation AUTOMATICALLY (extra/lost ones do not fail it); rejects — only the
  number of lines, an empty line among non-empty ones, lost markers, the CS
  format, an ASCII-first-character (a digit/Latin at the start of a line — the
  engine eats it as a command);
  writing — template-splice: outside the translation zones the file is byte-for-byte,
  the '# [N] …' context is not smeared over the blocks and not lost,
  a save after every batch (Ctrl-C safe), rate limits
  10 RPM/250 RPD (configurable --rpm/--rpd), `--dry-run N` to show
  the prompts, `--limit N` for a trial run, `--model` (by default
  gemini-flash-latest), `selftest` — 31 offline checks. The key:
  an argument / GEMINI_API_KEY / tools/apikey.txt (in .gitignore);
- `psf_analyze.py` — the transition map, choices, variables, CG;
- `gen_cp932_table.py` — the CP932→Unicode table generator for the engine;
- `fgf_extract.py`, `bmp2png.py` — graphics extraction and conversion;
- `pe_sjis.py`, `pe_cmdtable.py` — extracting SJIS strings and the command table from the exe;
- `cc/pd_unpack.py` — unpacking the Cross†Channel PackPlus archives `*.pd`
  (XOR-0xFF decoding of .dsf/.def, integrity checks);
- `cc/text_check.cpp` — checking script decoding without SDL
  (an XOR sniffer + encoding detection, UTF-8 output);
- `cc/smoke.sh` — a smoke test of the skeleton on CC data (CP932 + CP1251);
- `analysis/flow_map.txt`, `analysis/choices.json` — the analysis results.















