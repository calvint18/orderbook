#!/bin/sh
# Builds the simulated hardware and its test (needs Verilator):
#   hardware/build.sh <output folder> [sets, log2] [ways]
set -e
cd "$(dirname "$0")/.."
verilator --cc --exe --build --build-jobs 4 --verilate-jobs 1 -O3 --x-assign fast --x-initial fast -Wall -Wno-UNUSEDSIGNAL -Wno-DECLFILENAME \
  -GSETS="${2:-12}" -GWAYS="${3:-4}" --top-module tick_to_trade --Mdir "$1" -o hardware_test \
  -CFLAGS "-std=c++20 -O2 -I$PWD/include -I$PWD/hardware" \
  hardware/tick_to_trade.sv hardware/framer.sv hardware/book.sv hardware/trader.sv \
  "$PWD/hardware/test.cpp" "$PWD/src/itch.cpp" "$PWD/src/order_book.cpp" > /dev/null
