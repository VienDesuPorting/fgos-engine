# Technical documentation

> Language: [RU](TECHNICAL.md) · **EN**

Details for developers and reverse engineers: data formats, the engine
map, script translation, tools. The project as a whole is covered in the
[README](../README.md); engine screenshots — [Screenshots](Screenshots.en.md);
game support — [Compatibility](Compatibility.en.md).

## Format documentation

Everything we have learned about the engines and data formats lives in
[FORMATS.md](FORMATS.en.md): PSF obfuscation and exact addresses in
`Fgos.exe`, the full command table with frequencies, the FGF header
layout, variable semantics, the boot chain and data anomalies; for
Cross†Channel — §10: the `cc.exe` map, all 60 `.dsf` commands with
handler addresses, the PackPlus/PackOnly container with proof of
round-trip identity, the `se.pd` inventory and a cross-check against
the script corpus.

## Command-line options

```bash
# FGOS: gamedir is an unpacked Sadistic Medicine install (not in the repo)
./engine/fgos --gamedir /path/to/SadisticMedicine

# Cross†Channel: gamedir with script/ (unpacked script.pd) and se/
# (unpacked se.pd) subdirs; for the Russian version put russcr patch files in script/
./engine/fgos --gamedir /path/to/cc_game --entry cca0003

# headless auto-run + screenshots (CI / no X11)
./engine/fgos --gamedir ... --headless 300 --screenshot-dir shots
```

