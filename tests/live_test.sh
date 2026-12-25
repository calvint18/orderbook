#!/bin/sh
# Runs the practice exchange and the trader as two programs that only share the
# network. Data packets get lost and the order connection keeps breaking. At the
# end both must report the same shares, position, profit and open orders.
#   live_test.sh <folder with the programs> [port]
set -eu
port=${2:-$((20000 + $$ % 20000))}
folder=$(mktemp -d)
trap 'rm -r "$folder"' EXIT
export ORDER_PASSWORD=practice
# It likes a queue that is longer on its own side, and shares waiting behind.
awk 'BEGIN { printf "TEST"; for (i = 0; i < 30; ++i) printf " %d 1000", i == 0 ? 60 : i == 23 ? 5 : 0; print "" }' \
  > "$folder/models.txt"
"$1/practice_exchange" TEST ann "$port" 8 20 300 > "$folder/exchange" &
exchange=$!
status=0
timeout 60 "$1/trader" 127.0.0.1 "$port" ann "$folder/models.txt" > "$folder/trader" || status=$?
wait $exchange
cat "$folder/exchange" "$folder/trader"
[ $status -eq 0 ]
cmp "$folder/exchange" "$folder/trader"
grep -q ' open 0$' "$folder/trader"
[ "$(cut -d' ' -f2 "$folder/trader")" -gt 500 ]

# Joining late, and leaving with Ctrl-C: no order may stay behind.
port=$((port + 3))
"$1/practice_exchange" TEST ann "$port" 5 > "$folder/exchange" &
exchange=$!
sleep 1
"$1/trader" 127.0.0.1 "$port" ann "$folder/models.txt" > "$folder/trader" &
trader=$!
sleep 2
kill -INT $trader
wait $trader
wait $exchange
cat "$folder/exchange" "$folder/trader"
# The market moves on afterwards, so the profit differs.
[ "$(cut -d' ' -f1-4,7-8 "$folder/exchange")" = "$(cut -d' ' -f1-4,7-8 "$folder/trader")" ]
grep -q ' open 0$' "$folder/exchange"

# The exchange disappears: the trader must notice and give up.
port=$((port + 3))
"$1/practice_exchange" TEST ann "$port" 60 > /dev/null &
exchange=$!
(sleep 1; kill -KILL $exchange) &
status=0
timeout 20 "$1/trader" 127.0.0.1 "$port" ann "$folder/models.txt" > /dev/null 2> "$folder/problem" || status=$?
cat "$folder/problem"
[ $status -eq 1 ]
grep -q 'lost the market data' "$folder/problem"
