# fgos-engine

Реверс-инжиниринг и повторная реализация движка **FGOS** (FlyingShine GOS) на
**C++17 / SDL2**. Первая цель — запуск новеллы **Sadistic Medicine** (1998) на
Linux; задел на Android (см. «Портабельность»).

Статус: **скелет движка запускает игру** — main menu → сценарий → текст → CG →
выборы. Текстовый режим — **NVL** (накопление строк в окне из 13 строк,
затемнение экрана, индикатор «CLICK»), сверен с эталоном VNDB (скриншоты
Plus-релиза 2000 г.; наш дамп — оригинал 1998, см. `docs/FORMATS.md` §1
«Релизы»). Шрифт текста — **IPA Mincho** (оригинал печатал системным
ＭＳ 明朝 — см. §3.2.2). Headless-прогон проходит 17 скриптов от `start`
до поздних сцен.

![первая сцена](docs/img/01_first_scene.png)
![сцена с CG](docs/img/05_scene.png)

## Что уже работает

| Подсистема | Статус |
|---|---|
| `.psf` — загрузка, деобфускация (XOR 0xFF), разбивка строк | ✅ |
| Интерпретатор: TL/TP/TH/TC (NVL-страничная машина), GL/GI/GO, CDP/CDS/WVP/WVS, IF/JP/JF, CS, WM, $var, #G, END | ✅ |
| Мёртвые команды (TTL/RL/CO/WPS/FLOG…) — пропуск, как в оригинале | ✅ |
| `.fgf` — чтение архива, извлечение BMP (8/24 бита) | ✅ |
| Текст: CP932→UTF-32 по таблице, рендер через stb_truetype, перенос строк с кинсоку | ✅ |
| NVL-окно по эталону: накопление строк (≤13), затемнение ~40%, белый текст 23px/30px минчо с обводкой (IPA Mincho), индикатор sf-001/002 из system.fgf | ✅ |
| Подстановка имени игрока `&姓&`/`&名&` | ✅ |
| Звук: WAV PCM, 2-канальный микшер (BGM+SE) на SDL Audio | ✅ (без устройства — тихий режим) |
| Главное меню, выборы (CS), селекторы WM | ✅ (упрощённый UI) |
| Case-insensitive резолвинг имён файлов (Windows-наследие) | ✅ |
| Видео (MVP → avi), сейвы, экраны из system.fgf | ⬜ roadmap |
| Cross†Channel (проверка преемственности форматов) | ⬜ roadmap |

## Сборка

Зависимости: C++17-компилятор, SDL2 (dev). Текст рендерится своим кодом
(stb_truetype), iconv не нужен — CP932-таблица сгенерирована в исходник.

```bash
# обычный Linux
cmake -B build -S engine && cmake --build build -j
# или просто
cd engine && make

# запуск (gamedir — распакованная игра, НЕ включена в репозиторий)
./engine/fgos --gamedir /путь/к/SadisticMedicine

# headless-автопрогон + скриншоты (CI/без иксов)
./engine/fgos --gamedir ... --headless 300 --screenshot-dir shots
```

Опции: `--font TTF` (по умолчанию — бандл `engine/assets/ipam.ttf`, IPA Mincho:
оригинальный движок печатал текст шрифтом ＭＳ 明朝 через GDI), `--scale N`,
`--surname X --given Y` (имя протагониста), `--delay ms` (автопауза).

## Музыка (CD-DA)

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

> Если SDL2-dev ставится без root: `apt-get download libsdl2-dev && dpkg -x
> libsdl2-dev*.deb sdl2dev && make SDL_PREFIX=$PWD/sdl2dev/usr` — заголовки
> подхватятся из распакованного пакета, линковка идёт с системной libSDL2.

## Структура

```
docs/FORMATS.md   — полная документация форматов PSF/FGF/SAV + карта движка
docs/img/         — скриншоты headless-прогона
engine/src/       — движок (интерпретатор, FGF, BMP, шрифт, аудио, UI)
engine/third_party/stb_truetype.h — public-domain растеризатор шрифтов
tools/            — Python-инструменты реверса (fgos_tool.py и др.)
tools/analysis/   — карта переходов сценариев и список развилок
```

## Документация по форматам

Вся собранная информация о движке и форматах данных — в
[docs/FORMATS.md](docs/FORMATS.md): обфускация PSF и точные адреса в `Fgos.exe`,
полная таблица команд с частотами, структура заголовка FGF, семантика
переменных, загрузочная цепочка и аномалии данных.

## Портабельность (задел под Android)

Движок — только C++17 + SDL2 + stdlib:

- CP932 → Unicode по встроенной таблице (`src/cp932_table.inc`, генерируется
  `tools/gen_cp932_table.py`) — без iconv;
- файловый доступ через stdio + case-insensitive индекс каталогов
  (наследование Windows-прошлого игры);
- весь кадр (CG → окно текста → оверлеи) композируется в программный surface
  640×480 и заливается одной текстурой — один рендер-путь для окна, headless и
  мобильного экрана;
- аудио — собственный микшер поверх SDL Audio Callback, без SDL_mixer.

Для Android останется штатная обвязка SDL2 (Gradle + `SDLActivity`,
[README-android.md](https://github.com/libsdl-org/SDL/blob/main/docs/README-android.md)),
перенос `--gamedir` в internal storage; JP-шрифт уже бандлится в
`engine/assets/ipam.ttf`.

## Правовое

Репозиторий содержит только оригинальный код, документацию и инструменты.
Ассеты игры (скрипты, графика, звук) защищены авторским правом и **не входят**
в репозиторий: укажите путь к своей копии через `--gamedir`. Исключение —
`engine/assets/ipam.ttf` (IPAfont © CITPC, лицензия IPA-1, условия в
`engine/assets/IPA-FONT-LICENSE.txt` и `Readme_IPAfont00303.txt`).

Cross†Channel и Sadistic Medicine — произведения их правообладателей.
