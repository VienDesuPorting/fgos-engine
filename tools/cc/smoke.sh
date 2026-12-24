#!/bin/sh
# fgos-engine: Cross Channel skeleton smoke test.
#
# Prerequisites:
#   - engine built:  cd engine && SDL_PREFIX=<sdl-dev>/usr make
#   - CC data unpacked:
#       game/script/    = decoded script.pd contents (311 .dsf + 4 .def)
#       game_ru/script/ = russcr patch files        (311 .dsf + 6 .def)
#       se_pd/           = unpacked se.pd           (121 .ogg, PackOnly)
#       game*/se/        = same oggs for the engine (se dir convention)
#     (tools/cc/pd_unpack.py does the archives; russcr ships with the RU patch)
#
# Usage: tools/cc/smoke.sh <cc-workdir> [<engine-binary>] [<sdl-lib-dir>]
#   cc-workdir    (required) layout as above: game/ game_ru/ se_pd/ ...
#   engine-binary default: repo layout engine/fgos (build it first)
#   sdl-lib-dir   optional LD_LIBRARY_PATH for a non-system SDL2
set -e
E=${2:-"$(dirname "$0")/../../engine/fgos"}   # repo default; build engine first
W=${1:?usage: smoke.sh <cc-workdir> [<engine-binary>] [<sdl-lib-dir>]}
SDL=${3:-}
[ -n "$SDL" ] && export LD_LIBRARY_PATH=$SDL
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy

echo "== 1. Оригинал (CP932): сцена cca0003, 40 кликов =="
"$E" --gamedir "$W/game" --entry cca0003 --headless 40 \
     --screenshot-dir "$W/shots_jp" 2>&1 | grep -v '^\[fgos\]' | tail -3

echo "== 2. Русификатор (CP1251): та же сцена =="
"$E" --gamedir "$W/game_ru" --entry cca0003 --headless 40 \
     --screenshot-dir "$W/shots_ru" 2>&1 | tail -2

echo "== 3. Выбор (CSQ -> \$B -> RET): CCC0006c =="
"$E" --gamedir "$W/game_ru" --entry CCC0006c --headless 5 2>&1 | tail -2

echo "== 4. Настоящий вход start.dsf (титульная цепочка) =="
"$E" --gamedir "$W/game_ru" --entry start --headless 60 2>&1 | tail -3

echo "== 5. Декод текста (CP1251/CP932 без SDL) =="
S=$(dirname "$0")              # tools/cc
SRC="$S/../../engine/src"      # engine sources (git layout)
g++ -std=c++17 -I"$SRC" -o /tmp/text_check \
    "$S/text_check.cpp" \
    "$SRC/cp932.cpp" "$SRC/psf.cpp"
/tmp/text_check "$W/game_ru/script/cca0003.dsf" | head -3
/tmp/text_check "$W/script_pd/cca0003.dsf" | head -3

echo "== 6. SE из se.pd (PackOnly): батч-декод всех ogg =="
g++ -std=c++17 -I"$SRC" -I"$S/../../engine/third_party" \
    -o /tmp/ogg_check "$S/ogg_check.cpp" \
    "$SRC/ogg.cpp"
/tmp/ogg_check "$W/se_pd"

echo "== 7. SE в бою: сцена с WVP-слотами 2/3 (JP) =="
"$E" --gamedir "$W/game" --entry cca0003 --headless 40 2>&1 \
    | grep -E "playing|headless done"

echo "SMOKE OK"
