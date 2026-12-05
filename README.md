# fgos-engine

Реверс-инжиниринг и повторная реализация движков визуальных новелл
FlyingShine на **C++17 / SDL2**. Один интерпретатор — два диалекта:

- **FGOS** — *Sadistic Medicine* (1998): полноценный движок — игра
  проходится целиком: главное меню → ввод имени → сценарий (NVL-текст,
  выборы, CG с фейдами) → звук и музыка CD-DA → **сейвы/загрузки**
  (формат `.SAV` вскрыт и совместим с оригиналом) → контекстное меню
  правой кнопки с каскадами настроек, списками слотов, справкой и
  возвратом на титул — поведение повторено по дизассемблеру до адресов
  оригинала;
- **Cross†Channel** (2003, FlyingShine) — прямое родство кодовых баз
  подтверждено (наследие языка сценариев FGOS при переписанной кодовой
  базе): движок играет сценарии оригинала (CP932) и с русским переводом
  (CP1251, патч russcr), контейнер `.pd` распаковывается **и упаковывается**
  с байт-идентичным round-trip.

Форматы и карта движка —
[docs/FORMATS.md](docs/FORMATS.md).

![титульный экран](docs/img/00_title_menu.png)
![первая сцена](docs/img/01_first_scene.png)
![контекстное меню с каскадом слотов](docs/img/08_ctx_slot_cascade.png)

## Что уже работает

### FGOS (Sadistic Medicine)

| Подсистема | Статус |
|---|---|
| `.psf` — загрузка, деобфускация (XOR 0xFF), разбивка строк | ✅ |
| Интерпретатор: TL/TP/TH/TC (NVL-страничная машина), GL/GI/GO, CDP/CDS/WVP/WVS, IF/JP/JF, CS, WM, $var, #G, END | ✅ |
| Мёртвые команды (TTL/RL/CO/WPS/FLOG…) — пропуск, как в оригинале | ✅ |
| `.fgf` — чтение архива, извлечение BMP (8/24 бита) | ✅ |
| Текст: CP932→UTF-32 по таблице, рендер через stb_truetype, перенос строк с кинсоку | ✅ |
| NVL-окно по эталону: ≤13 строк, затемнение ~40%, IPA Mincho 23/30px с обводкой | ✅ |
| Индикаторы ожидания: sf-001 «CLICK» после строки (TL), sf-002 «лист» на TP/конце страницы, мигание | ✅ |
| Панель инструментов (CToolbarWindow): sf-006+sf-005, кнопки ◀◀/◀/◀▶/✕ — quickload слота 0, advance, авто-режим, скрытие текста | ✅ |
| Подстановка имени игрока `&姓&`/`&名&` | ✅ |
| Ввод имени (WM 6): IME-экран на спрайтах — сетка чтений 10×5, словарь всех 2965 L1-кандзи (извлечён из exe и сверен), клавиатуры 平仮名/片仮名/英数字, 後退/取消/決定; поля — минчо, кандидаты — готик 18px (как в PC-эталоне) | ✅ |
| Звук: WAV PCM, софт-микшер поверх SDL Audio | ✅ (без устройства — тихий режим) |
| Музыка: CD-DA треки `<gamedir>/CDDA/trackNN.wav` (16 дорожек эталонного диска), луп как MCI-нотификация оригинала | ✅ |
| Главное меню (WM 10): фон sf-003 + кнопки-спрайты sf-004, подсветка только при зажатой ЛКМ (как в оригинале), титульная музыка = трек 7 | ✅ |
| Фейды переходов WM-окон (меню / загрузка / おまけ / настройка / справка / ввод имени): открытие и закрытие через ±0x10-тикер оригинала (15 тиков ~50 мс, попиксельно с клампом; ввод на фейде поглощается) — реверс кторов и 戻る/決定-точек | ✅ `--flowtest` (T10) |
| Сейвы: формат `.SAV` (SYSTEM/GAME/CLEAR/CG) вскрыт полностью — записи 120 байт, переменные A–Z, G_STEP/G_TEXT0-12/G_NAME/G_TIME; чтение сейвов оригинала, roundtrip сохранить→загрузить | ✅ `--savetest` |
| Контекстное меню (правый клик): owner-draw popup по реверсу — строки sf-022, каскады настроек (sf-023, чекмарки col2), каскады 10 слотов セーブ/ロード (sf-026 белые метки / sf-025 тёмные, окно x=2..312, рантайм — имя/дата; наведённая строка подсвечивается белым текстом данных; панель сдвигается вверх минимально — у низа экрана), ヘルプ (внешний SM.HLP либо sf-029), 終了 → tf-001 «Return Main Title» с перезапуском на титул, закрытие окна → qf-001 «Quit»; закрытие ЛКМ/ПКМ вне меню (TrackPopupMenu) | ✅ `--flowtest` (T9) |
| Системные экраны (WM 12–15): おまけ (плеер+галерея), 設定, 補足説明 — фоны + кнопка 「タイトルに戻る» (240,382); ロード (WM 14) — интерактивный список 10 слотов по PC-эталону: запечённые пилюли/сферы sf-020, зелёная сфера sf-021 на занятых, текст FILE01+имя/дата (порт-фикс переполнения времени), клик → lf-001 → загрузка | ✅ `--flowtest` (T8) |
| Выборы (CS), селекторы WM | ✅ (CS — экран по эталону) |
| Видео (boot-opening + `MVP` → avi): свой мини-стек без FFmpeg — AVI-демуксер + RLE8 + MS ADPCM (~330 строк, `src/movie.cpp`), декодеры сверены с ffmpeg (кадры pixel-exact, аудио byte-exact); opening.avi 320×240 по центру при старте (окно MOVIE оригинала), `MVP name` — полный кадр 640×480 (окно MOVIE2), звук ролика — в микшер, ЛКМ-скип как в оригинале, синхронизация по аудио-часам; `FGOS_NO_MOVIE=1` — портовый opt-out | ✅ `FGOS_MOVIE_SHOTS=1`, `--flowtest` |

