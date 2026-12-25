#!/usr/bin/env bash
# Compiles the browser version of the engine into frontend/src/wasm.
# Needs Emscripten (tested with 7.0.5): https://emscripten.org/docs/getting_started
# The result is committed, because Vercel's build machines have no Emscripten.
set -euo pipefail
cd "$(dirname "$0")/.."
out=../frontend/src/wasm
mkdir -p "$out"
em++ -std=c++20 -O3 -Wall -Wextra -Werror -Iinclude wasm/bindings.cpp -o "$out/engine.js" \
    -fwasm-exceptions -flto --no-entry \
    -sMODULARIZE -sEXPORT_ES6 -sENVIRONMENT=web,worker -sFILESYSTEM=0 \
    -sALLOW_MEMORY_GROWTH -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=1GB -sSTACK_SIZE=1MB \
    -sINCOMING_MODULE_JS_API=wasmBinary \
    -sEXPORTED_RUNTIME_METHODS=ccall,HEAPU8 -sEXPORTED_FUNCTIONS=_malloc,_free
ls -l "$out"
