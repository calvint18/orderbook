# orderbook

A limit order book and matching engine in C++20, with
price-time priority and no dependencies.
`OrderBook` handles one instrument; `Exchange` keeps one per symbol.

- **Order types:** limit, market, IOC, FOK, post-only, stop,
  stop-limit, and iceberg (limit orders that show only part of their size)
- **Cancel and modify:** reducing quantity at the same price keeps queue
  position; any other change loses it
- **Self-trade prevention:** cancel the resting or the incoming order when both
  belong to the same trader
- **Auctions:** collect orders, then trade as many shares as possible at one price
- **Prices** are integer ticks

## Build and test

```sh
cmake -B build && cmake --build build -j
ctest --test-dir build -j4 --output-on-failure
./build/orderbook_bench
```

`scripts/laptop_bench.sh` does all of this in one go, on Linux or a Mac: it builds,
runs the tests, runs the benchmark five times, and prints the machine, the compiler,
and the median and range of each operation. On a Mac it leaves out the server and
the trader, which are only tested on Linux, and names the tests it did not run.

Add `-DORDERBOOK_SANITIZE=ON` to build with ASan and UBSan.

## Try it

```
$ ./build/orderbook_cli
limit ABC 1 sell 101 50
ok filled=0 resting=50
limit ABC 2 buy 101 60
trade 50 @ 101 (maker 1, taker 2)
ok filled=50 resting=10
```

Type `help` for all commands. With `--journal <file>`, every command is on disk
before its reply is printed, and restarting with the same file restores the
books.

### Over TCP

```sh
echo "ann 1 $(openssl rand -hex 16)" > accounts && chmod 600 accounts
./build/orderbook_server --port 9000 --accounts accounts --journal orders.log
nc 127.0.0.1 9000        # then: login ann <token>
```

A client logs in within 5 seconds, then sends the same commands, one per line.
It can only cancel, modify or list (`orders <symbol>`) its own orders. Lines
starting with `* ` are its fills and other events, numbered from 1. After a
break, `events <number>` lists those after that number; the last 10,000 are
kept. Only accounts marked `operator` in the accounts file can run auctions.

Commands that arrive together share one disk sync, and no reply is sent before
that sync. Every 100,000 commands (`--snapshot-every`) a child process writes a
snapshot, and the older journal is then deleted. With a million resting orders
that takes about 0.5 s, and the server itself pauses for about 4 ms at the start
and up to 14 ms at the end.

`server_bench <port> <name> <token>` times the full round trip. On a shared
cloud machine an order took 30 us (median) without a journal and 155 us with
one, most of it waiting for the disk.

Limits: it listens on localhost only, because the connection is not encrypted.
Order ids are shared by all traders of a symbol.

## Watch bots trade

Open `web/index.html` in a browser. Five simple bots trade a made-up stock
through this engine, compiled to WebAssembly, so nothing needs a server. You can
send news, remove the market makers, have a fund sell 5,000 shares, hold an
auction, or place an order and see how many shares are ahead of it.

The bots are in `src/market_sim.cpp` and are tested like the rest. The page only
draws what the engine reports. Their profits say nothing about real trading.

`web/build.sh` rebuilds `web/engine.js` (needs Emscripten), and
`node tests/web_test.js` clicks through the page (needs Playwright).

## A tournament between AI traders

