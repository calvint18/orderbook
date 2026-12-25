#!/bin/sh
# Lays the design out on a Lattice ECP5-85 chip and reports its size and speed:
#   hardware/speed.sh <output folder>
# Needs nextpnr-ecp5, and a Yosys with read_slang (pip install yowasp-yosys).
set -e
mkdir -p "$1"
rm -f "$1"/layout?.txt
cp "$(dirname "$0")"/*.sv "$1"
cd "$1"  # that Yosys sees only the folder it runs in
"${YOSYS:-yowasp-yosys}" -q -p "read_slang --threads 1 --unroll-limit 100000 --top chip chip.sv tick_to_trade.sv framer.sv book.sv trader.sv; \
  synth_ecp5 -abc9 -top chip; tee -o size.txt stat; write_json chip.json"
for seed in 1 2 3; do
  nextpnr-ecp5 --um5g-85k --speed 8 --package CABGA756 --json "chip.json" --freq 156.25 --seed $seed \
    --lpf-allow-unconstrained --timing-allow-fail --log "layout$seed.txt" --quiet &
done
wait
grep -E "LUT4|DP16KD|MULT18|TRELLIS_FF" "size.txt"
for seed in 1 2 3; do grep "Max frequency" "layout$seed.txt" | tail -1; done
