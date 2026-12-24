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
  prevention are covered only by the random tests.

### Auctions

`itch_auction` holds each of the day's auctions again and compares the fills of
the orders that were visible on the book.

| Same fills for every visible order | 30 Dec 2019 | 9 Dec 2025 |
|---|---|---|
| Opening | 3,086 of 3,086 | 4,420 of 4,420 |
| Closing | 2,530 of 2,537 | 4,189 of 4,197 |
| After a halt | 23 of 24 | 78 of 85 |

The 23 that differ are not explained. Visible orders traded in 3,615 of the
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

`orderbook_bench` uses generated orders. `flow_bench` replays real order flow:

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

The book is not thread-safe.
