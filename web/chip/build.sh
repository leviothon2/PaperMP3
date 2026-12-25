#!/usr/bin/env bash
# Compiles the emulated board to WebAssembly. Usage: build.sh [output folder]. Needs Emscripten (emcc).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; out="${1:-$here/../public}"; mkdir -p "$out"
fn=_malloc,_free,_chip_power_on,_chip_erase,_chip_load,_chip_run,_chip_button,_chip_headphones,_chip_card,_chip_ink,_chip_ink_event,_chip_audio,_chip_audio_rate,_chip_stat,_chip_log_take,_fat_format,_fat_add
emcc -std=gnu11 -O3 -Wall -Wextra -Wno-misleading-indentation -Wno-unused-parameter "$here/cpu.c" "$here/soc.c" "$here/card.c" -lm \
  -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createChip -sENVIRONMENT=worker -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=33554432 -sMAXIMUM_MEMORY=1073741824 \
  -sEXPORTED_FUNCTIONS="$fn" -sEXPORTED_RUNTIME_METHODS='["ccall","UTF8ToString","HEAPU8","HEAPF32"]' -o "$out/chip.js"
ls -l "$out"/chip.*