### Cross†Channel

| Подсистема | Статус |
|---|---|
| Язык `.dsf` — все 60 команд, семантика по дисассемблеру `cc.exe` | ✅ |
| Кодировки: CP932 (оригинал) и CP1251 (русская локализация) в одном бинаре | ✅ |
| Контейнер `.pd` (PackPlus/PackOnly) — распаковка и **упаковка**, XOR $FF по сигнатуре | ✅ |
| Round-trip identity: распаковка → упаковка = байт-идентичный архив (сверено с эталоном AnimED) | ✅ |
| Звук: Ogg Vorbis 44.1 кГц (stb_vorbis) в микшере, слоты CC 0=голос/1=BGM/2,3=SE | ✅ SE; голос/BGM ждут архивы |
| SE из `se.pd` (121 ogg) играют, `SEF n` → системные звуки | ✅ SE; системные (0/109/152/153/155) ждут каталог Sound/ |
| Прогон сцен: headless-автопрогон JP и RU (cca0003: 220 шагов/40 кликов), титульная цепочка start.dsf, выборы CSQ→$B→RET | ✅ |
| Графика (.png-архивы), голос (voice.pd), музыка (bgm.pd), видео | ⬜ ждём данные с диска |

## Сборка

Зависимости: C++17-компилятор, SDL2 (dev). Текст рендерится своим кодом
(stb_truetype), Ogg Vorbis — своим декодером (stb_vorbis), iconv не нужен —
CP932-таблица сгенерирована в исходник.

```bash
# обычный Linux
cmake -B build -S engine && cmake --build build -j
# или просто
cd engine && make

# FGOS: gamedir — распакованная игра Sadistic Medicine (не в репозитории)
./engine/fgos --gamedir /путь/к/SadisticMedicine

# Cross†Channel: gamedir с подкаталогами script/ (распакованный script.pd)
# и se/ (распакованный se.pd); для русской версии — файлы патча russcr в script/
./engine/fgos --gamedir /путь/к/cc_game --entry cca0003

# headless-автопрогон + скриншоты (CI/без иксов)
./engine/fgos --gamedir ... --headless 300 --screenshot-dir shots
```

