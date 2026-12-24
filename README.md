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

A client logs in first, then sends the same commands, one per line. It can only
cancel, modify or list (`orders <symbol>`) its own orders. Lines starting with
`* ` tell it about its other orders: `fill`, `triggered` and `cancelled`.

Commands that arrive together share one disk sync, and no reply is sent before
that sync. Every 100,000 commands (`--snapshot-every`) the server writes a
snapshot and clears the journal, which takes about 0.4 s for a million resting
orders. The server does nothing else meanwhile.

Limits: it listens on localhost only, because the connection is not encrypted.
Messages about fills are not stored, so a client that was away should check
`orders`. Order ids are shared by all traders of a symbol.

## Replay Nasdaq data

`itch_replay` rebuilds every book from a TotalView-ITCH 5.0 daily file and
prints the top five levels for the symbols you name:

```sh
gunzip -c 01302020.NASDAQ_ITCH50.gz | ./build/itch_replay - AAPL MSFT
```

Sample days are at <https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/>.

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
- Only 9:31 to 15:59 is covered. Halts and reopening auctions are left out, and
  so are fills reported at another price (93,163 and 415,196).
- Hidden orders are not in the feed's book. Stops, icebergs, FOK and self-trade
  prevention are covered only by the random tests.

## Design

Each side is a vector of price levels sorted so that the best price is at the
back. Orders at a level form a FIFO linked list by index into a pooled vector,
and an open-addressing hash map finds an order by id.

| Operation | Cost (L = price levels on that side) |
|---|---|
| Best bid / ask | O(1) |
| Add | O(log L), plus O(1) amortized per fill |
| Cancel | O(1) average |
| Creating or emptying a level | O(levels with a better price) |

The last row is a trade-off: it is close to free near the best price, where
most activity is, but slow for a book with a huge number of levels.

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
- `journal`: recovery after a cut at every byte, corruption, and equivalence of
  the restored exchange
- `server`: client behaviour, and killing the server mid-stream without losing
  any acknowledged order (needs Python 3)
- `cli`: a scripted session against expected output

The book is not thread-safe.
