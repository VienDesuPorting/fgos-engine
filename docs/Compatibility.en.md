# Compatibility

> Language: [RU](Compatibility.md) · **EN**

The engine supports two FlyingShine games — the summary is in the table,
the per-game details in the sections below. Subsystem status tables are
in [TECHNICAL.en.md](TECHNICAL.en.md#subsystem-status).

| Game | Engine | Status |
|---|---|---|
| *Sadistic Medicine* (1998, FlyingShine) | FGOS | ✅ **Fully completable** — the whole scenario, saves, UI, sound, video |
| *Cross†Channel* (2003, FlyingShine) | CC (dialect) | 🔶 Original and Russian-patch scripts play back; of the audio, only sound effects (SE) work. Voice, music and graphics are not supported yet |

## Sadistic Medicine (1998) — FGOS

The game is completable start to finish; the UI behavior is reproduced
from the disassembly. Implemented:

- scenarios: NVL text, choices, CG with fades;
- main menu, name-entry screen (a 2965-kanji IME), system windows, the
  right-click context menu with cascading option panels;
- saving and loading; the `.SAV` format is compatible with the original;
- sound: effects and CD-DA music; video: the opening and in-game clips.

## Cross†Channel (2003) — the CC dialect

The CC dialect is a direct descendant of the FGOS script language.
Implemented:

- `.dsf` script parsing and execution: original Japanese (CP932) and the
  Russian patch (CP1251);
- the `.pd` container: unpacking and repacking with a byte-identical
  round-trip;
- Ogg Vorbis sound effects from `se.pd`.

Voice, music and graphics are not supported yet; the `.pd` container can
already read them, so the next step is playback.

## Translated scripts

Translated scripts are picked up automatically: FGOS — UTF-8 `.psf`
(BOM detected per file), CC — the Russian CP1251 patch. Technical details
in [TECHNICAL.en.md](TECHNICAL.en.md).