Опции: `--font TTF|NAME` — путь к шрифту **или просто имя** одного из
бандлов в `engine/assets` (регистр и расширение не важны:
`--font NotoSansJP-SemiBold` = `--font notosansjp-medium.ttf`);
`--font-list` — показать доступные шрифты (путь + размер) и выйти;
`--font-size 16-27`, `--font-bold` (вес NVL-текста), `--scale N`,
`--surname X --given Y` (имя протагониста), `--delay ms`
(автопауза), `--load-slot N` (стартовать сразу из сейва), `--savetest`
(roundtrip сохранить→загрузить), `--flowtest` (полный прогон контекстного
меню инжектом событий). Диалект и кодировка выбираются автоматически по
содержимому gamedir (явно: `--dialect auto|fgos|cc`,
`--encoding auto|cp932|cp1251`). Служебные снимки UI оверлеев —
`FGOS_OVERLAY_SHOTS=1`. Переменная окружения `FGOS_FONT` принимает те же
значения (путь или имя бандла), что и `--font`.

## Данные Cross†Channel

Игра лежит в архивах PackPlus-линейки (формат — FORMATS.md §10.1,
сверен с эталонной реализацией AE - VN Tools, которую нам прислали, и
исходной документацией Edward Keyes / insani):

```
script.pd  PackPlus  — 311 .dsf + 4 .def, XOR 0xFF          -> gamedir/script/
se.pd      PackOnly  — 121 ogg (44100 Гц)                  -> gamedir/se/
voice.pd / bgm.pd     — тот же контейнер (ожидаем)
```

Инструмент — `tools/cc/pd_unpack.py` (распаковка и упаковка; упакованные
нами архивы байт-идентичны фабричным — пригодны как drop-in замена,
например script.pd с переведёнными файлами для оригинального exe):

```bash
python3 tools/cc/pd_unpack.py script.pd game/script        # распаковка
python3 tools/cc/pd_unpack.py --pack game/script out.pd \
    --sig PackPlus --layout original                       # упаковка
sh tools/cc/smoke.sh   # smoke-тест CC-конфигурации (бинарь/workdir/sdl — см. шапку)
```

Эталонные юниты AnimED сохранены в `tools/cc/reference/animed/` для
провенанса.

## Музыка (CD-DA, FGOS)

Оригинальный диск — смешанный режим: трек 1 = данные (Mode2/XA, игра +
инсталлятор), треки 2–17 = CD-DA (BGM). Команда `CDP n f` в скриптах играет
физическую дорожку `n` через MCI cdaudio (`f` — флаг повтора; «трек 1» —
слот тишины). Движок читает те же дорожки из

```
<gamedir>/CDDA/track02.wav ... track17.wav   # 44100 Гц, стерео, 16 бит
```

Извлечь их из образа диска: `python3 tools/extract_disc.py <папка с
SadisticMedicine.mdf+.mds> <выход>` (или любым риппером cue/bin). Без папки
CDDA движок продолжит без музыки, отметив это в логе.

Те же треки работают и на **оригинальном** `Fgos.exe` без физического CD:
`tools/winmm_proxy/` — прокси `winmm.dll`, который кладётся рядом с exe и
эмулирует MCI cdaudio через `CDDA\trackNN.wav` (луп и звуки WVP работают;
подробности — tools/winmm_proxy/README.md, анализ — docs/FORMATS.md §6.1).

## Графика (.fgf): извлечение и PNG

`tools/fgf_extract.py` — извлечение BMP из архивов `.fgf` с опциональной
конвертацией в PNG (энкодер встроенный, Pillow не нужен; поддержаны оба
варианта ассетов — 24-битные `16Bit/*.fgf` и 8-битные палитровые
`8Bit/*.fgf`, логика декодера повторяет engine/src/bmp.cpp):

```bash
python3 tools/fgf_extract.py --list 16Bit/system.fgf      # оглавление
python3 tools/fgf_extract.py 16Bit/*.fgf -o out           # сырые BMP
python3 tools/fgf_extract.py --png 16Bit/system.fgf -o out        # только PNG
python3 tools/fgf_extract.py --png --keep-bmp 8Bit/title.fgf -o out  # BMP+PNG
python3 tools/fgf_extract.py --png --skip-stub --filter 'sf-0*' \
    16Bit/event.fgf -o out   # без заглушек 1x1, по маске имён
```

