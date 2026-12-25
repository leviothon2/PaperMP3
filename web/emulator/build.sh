#!/usr/bin/env bash
# Compiles the firmware interface to WebAssembly. Usage: build.sh [output folder]. Needs Emscripten (emcc).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; R="$here/../../firmware"; out="${1:-$here/../public}"; mkdir -p "$out"
ver="$(sed -n 's/^set(FW_VERSION "\(.*\)")/\1/p' "$R/CMakeLists.txt")"; ch="$(sed -n 's/^set(FW_CHANNEL "\(.*\)")/\1/p' "$R/CMakeLists.txt")"
emcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-misleading-indentation \
  -DFW_VERSION="\"$ver\"" -DFW_CHANNEL="\"$ch\"" -DPRODUCT_NAME='"PaperMP3"' \
  -I"$here/stub" -I"$R" -I"$R/Core/Inc" -I"$R/drivers" -I"$R/app" -I"$R/audio" -I"$R/assets" \
  "$here/emulator.c" "$R/app/ui.c" "$R/drivers/gfx.c" "$R/drivers/buttons.c" "$R"/assets/font_ui*.c "$R/audio/eq.c" "$R/audio/timestretch.c" -lm \
  -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createPlayer -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=16777216 \
  -sEXPORTED_FUNCTIONS='["_malloc","_free"]' -sEXPORTED_RUNTIME_METHODS='["ccall","UTF8ToString","HEAPU8","HEAP16","HEAPF32"]' \
  -o "$out/emulator.js"
ls -l "$out"/emulator.*
