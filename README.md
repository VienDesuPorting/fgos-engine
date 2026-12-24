# FGOS Engine

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C.svg)](engine/src)
[![SDL2](https://img.shields.io/badge/SDL2-frontend-1E1E1E.svg)](engine/Makefile)
[![Platform](https://img.shields.io/badge/platform-Linux-3DDC84.svg)](#задел-для-будущих-платформ)

**RU** · [EN](README.en.md)

**FGOS Engine** — восстановленный с нуля движок визуальных новелл
FlyingShine: реверс-инжиниринг и повторная реализация на **C++17 / SDL2**.
Один интерпретатор — два диалекта сценариев: **FGOS** (*Sadistic Medicine*,
1998) и **Cross†Channel** (2003).

Проект начался с попытки запустить и локализовать *Sadistic Medicine* без
оригинального исполняемого файла Windows. Сейчас игра проходится от начала
до конца: меню, сценарии, звук, видео и система сохранений работают.

Русской версии *Sadistic Medicine* раньше не существовало: движок построен
под нашу собственную локализацию игры — первую на русском языке. Готовые
переводы и игровые ассеты в репозиторий **не входят** (см. [Правовое](#правовое)).

Проект **VienDesu! Porting Team**.

[![Скриншоты](https://img.shields.io/badge/%D0%A1%D0%BA%D1%80%D0%B8%D0%BD%D1%88%D0%BE%D1%82%D1%8B-13_%D0%BA%D0%B0%D0%B4%D1%80%D0%BE%D0%B2-3DDC84?style=for-the-badge)](docs/Screenshots.md)
[![Совместимость](https://img.shields.io/badge/%D0%A1%D0%BE%D0%B2%D0%BC%D0%B5%D1%81%D1%82%D0%B8%D0%BC%D0%BE%D1%81%D1%82%D1%8C-1_%D0%B8%D0%B3%D1%80%D0%B0-blueviolet?style=for-the-badge)](docs/Compatibility.md)

## Скриншоты

Несколько кадров из *Sadistic Medicine*, запущенной в FGOS Engine:

![Главное меню](docs/img/00_title_menu.png)

![Воспроизведение сценария](docs/img/01_first_scene.png)

Остальные кадры — в [галерее](docs/Screenshots.md).

## Сборка

Нужны компилятор с C++17, CMake 3.16+ и SDL2 (dev). Текст рендерится своим
кодом (stb_truetype), Ogg Vorbis — своим декодером (stb_vorbis); iconv не
нужен — CP932-таблица сгенерирована в исходник.

В Debian и Ubuntu:

```bash
sudo apt install build-essential cmake libsdl2-dev
```

Из корня репозитория:

```bash
cmake -B build -S engine && cmake --build build -j
# или
cd engine && make
```

Исполняемый файл: `build/fgos` (при сборке через make — `engine/fgos`).

> Если SDL2-dev ставится без root: `apt-get download libsdl2-dev && dpkg -x
> libsdl2-dev*.deb sdl2dev && make SDL_PREFIX=$PWD/sdl2dev/usr` — заголовки
> подхватятся из распакованного пакета, линковка идёт с системной libSDL2.

Официально собираем и проверяем Linux; про Windows и Android — в разделе
[Задел для будущих платформ](#задел-для-будущих-платформ).

## Запуск

Движку нужен распакованный каталог игры; оригинальные файлы в репозиторий
не входят.

```bash
# Sadistic Medicine: gamedir — распакованная игра
./build/fgos --gamedir /путь/к/SadisticMedicine

# Cross†Channel: gamedir с подкаталогами script/ и se/ (распакованные .pd)
./build/fgos --gamedir /путь/к/cc_game --entry cca0003
```

### Режим без графического окна

Подходит для автоматических проверок и снятия скриншотов:

```bash
./build/fgos --gamedir /путь/к/SadisticMedicine \
    --headless 300 --screenshot-dir shots
```

Остальные опции — выбор шрифта `--font` без пересборки, проверки
`--savetest` и `--flowtest`, автопрогон для CI — описаны в
[docs/TECHNICAL.md](docs/TECHNICAL.md#запуск-и-опции-командной-строки).

## Локализация

- **FGOS**: оригинальные сценарии CP932 и переведённые UTF-8 (BOM-детект
  на файл);
- **Cross†Channel**: оригинальные CP932 и русский патч CP1251.

Готовые переводы не распространяются: движок подхватит их, если положить
файлы в каталог игры. Инструменты входят в репозиторий — указатель
и полный цикл в [tools/README.md](tools/README.md); тулчейн извлечения
и обратной сборки сценариев описан в
[технической документации](docs/TECHNICAL.md#перевод-psf-сценариев-fgos).

## Задел для будущих платформ

Движок — только C++17 + SDL2 + стандартная библиотека: встроенная
CP932-таблица (без iconv), собственный софт-микшер (без SDL_mixer), весь
кадр композится в программный surface 640×480 и заливается одной
текстурой — один рендер-путь для окна, headless-режима и мобильного
экрана.

- **Android** — задел готов: остаётся штатная обвязка SDL2 (Gradle +
  `SDLActivity`); шрифты уже входят в поставку `engine/assets/`.
- **Windows** — в планах: `_WIN32`-ветки в коде уже есть
  (`FindFirstFileA`, `_mkdir`, `_fullpath`), нужна сборка и проверка под
  MinGW.

Детали — [docs/TECHNICAL.md](docs/TECHNICAL.md#портабельность-задел-под-android).

## Известные ограничения и планы

- **Cross†Channel**: голос, музыка и графика пока не поддерживаются;
- разнос монолита `main.cpp` (3872 строки) на модули screens/nvl/tests;
- чтение `Fgos.ini` (сейчас 640×480 — константа; обе игры 640×480);
- kinsoku-набор переноса — только японская пунктуация (для русской
  типографики достаточно, но можно расширить);
- порты на Android и Windows (см. [Задел для будущих
  платформ](#задел-для-будущих-платформ)).

## История

- **Ноябрь 2026** — старт проекта: реверс PSF/FGF и первый headless-прогон
  *Sadistic Medicine*; NVL-текст по PC-эталону, CD-DA, комплект IPA Mincho.
- Подтверждено родство с движком *Cross†Channel* — добавлен второй
  диалект: 60 команд `.dsf`, CP1251, контейнер `.pd` с байт-идентичным
  round-trip.
- Реверс UI по дизассемблеру: панель инструментов, титульное меню,
  IME-экран ввода имени на 2965 кандзи, формат сейвов `.SAV`, контекстное
  меню с каскадами, Omake (CD-плеер + CG-галерея), AVI-плеер без FFmpeg.
- **Декабрь 2026** — тулчейн перевода (334/334 файла, 17273/17273 блока),
  русская локализация движка (перенос по словам, UTF-8-сейвы, выбор шрифта
  из терминала); аудит кода — убраны шелл-ауты, UB и O(n)-кэши.
- Проект открыт под GPLv3 и продолжается командой VienDesu! Porting Team.

## Участники и компоненты

- **VienDesu! Porting Team** — реверс, движок, инструменты, русская
  локализация (первая);
- **SDL2** (zlib) — окно, аудио, ввод;
- **stb_truetype, stb_vorbis** (public domain, sean barrett) — шрифты и
  Ogg Vorbis;
- **IPAfont** (© CITPC, лицензия IPA-1) — минчо/готика, как в
  PC-эталоне;
- **Noto Sans JP** (SIL Open Font License 1.1) — запасные шрифтовые
  комплекты;
- **AE - VN Tools** (© 2007–2014 WinKiller Studio & Contributors) —
  эталонная реализация формата `.pd`, использовалась для валидации
  round-trip.

## Правовое

Репозиторий содержит только собственный код и документацию. Ассеты игр
(скрипты, графика, звук) защищены авторским правом и **не входят** в
репозиторий: укажите путь к своей копии через `--gamedir`. Готовые
переведённые скрипты и эталонные исходники сторонних утилит в
распространение также не входят. Исключения:

- `engine/assets/ipam.ttf`, `engine/assets/ipag.ttf` (IPAfont © CITPC,
  лицензия IPA-1, условия в `engine/assets/IPA-FONT-LICENSE.txt` и
  `Readme_IPAfont00303.txt`);
- `engine/assets/NotoSansJP-Medium.ttf`, `engine/assets/NotoSansJP-SemiBold.ttf`
  (SIL Open Font License 1.1, текст — `engine/assets/NotoSansJP-OFL.txt`);
- `engine/third_party/` — public domain (stb_truetype, stb_vorbis).

*Sadistic Medicine* и *Cross†Channel* — произведения их правообладателей.
Этот проект — некоммерческая разработка движка и инструментов; для запуска
нужна ваша собственная копия игры.

## Лицензия

Код проекта распространяется по **GNU GPL v3** — см. [LICENSE](LICENSE).
Copyleft: любые производные движка обязаны оставаться открытыми и под
GPL — «спрятать» наработки в проприетарный блоб лицензия не позволяет.

Copyright (C) 2026 VienDesu! Porting Team