Каждый архив пишется в свой подкаталог `out/<имя архива>/`. `fgos_tool.py`
(`fgf-list` / `fgf-extract --png`) — тонкие обёртки над этим же модулем.
Проверено: raw-извлечение байт-идентично старой выгрузке, декодер
попиксельно совпадает с PIL (40/40 на system+8Bit+load; event.fgf —
168 CG → PNG за ~6 с).

> Если SDL2-dev ставится без root: `apt-get download libsdl2-dev && dpkg -x
> libsdl2-dev*.deb sdl2dev && make SDL_PREFIX=$PWD/sdl2dev/usr` — заголовки
> подхватятся из распакованного пакета, линковка идёт с системной libSDL2.

## Структура

```
docs/FORMATS.md   — полная документация форматов (PSF/FGF/SAV; CC: .dsf, .pd) + карта движка
docs/img/         — скриншоты headless-прогонов
engine/src/       — движок (интерпретатор, PSF/DSF, FGF, BMP, шрифт, аудио+Vorbis, UI)
engine/third_party/     — stb_truetype.h, stb_vorbis.c (public domain)
tools/            — Python-инструменты реверса (fgos_tool.py, extract_disc.py и др.)
tools/cc/         — Cross†Channel: pd_unpack.py, smoke.sh, text_check, ogg_check,
                    reference/animed/ (эталонные юниты AE - VN Tools)
tools/analysis/   — карта переходов сценариев и список развилок
tools/winmm_proxy/ — прокси winmm.dll для оригинального Fgos.exe
```

## Документация по форматам

Вся собранная информация о движках и форматах данных — в
[docs/FORMATS.md](docs/FORMATS.md): обфускация PSF и точные адреса в
`Fgos.exe`, полная таблица команд с частотами, структура заголовка FGF,
семантика переменных, загрузочная цепочка и аномалии данных; по
Cross†Channel — §10: карта `cc.exe`, все 60 команд `.dsf` с адресами
хендлеров, контейнер PackPlus/PackOnly с доказательством round-trip
identity, инвентарь `se.pd` и сверка с корпусом сценариев.

## Портабельность (задел под Android)

Движок — только C++17 + SDL2 + stdlib:

- CP932 → Unicode по встроенной таблице (`src/cp932_table.inc`, генерируется
  `tools/gen_cp932_table.py`) — без iconv;
- файловый доступ через stdio + case-insensitive индекс каталогов
  (наследование Windows-прошлого игр);
- весь кадр (CG → окно текста → оверлеи) композируется в программный surface
  640×480 и заливается одной текстурой — один рендер-путь для окна, headless и
  мобильного экрана;
- аудио — собственный микшер поверх SDL Audio Callback, без SDL_mixer;
  Ogg Vorbis — stb_vorbis (public domain), без системных кодеков.

Для Android останется штатная обвязка SDL2 (Gradle + `SDLActivity`,
[README-android.md](https://github.com/libsdl-org/SDL/blob/main/docs/README-android.md)),
перенос `--gamedir` в internal storage; JP-шрифт уже бандлится в
`engine/assets/ipam.ttf`.

## Правовое

Репозиторий содержит только оригинальный код, документацию и инструменты.
Ассеты игр (скрипты, графика, звук) защищены авторским правом и **не входят**
в репозиторий: укажите путь к своей копии через `--gamedir`. Исключения:

- `engine/assets/ipam.ttf`, `engine/assets/ipag.ttf` (IPAfont © CITPC,
  лицензия IPA-1, условия в `engine/assets/IPA-FONT-LICENSE.txt` и
  `Readme_IPAfont00303.txt`): минчо — текст/поля ввода имени, готик —
  таблица кандидатов (как в PC-эталоне);
- `engine/third_party/` — public domain (stb_truetype, stb_vorbis);
- `tools/cc/reference/animed/` — юниты AE - VN Tools (© 2007-2014 WinKiller
  Studio & Contributors), сохранены как эталон формата `.pd`.

Cross†Channel и Sadistic Medicine — произведения их правообладателей.
