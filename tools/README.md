# Инструменты

> Язык: **RU** · [EN](README.en.md)

Тулчейн перевода и утилиты реверса. Форматы данных подробно —
[FORMATS.md](../docs/FORMATS.md), процесс перевода —
[TECHNICAL.md](../docs/TECHNICAL.md#перевод-psf-сценариев-fgos).
Все скрипты — Python 3.8+; внешние зависимости указаны в таблице.

## Полный цикл перевода Sadistic Medicine (диалект FGOS)

```bash
# 0. Свой образ диска (MDF/MDS): данные + CD-DA
python3 tools/extract_disc.py образ.mdf распаковка/
#    -> <имя>_data.iso (примонтировать: игра целиком), cdda/trackNN.wav

# 1. Текст: .psf -> файлы перевода (>оригинал / <перевод)
python3 tools/psf_translate.py extract script/ ru/

# 2. Перевод — руками в редакторе (ru/*.txt, UTF-8)

# 3. Проверка: блоки не разъехались, формат CS сохранён
python3 tools/psf_translate.py check script/ ru/
python3 tools/psf_translate.py stats ru/          # прогресс

# 4. Сборка: out/ — готовый drop-in gamedir/script
python3 tools/psf_translate.py rebuild script/ ru/ out/ --enc utf8

# 5. Контроль: побайтовые roundtrip-тесты тулчейна
python3 tools/fgos_tool.py selftest <gamedir>
```

Cross†Channel: архивы PackPlus/PackOnly (`.pd`) распаковываются и
упаковываются обратно байт-идентично —
`python3 tools/cc/pd_unpack.py script.pd out/` (упаковка: `--pack`).
Перевод сценариев CC — правка `.dsf` напрямую (CP932/CP1251).

## Состав

| Инструмент | Назначение |
|---|---|
| `extract_disc.py` | образ диска MDF/MDS → ISO (данные) + WAV (CD-DA) + BIN/CUE |
| `psf_translate.py` | **тулчейн перевода**: extract / rebuild / check / stats |
| `fgos_tool.py` | зонтичный инструмент: psf-decode/encode, fgf-list/extract, selftest |
| `fgf_extract.py` | извлечение BMP из архивов `.fgf`; `--png` — конвертация встроенным энкодером (Pillow не нужен) |
| `bmp2png.py` | батч-конвертация уже извлечённых BMP → PNG (нужен Pillow) |
| `psf_analyze.py` | карта переходов/выборов/переменных/CG по каталогу `.psf` |
| `gen_cp932_table.py` | генератор `engine/src/cp932_table.inc` (CP932 → Unicode) |
| `name_dict_extract.py` | генератор `engine/src/name_dict.h`: словарь 2965 кандзи IME из `Fgos.exe` |
| `pe_sjis.py` | SJIS-строки из секций PE (нужен `pefile`) |
| `pe_cmdtable.py` | таблица команд сценарного языка из PE (нужен `pefile`) |
| `cc/pd_unpack.py` | контейнер `.pd` Cross†Channel: распаковка и упаковка |
| `cc/text_check.cpp` | декодирование `.dsf` без SDL (XOR + детект кодировки) |
| `cc/ogg_check.cpp` | батч-декод ogg из `se.pd` декодером движка |
| `cc/smoke.sh` | smoke-тест диалекта CC на данных игры |

Зависимости: всё — стандартная библиотека Python, кроме `bmp2png.py`
(Pillow) и `pe_sjis.py`/`pe_cmdtable.py` (pefile). `cc/text_check.cpp`
и `cc/ogg_check.cpp` собираются g++ (C++17) с исходниками движка
(`engine/src`) — команды сборки в шапках файлов.

Автозаполнение переводов через LLM API в распространение не входит;
тулчейн рассчитан на ручной перевод.