`arena/tournament.py` lets AI models trade one made-up stock against each other
in this order book. Each day has an opening auction, 6.5 hours of trading with
news, fees and rebates, and a closing auction. A competitor sees the market every
15 minutes and after each headline, then says what position it wants and how to
get there. Code carries that out with ordinary orders, once a second. Nobody sets
the price. Two rules without AI trade alongside, to compare with.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
arena/tournament.py --name test --through nobody --results /tmp/results   # free, random decisions
arena/tournament.py                                                       # AI, on your Claude plan
arena/tournament.py --through api                                         # AI, on an API key
node tests/replay_test.js arena/results/*.json                            # check the results
```

The competitors, their model, the number of days and a spending limit are in
`arena/competitors.json`. With Claude Haiku 5.5, five competitors make about 150
decisions a day, which cost about $0.14 at API prices.

To see the results, run `web/serve.sh` and open the address it prints. The page
runs each day again from the saved decisions and compares every profit.

`arena stats 10` describes simulated days and `itch_stats <file> <symbol...>` real
ones, with the same code. Averages over simulated days 1 to 10, beside one real
day (9 December 2025):

| | Simulated | AAPL | AMZN | MSFT |
|---|---|---|---|---|
| Spread, cents | 2.2 | 2.1 | 1.9 | 5.3 |
| Trades a minute | 105 | 109 | 76 | 65 |
| Shares a trade | 117 | 112 | 84 | 47 |
| Orders cancelled | 92% | 92% | 90% | 87% |
| One-minute volatility, basis points | 3.6 | 4.2 | 4.4 | 3.8 |
| Kurtosis of those moves | 13.8 | 8.1 | 10.7 | 6.7 |
| Shares at the best price | 726 | 206 | 139 | 68 |

What is less real: news jumps are sharper (the kurtosis) and more shares wait at
the best price than for these stocks. There is one stock, no wider market, and
the background traders follow rules that I wrote. Profits here say nothing about
real trading.

## Replay Nasdaq data

`itch_replay` rebuilds every book from a TotalView-ITCH 5.0 daily file and
prints the top five levels for the symbols you name:

```sh
gunzip -c 01302020.NASDAQ_ITCH50.gz | ./build/itch_replay - AAPL MSFT
```

`itch_filter - small.itch AAPL MSFT` saves a few stocks to a much smaller file that
all these tools can read. Sample days are at <https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/>.

## Checked against real trades

`itch_match` tests the matching engine itself. ITCH shows which resting orders
traded, but not the incoming order that hit them, so the tool rebuilds each
incoming order from its fills, sends it to the engine, and compares every fill.

| | 30 Dec 2019 | 9 Dec 2025 |
|---|---|---|
| Messages | 268.7 million | 589.6 million |
| Incoming orders rebuilt | 3,633,068 | 6,580,846 |
| ... filled exactly as at Nasdaq | 3,633,068 | 6,580,846 |
| Orders that should rest, and did | 133,358,029 | 324,386,970 |
| Books equal at 15:59 | 8,891 of 8,891 | 12,090 of 12,090 |

What this does and does not show:

- An incoming order's size is the sum of its visible fills, and its limit is the
  worst price it paid. Its real limit is known only for the roughly 50,000 that
  left a remainder on the book. So the check covers which orders fill, in what
  sequence and for how much, but mostly not when an order should stop.
- Only 9:31 to 15:59 is covered. Trading halts are left out, and so are fills reported at another price (93,163 and 415,196).
- Hidden orders are not in the feed's book. Stops, icebergs, FOK and self-trade
  prevention are covered only by the unit and random tests. To show that those
  notice mistakes, `tests/deliberate_bugs.py` puts 46 bugs into these rules, one at
  a time, and checks that a test fails for each.

### Auctions

`itch_auction` holds each of the day's auctions again and compares the fills of
the orders that were visible on the book.

| Same fills for every visible order | 30 Dec 2019 | 9 Dec 2025 |
|---|---|---|
| Opening | 3,086 of 3,086 | 4,420 of 4,420 |
| Closing | 2,530 of 2,537 | 4,189 of 4,197 |
| After a halt | 23 of 24 | 78 of 85 |

Of the 23 that differ, the 8 after a halt fit one cause: while short sales were
restricted, Nasdaq kept some sell orders out. Without those, all 109 match. One
closing auction probably differs because of a choice in the check itself. In the
other 14 a newer order traded ahead of an older one at the same price. It probably
had a better limit than the one shown, but the feed cannot prove that.
[Each one is listed here](docs/AUCTIONS.md). Visible orders traded in 3,615 of the
14,349 auctions; the others can only show that no visible order should have. The
feed does not show orders sent only for an auction, so their total is taken from
the result. That makes this a check of who trades and how much, and not of
finding the price from scratch.

## Try a strategy on a real day

`itch_backtest <file> <latency in us> <symbol...>` runs a simple market maker:
it keeps 100 shares at the best bid and the best ask. It fills only when its
place in the real queue comes up. The common shortcut, filling on any trade at
its price, is shown next to it.

On ten large stocks and both days, with 100 us of latency, it lost money in all
20 cases, before fees and rebates. It earned about half the spread on each fill
and then lost more than that as the price moved against it within a second. The
shortcut counted 1.6 to 3.4 times as many shares. The simulated orders do not
affect the market, which a real strategy's would.

## Predict the price, and trade on it

`Signals` turns the feed into 18 numbers for each stock: how lopsided the best
prices are, which way orders and trades have been flowing, and how SPY and QQQ
just moved. `research/train.py` finds weights for them, one set per stock
(`research/models.txt`).

```sh
./build/signal_export day.itch signals/120825          # for each day
python3 research/train.py signals --train 120825 ... --choose 121225 --test 121625 ... --out models.txt
./build/signal_backtest day.itch models.txt 10         # 10 us of latency
```

The weights come from December 8 to 11, 2025, and the settings from December 12.
December 16 to 18 were used once, for the numbers below, and nothing was changed
afterwards.

| | time ahead | movement explained | direction right |
|---|---|---|---|
| F | 30 s | 3.11% | 81% |
| CSCO | 5 s | 1.95% | 64% |
| AAPL | 2 s | 0.94% | 62% |
| AMD | 10 s | 0.75% | 58% |
| KO | 5 s | 0.48% | 64% |
| INTC | 30 s | 0.38% | 56% |
| QQQ | 1 s | 0.27% | 56% |
| AMZN | 30 s | -0.02% | 51% |
| SPY | 10 s | -0.26% | 49% |
| MSFT | 30 s | -0.48% | 50% |

"Direction right" counts the strongest tenth of the predictions, when the price
moved at all. A tree model (LightGBM) was no better on December 12.

So 7 of 10 stocks are predictable, a little. **It does not make money.** Ten
stocks over the three test days, 100 shares an order, real queue positions,
usual fees and rebates, 10 us of latency:

| | shares traded | profit after fees |
|---|---|---|
| always quoting | 41.2 million | -$59,222 |
| quoting when the prediction agrees | 0.66 million | -$4,188 |
| buying and selling at once, strongest predictions only | 1.97 million | -$25,306 |

The smaller loss comes from trading 98% less. For each share it was larger, 0.63
against 0.14 cents. With swings of about $6,000 over these days, the
-$4,188 cannot be told apart from zero, or from a small profit or loss.

Being slow costs money. Always quoting on December 12 lost $24,772 at 1 us,
$27,812 at 10 us, $32,831 at 100 us and $47,270 at 1 ms.

### Why the trades lost more, and a second try

A resting order does not trade at random. It trades mostly when the price is
about to move against it, and more so when few orders wait behind it. The first
model predicts the price at any moment, so it says nothing about the moments when
an order trades.

`FillModel` answers the right question: what is a *fill* worth a second later,
given the signals and the order's place in the queue? It learns from fills only.
`QueueBacktest` keeps every order's place in the queue.

```sh
./build/queue_backtest day.itch 10 --record fills/120825       # for each day
python3 research/fills.py fills --days 120825 ... --out research/fill_models.txt
./build/queue_backtest day.itch 10 research/fill_models.txt
```

All eight December days were used to build this, each traded with weights from
the other seven. The setting (20 to enter, 40 of lean, at most 500 shares held)
was picked on those days, where about 70 were tried. Then two days that nothing had looked at,
November 28, 2025 (a half day) and June 12, 2026, were run once:

| | shares traded | profit after fees | for each share |
|---|---|---|---|
| 8 December days, always quoting | 98.0 million | -$151,904 | -0.155 cents |
| 8 December days, fill model | 3.1 million | -$1,344 | -0.044 cents |
| November 28, always quoting | 4.7 million | -$4,537 | -0.097 cents |
| November 28, fill model | 0.14 million | +$1,905 | +1.399 cents |
| June 12, always quoting | 8.3 million | +$11,942 | +0.145 cents |
| June 12, fill model | 1.4 million | +$5,951 | +0.434 cents |

So the trades no longer lose more per share than always quoting; on all of these
days they did better. **That is not proof that it makes money.** Over the
December days it roughly broke even, one stock can swing by thousands of dollars
in a day, and on June 12 always quoting earned more in total.

Then came a test whose rules were committed before it ran: the same model and
settings, once, on the 12 other full days on Nasdaq's public site.

| 12 unseen days | shares traded | profit after fees | for each share |
|---|---|---|---|
| Always quoting | 58.2 million | -$161,556 | -0.277 cents |
| Fill model | 2.2 million | -$1,566 | -0.071 cents |

**It did not pass.** The average is -$131 a day, give or take $1,778 (two standard
errors), which is zero as far as this can tell. The model avoids nearly all of the
losses of always quoting, mostly by trading much less, but has not shown a profit.
Ten of these days are from 2019 to 2021 and lost $11,008; the two from 2026 made
$9,442, too few to say more. [Every day is here](research/unseen_days.md).

### Arbitrage between near-identical securities

SPY and IVV hold the same 500 companies, so when one gets cheap against the other
you can buy it and sell the other. `pair_arbitrage` tries this on 18 such pairs,
for orders that take from 0 to 500 ms to arrive:

```sh
gunzip -c day.gz | ./build/pair_arbitrage - 0.5 SPY/IVV GOOG/GOOGL IBIT/FBTC
```

It did not make money. Profit after fees for all 18 pairs and a whole day, wanting
at least 0.5 basis points after costs, with up to $25,000 in each security:

| Delay | 9 Dec 2025 | 8 Dec 2025 |
|---|---|---|
| none | -$33 | -$130 |
| 100 us | -$132 | -$225 |
| 1 ms | -$195 | -$205 |
| 100 ms | -$214 | -$198 |

- Six settings were tried on December 9. The one that made money with a 100 ms delay
  ($11 on 4 trades) was written down as the rule for December 8, before that day was
  opened. There it lost $21 on 8 trades, too few to count either way. All the others
  lost too. [`research/pair_arbitrage.md`](research/pair_arbitrage.md) has the rule
  and every result.
- All the gaps it saw at that setting on December 9 added up to about $220, with no
  delay at all. Spreads, fees and drift while holding cost more than that.
- This is the simplest version. It sees only Nasdaq's prices, always pays the spread,
  and cannot create or redeem fund shares, as the large firms can. It also leaves out
  borrowing costs, FINRA's small fee on sales, and the SEC's, which was zero on these
  two days but has been $20.60 per million since April 2026.

## From market data to an order

`FastPath` does everything in between: the book, the signals, the fill model, the
strategy, the risk checks and the order message, laid out like Nasdaq's OUCH 5.0.
It finds its own orders in the feed, so it knows their exact place in the queue.
`tick_bench <day.itch> <fill_models.txt>` times each message of a real day. On 11 million
messages of a 2019 day, on a shared cloud machine, an order was ready 270 to
370 ns (median) after its message, and 670 to 810 ns at the 99th percentile. The
slowest took 0.3 ms. That is the time inside the
program, without the network card.

`RiskGate` sees every order before it leaves. It limits the size and value of an
order, the position if everything open were filled, the total value, the distance
from the market, the age of the quote and the orders per second. After too large a
loss it stops all trading.

## Connected to an exchange

`trader` runs `FastPath` over a real network, with the protocols that Nasdaq
uses: market data in MoldUDP64 over UDP, and orders in OUCH over SoupBinTCP.
`practice_exchange` is the other side, with the matching engine and other traders.

```sh
export ORDER_PASSWORD=practice
./build/practice_exchange SPY ann 9000 60 100 5000 &   # a minute; loses 1% of the data, breaks the line
./build/trader 127.0.0.1 9000 ann research/fill_models.txt
```

- Lost market data is asked for again. Until it is there, nothing new is sent.
- When the order connection breaks, the trader logs in again, reads what it
  missed, works out which orders never arrived, and cancels the rest. Only then
  does it trade again.
- When the market data stops for five seconds, or with Ctrl-C, it cancels every order
  and leaves.

In the tests both sides agree on every share and cent, and on the place of each order in the
queue, after more than a thousand broken connections.

Limits: this was never connected to a real exchange. The message layouts were
written from memory of Nasdaq's documents and must be checked against them. A
real connection also takes a membership or a broker, a private line and a
certification test. The password travels unencrypted, as SoupBinTCP has it.

## The same in hardware

`hardware/` is a chip design in SystemVerilog. Eight bytes of market data go in
each cycle, as on a 10-gigabit link, and an order comes out. It keeps the book of
one stock, trades on how lopsided the best prices are, and checks position,
pace, trading hours and lost packets.

```sh
hardware/build.sh out && out/hardware_test day.itch SPY   # needs Verilator
hardware/speed.sh out                                     # size and speed on a real chip
```

The test compares each quote and each order with a plain C++ version, then plays
the day at its real pace. On the
full day of December 18 everything matched, 59.9 million messages in each run:

| | open orders | orders sent | last byte in to order out, median | 99% | longest wait for a quote |
|---|---|---|---|---|---|
| SPY | 967 | 93,897 | 16 cycles, 102 ns | 24 cycles, 154 ns | 2.0 us |
| KO | 647 | 5,095 | 16 cycles, 102 ns | 28 cycles, 179 ns | 0.8 us |
| AAPL | 56,549 | 12,242 | 16 cycles, 102 ns | 24 cycles, 154 ns | 7.5 us |

Such a run takes about 25 minutes.

`speed.sh` lays it out on a Lattice ECP5-85. It uses 8% of the logic and 38% of
the memory. The best of three layouts reached 164 MHz, and a 10-gigabit
link needs 156.25; one of the three missed it. AAPL needs a larger table (`build.sh out 15 8`), which needs a
larger chip.

### On a board

`ulx3s.sh` makes the file that programs a ULX3S, an open board with that chip
(the ECP5-85 version). The computer sends market data over USB, and the board
answers with its quotes, its orders and the cycles each order took.

```sh
hardware/ulx3s.sh out && openFPGALoader -b ulx3s out/ulx3s.bit
c++ -std=c++20 -O2 -Iinclude -Ihardware hardware/board_run.cpp src/itch.cpp src/order_book.cpp -o board_run
./board_run /dev/ttyUSB0 day.itch SPY 200000           # compares every answer with the model
```

`board_test.sh` runs the same program against a simulated board, down to each bit
on the serial line. The layout reaches 78 MHz on the slower chip of that board and
runs at 60, so an order takes 16 cycles or 267 ns.

Limits: **it has never run on a real board**, only in simulation. The USB line
is slow, about 2,000 messages a second, so it shows that the chip is right and how many cycles it
takes, not that it keeps up with a live feed. The network port, the exchange
session and the fill model are not in the chip.

## Design

Each side is a sorted array of price levels, cut into blocks of up to 64, with
the best price at the end. Orders at a level form a FIFO linked list by index
into a pooled vector, and an open-addressing hash map finds an order by id.

| Operation | Cost (L = price levels on that side) |
|---|---|
| Best bid / ask | O(1) |
| Add | O(log L), plus O(1) amortized per fill |
| Cancel | O(1) average |
| Creating or emptying a level | moves up to 64 entries, rarely also O(L / 64) |

The blocks came from profiling real order flow. AAPL has about 2,000 levels a
side, and one new level in ten appears hundreds of places from the best price,
where a single array had to move everything in between. Blocks cut the
instructions by 21% and first-level cache misses by 58%.

### Stop orders

A stop triggers on any trade price reached, including one passed partway
through a sweep. Triggered stops run after the order that set them off: buys
first, nearest stop price first, oldest first. Stops they trigger in turn join
the end of the queue.

### Benchmarks

`orderbook_bench` uses generated orders, the same ones on every machine.
Numbers from before December 28, 2026 used other orders and do not compare. `flow_bench` replays real order flow:

```sh
gunzip -c day.gz | ./build/itch_match - --record flow.bin SPY AAPL
./build/flow_bench flow.bin
```

### Memory

A book grows as needed. Orders are stored in fixed chunks and never copied, but
the id table doubles, and that insert pauses: about 11 ms on the way to a
million orders. `reserve()` avoids it. Reserving far more than a book needs is
not free either: it spreads live entries over more memory, which made real
order flow slower.

## Tests

- `unit`: each rule and edge case
- `fuzz_*`: random operations compared with a naive model after every step
- `itch`: publishes a feed from the matching engine and checks that the replayed
  books match it after every event
- `ladder`, `id_map`: the two containers against the standard library
- `feed_book`: the fast feed-only book against `OrderBook`; give it a file to do the
  same on a real day
- `risk`: random orders and fills against a plain recount of every limit
- `fast_path`: trades on the practice exchange through the real message formats,
  with a connection that keeps breaking; both must agree on every share, cent and
  place in the queue
- `live`: the same as two programs over the network, with lost packets
- `queue_backtest`: queue places, fills and latency on small made-up markets
- `hardware_*`: the chip design on a made-up day full of corner cases (needs
  Verilator)
- `board`: the version for a real board, over a simulated serial line
- `market`: the auction check and the strategy test on small made-up feeds
- `market_sim`: shares and money balance after every step of the bot market, and it
  reacts to news, missing market makers and halts as the page says
- `trading_day`: accounts, limits and costs of a tournament day, and whether it
  still looks like the real days
- `tests/replay_test.js`: saved tournaments come out the same in the browser build
- `journal`: recovery after a cut at every byte, corruption, and equivalence of
  the restored exchange
- `power`: simulated power cuts at every step that touches the disk, losing
  whatever had not been synced (needs Python 3 and strace)
- `server`: client behaviour, and killing the server mid-stream without losing
  any acknowledged order (needs Python 3)
- `cli`: a scripted session against expected output
- `python3 -m pytest`: the tournament's own rules (needs pytest)

The book is not thread-safe.
