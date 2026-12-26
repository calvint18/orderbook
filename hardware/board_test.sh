#!/bin/sh
# Builds the simulated board and the program that talks to a real one, and runs
# them together (needs Verilator):
#   hardware/board_test.sh <output folder> <day.itch> <symbol> [clock cycles for each bit] [messages]
# A real board has 60 cycles for each bit. Fewer make the simulation faster.
set -eu
folder=$1 day=$2 symbol=$3 bit=${4:-4} messages=${5:-}
root=$(cd "$(dirname "$0")/.." && pwd)
verilator --cc --exe --build --build-jobs 4 --verilate-jobs 1 -O3 --x-assign fast --x-initial fast -Wall -Wno-UNUSEDSIGNAL -Wno-DECLFILENAME \
  -GSETS=8 -GWAYS=2 -GBIT="$bit" --top-module board --Mdir "$folder" -o board_sim -CFLAGS "-std=c++20 -O2 -DBIT_CYCLES=$bit" \
  "$root/hardware/board.sv" "$root/hardware/tick_to_trade.sv" "$root/hardware/framer.sv" \
  "$root/hardware/book.sv" "$root/hardware/trader.sv" "$root/hardware/board_sim.cpp" > /dev/null
${CXX:-c++} -std=c++20 -O2 -I"$root/include" -I"$root/hardware" "$root/hardware/board_run.cpp" "$root/src/itch.cpp" \
  "$root/src/order_book.cpp" -o "$folder/board_run"
rm -f "$folder/port"
"$folder/board_sim" > "$folder/port" &
simulation=$!
trap 'kill $simulation' EXIT
while [ ! -s "$folder/port" ]; do sleep 0.1; done
"$folder/board_run" "$(cat "$folder/port")" "$day" "$symbol" $messages
