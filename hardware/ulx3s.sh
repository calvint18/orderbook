#!/bin/sh
# Makes the file that programs a ULX3S board with an ECP5-85 chip:
#   hardware/ulx3s.sh <output folder>
# Needs nextpnr-ecp5, ecppll and ecppack, and a Yosys with read_slang
# (pip install yowasp-yosys). Then, with the board on USB:
#   openFPGALoader -b ulx3s <output folder>/ulx3s.bit
set -e
mkdir -p "$1"
cp "$(dirname "$0")"/*.sv "$(dirname "$0")"/ulx3s.lpf "$1"
cd "$1"  # that Yosys sees only the folder it runs in
ecppll -i 25 -o 60 -f pll.v > /dev/null
# read_slang wants to know its pins. What is inside comes from pll.v.
echo '(* blackbox *) module pll (input clkin, output clkout0, output locked); endmodule' > pll_pins.sv
"${YOSYS:-yowasp-yosys}" -q -p "read_slang --threads 1 --unroll-limit 100000 --empty-blackboxes --top ulx3s \
    ulx3s.sv board.sv tick_to_trade.sv framer.sv book.sv trader.sv pll_pins.sv; \
  read_verilog -overwrite pll.v; \
  synth_ecp5 -abc9 -top ulx3s; delete t:\$scopeinfo; tee -o size.txt stat; write_json ulx3s.json"
# Without --timing-allow-fail it stops if the design is too slow for 60 MHz.
nextpnr-ecp5 --85k --package CABGA381 --speed 6 --json ulx3s.json --lpf ulx3s.lpf --freq 60 \
  --textcfg ulx3s.config --log layout.txt --quiet
ecppack --compress ulx3s.config ulx3s.bit
grep -E "LUT4|DP16KD|MULT18|TRELLIS_FF" size.txt
grep "Max frequency" layout.txt | tail -1
ls -l ulx3s.bit