Options: `--font TTF|NAME` — a font path **or just the name** of one of
the font sets in `engine/assets` (case and extension don't matter:
`--font NotoSansJP-SemiBold` = `--font notosansjp-medium.ttf`);
`--font-list` — list the available fonts (path + size) and exit;
`--font-size 16-27`, `--font-bold` (NVL text weight), `--scale N`,
`--surname X --given Y` (the protagonist's name), `--delay ms`
(auto-pause), `--load-slot N` (start straight from a save),
`--savetest` (save→load round-trip), `--flowtest` (a full scripted
walk of the context menu via event injection). The dialect and encoding
are picked automatically from the gamedir contents (explicitly:
`--dialect auto|fgos|cc`, `--encoding auto|cp932|cp1251`). Service
captures of UI overlays — `FGOS_OVERLAY_SHOTS=1`. The `FGOS_FONT`
environment variable accepts the same values (path or set name) as
`--font`.

For Russian text in FGOS, put the translated `.psf` files into
`gamedir/script` (the engine detects UTF-8/BOM per file) — ready-made
translated scripts are distributed separately from the repository.

## Music (CD-DA, FGOS)

The original disc is mixed-mode: track 1 = data (Mode2/XA, the game +
installer), tracks 2–17 = CD-DA (BGM). The `CDP n f` script command
plays physical track `n` through MCI cdaudio (`f` is the repeat flag;
"track 1" is a silence slot). The engine reads
the same tracks from

```
<gamedir>/CDDA/track02.wav ... track17.wav   # 44100 Hz, stereo, 16 bit
```

Without a CDDA folder the engine continues without music and logs it.
The same tracks also work on the **original** `Fgos.exe` without a
physical CD, via a `winmm.dll` proxy that emulates MCI cdaudio on top
of `CDDA\trackNN.wav` (looping and WVP sounds work; analysis in
FORMATS.md §6.1).

## Cross†Channel data

The game ships in PackPlus-family archives (format — FORMATS.md §10.1):

```
script.pd  PackPlus  — 311 .dsf + 4 .def, XOR 0xFF          -> gamedir/script/
se.pd      PackOnly  — 121 ogg (44100 Hz)                   -> gamedir/se/
voice.pd / bgm.pd     — same container (expected)
```

The container is unpacked and **repacked** by our tool; archives we
pack are byte-identical to the factory ones — usable as a drop-in
replacement (e.g. a script.pd with translated files for the original
exe).

## Translating PSF scripts (FGOS)

The translator extracts the game's text into paired files and rebuilds
them without losing directives or labels (the tool is
`tools/psf_translate.py`):

```bash
python3 tools/psf_translate.py extract script/ ru/          # 298 txt (one per psf)
python3 tools/psf_translate.py rebuild script/ ru/ out/ --enc utf8   # back into psf
python3 tools/psf_translate.py check script/ ru/          # translation validation
```

- 17273 text blocks; directives and labels are never touched;
  `!!file:LINE` guard strings catch desync against the original;
- `Enc::UTF8` in the engine: a rebuilt file is written fully as UTF-8
  (BOM as the first post-XOR byte) — Japanese and any other language
  in one file, untranslated files stay byte-identical CP932;
- rebuild emits the **full** catalog: mentioned files are repacked,
  text routers are copied byte-for-byte — out_dir is ready as a drop-in
  `gamedir/script`;
- the whole toolchain is Python stdlib only and works offline; the full
  cycle (disc → text → build → checks) and the complete tool inventory
  are in [tools/README.md](../tools/README.en.md).

## Portability (Android groundwork)

The engine is C++17 + SDL2 + stdlib only:

- CP932 → Unicode via the built-in table (`src/cp932_table.inc`) — no
  iconv;
- file access through stdio + a case-insensitive directory index (a
  legacy of the games' Windows past);
- the whole frame (CG → text window → overlays) is composited into a
  640×480 software surface and blitted as a single texture — one render
  path for the window, headless mode and a phone screen;
- audio is our own mixer on top of the SDL Audio Callback, no
  SDL_mixer; Ogg Vorbis is stb_vorbis (public domain), no system
  codecs.

For Android, what remains is the standard SDL2 plumbing (Gradle +
`SDLActivity`,
[README-android.md](https://github.com/libsdl-org/SDL/blob/main/docs/README-android.md))
and moving `--gamedir` to internal storage; the fonts already ship in
`engine/assets/`.

## Subsystem status

### FGOS (Sadistic Medicine)

| Subsystem | Status |
|---|---|
| `.psf` — loading, de-obfuscation (XOR 0xFF), line splitting | ✅ |
| Interpreter: TL/TP/TH/TC (the NVL paged machine), GL/GI/GO, CDP/CDS/WVP/WVS, IF/JP/JF, CS, WM, $var, #G, END | ✅ |
| Dead commands (TTL/RL/CO/WPS/FLOG…) — skipped, as in the original | ✅ |
| `.fgf` — archive reading, BMP extraction (8/24-bit) | ✅ |
| Text: CP932→UTF-32 via the table, rendering through stb_truetype, kinsoku line wrapping | ✅ |
| Cyrillic: CP1251 and UTF-8 (BOM detection in PSF), word wrap for non-CJK text, UTF-8 saves | ✅ |
| NVL window per the reference: ≤13 lines, ~40% dimming, IPA Mincho 23/30px with an outline | ✅ |
| Wait indicators: sf-001 "CLICK" after a line (TL), sf-002 "page" on TP/page end, blinking | ✅ |
| Toolbar (CToolbarWindow): sf-006+sf-005, buttons ◀◀/◀/◀▶/✕ — slot-0 quickload, advance, auto mode, text hiding | ✅ |
| Player-name substitution `&姓&`/`&名&` | ✅ |
| Name entry (WM 6): sprite-based IME screen — a 10×5 reading grid, a dictionary of all 2965 L1 kanji (extracted from the exe and verified), 平仮名/片仮名/英数字 keyboards, 後退/取消/決定; fields in mincho, candidates in gothic 18px (as in the PC reference) | ✅ |
| Sound: WAV PCM, a software mixer over SDL Audio | ✅ (no device — silent mode) |
| Music: CD-DA tracks `<gamedir>/CDDA/trackNN.wav` (16 tracks of the reference disc), looping as the original's MCI notification | ✅ |
| Main menu (WM 10): sf-003 background + sf-004 sprite buttons, highlight only while LMB is held (as in the original), title music = track 7 | ✅ |
| WM window transition fades (menu / load / omake / settings / help / name entry): open and close via the original's ±0x10 ticker (15 ticks ~50 ms, per-pixel with clamp; input is swallowed mid-fade) — reverse of the ctors and the 戻る/決定 points | ✅ `--flowtest` (T10) |
| Saves: the `.SAV` format (SYSTEM/GAME/CLEAR/CG) fully reversed — 120-byte records, A–Z variables, G_STEP/G_TEXT0-12/G_NAME/G_TIME; reads original saves, save→load round-trip | ✅ `--savetest` |
| Context menu (right click): owner-draw popup per the reverse — sf-022 rows, settings cascades (sf-023, col2 checkmarks), 10-slot セーブ/ロード cascades, ヘルプ (external SM.HLP or sf-029), 終了 → tf-001 "Return Main Title" with a restart to the title; LMB/RMB outside closes it (TrackPopupMenu) | ✅ `--flowtest` (T9) |
| System screens (WM 12–15): おまけ (player+gallery), 設定, 補足説明; ロード (WM 14) — an interactive 10-slot list per the PC reference | ✅ `--flowtest` (T8) |
| Choices (CS), WM selectors | ✅ (CS — screen per the reference) |
| Video (boot-opening + `MVP` → avi): our own mini-stack without FFmpeg — AVI demuxer + RLE8 + MS ADPCM (~330 lines, `src/movie.cpp`), decoders verified against ffmpeg (frames pixel-exact, audio byte-exact); LMB skip, audio-clock sync | ✅ `--flowtest` |
| Font selection without a rebuild: `--font TTF|NAME`, `--font-list`, `FGOS_FONT` | ✅ |

### Cross†Channel

| Subsystem | Status |
|---|---|
| The `.dsf` language — all 60 commands, semantics from the `cc.exe` disassembly | ✅ |
| Encodings: CP932 (original) and CP1251 (Russian localization) in one binary | ✅ |
| The `.pd` container (PackPlus/PackOnly) — unpacking and **packing**, XOR $FF by signature | ✅ |
| Round-trip identity: unpack → pack = a byte-identical archive (verified against the AnimED reference) | ✅ |
| Sound: Ogg Vorbis 44.1 kHz (stb_vorbis) in the mixer; SE from `se.pd` (121 ogg) play, `SEF n` → system sounds | ✅ SE; voice/BGM are not supported yet |
| Scene runs: headless auto-run of JP and RU (cca0003: 220 steps/40 clicks), the start.dsf title chain, CSQ→$B→RET choices | ✅ |
| Graphics (.png archives), voice (voice.pd), music (bgm.pd), video | ⬜ not supported yet |
