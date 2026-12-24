# Tools

> Language: **EN** · [RU](README.md)

The translation toolchain and reverse-engineering utilities. Data formats
in detail — [FORMATS.md](../docs/FORMATS.en.md); the translation process —
[TECHNICAL.md](../docs/TECHNICAL.en.md#translating-psf-scripts-fgos).
All scripts are Python 3.8+; external dependencies are listed in the table.

## The full Sadistic Medicine translation cycle (FGOS dialect)

```bash
# 0. Your own disc image (MDF/MDS): data + CD-DA
python3 tools/extract_disc.py image.mdf dump/
#    -> <name>_data.iso (mount: the whole game), cdda/trackNN.wav

# 1. Text: .psf -> translation files (>original / <translation)
python3 tools/psf_translate.py extract script/ ru/

# 2. Translate — by hand, in a text editor (ru/*.txt, UTF-8)

# 3. Validation: blocks still aligned, CS format preserved
python3 tools/psf_translate.py check script/ ru/
python3 tools/psf_translate.py stats ru/          # progress

# 4. Rebuild: out/ is a ready drop-in gamedir/script
python3 tools/psf_translate.py rebuild script/ ru/ out/ --enc utf8

# 5. Control: byte-exact toolchain roundtrip tests
python3 tools/fgos_tool.py selftest <gamedir>
```

Cross†Channel: PackPlus/PackOnly archives (`.pd`) unpack and pack back
byte-identically — `python3 tools/cc/pd_unpack.py script.pd out/`
(packing: `--pack`). CC script translation is direct `.dsf` editing
(CP932/CP1251).

## Contents

| Tool | Purpose |
|---|---|
| `extract_disc.py` | MDF/MDS disc image → ISO (data) + WAV (CD-DA) + BIN/CUE |
| `psf_translate.py` | **the translation toolchain**: extract / rebuild / check / stats |
| `fgos_tool.py` | umbrella tool: psf-decode/encode, fgf-list/extract, selftest |
| `fgf_extract.py` | BMP extraction from `.fgf` archives; `--png` converts via the built-in encoder (no Pillow) |
| `bmp2png.py` | batch conversion of already extracted BMP → PNG (requires Pillow) |
| `psf_analyze.py` | jump/choice/variable/CG flow map over a `.psf` directory |
| `gen_cp932_table.py` | generator of `engine/src/cp932_table.inc` (CP932 → Unicode) |
| `name_dict_extract.py` | generator of `engine/src/name_dict.h`: the 2965-kanji IME dictionary from `Fgos.exe` |
| `pe_sjis.py` | SJIS strings from PE sections (requires `pefile`) |
| `pe_cmdtable.py` | the script-language command table from a PE (requires `pefile`) |
| `cc/pd_unpack.py` | the Cross†Channel `.pd` container: unpack and pack |
| `cc/text_check.cpp` | `.dsf` decoding without SDL (XOR + encoding detection) |
| `cc/ogg_check.cpp` | batch ogg decode from `se.pd` with the engine decoder |
| `cc/smoke.sh` | CC-dialect smoke test on game data |

Dependencies: everything is Python stdlib except `bmp2png.py` (Pillow)
and `pe_sjis.py`/`pe_cmdtable.py` (pefile). `cc/text_check.cpp` and
`cc/ogg_check.cpp` are built with g++ (C++17) against the engine sources
(`engine/src`) — build commands are in the file headers.

LLM-API auto-filling of translations is not part of the distribution;
the toolchain is designed for manual translation.
