#!/bin/sh
# Compiles the engine and the simulated market for the browser. Needs Emscripten.
set -e
cd "$(dirname "$0")/.."
em++ -std=c++20 -O3 -Wall -Wextra -Iinclude \
  src/order_book.cpp src/market_sim.cpp web/sim_wasm.cpp -o web/engine.js \
  -sMODULARIZE -sEXPORT_NAME=createEngine -sSINGLE_FILE -sSINGLE_FILE_BINARY_ENCODE=0 \
  -sALLOW_MEMORY_GROWTH -sENVIRONMENT=web,node -sEXPORTED_RUNTIME_METHODS=ccall
