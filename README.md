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
./build/orderbook_server --port 9000 --journal orders.log
nc 127.0.0.1 9000
```

The server takes the same commands, one per line, from many connections. It
listens on localhost only and has no authentication: any client can cancel any
order, and a client is not told when its resting order trades. Commands that
arrive together share one disk sync, and no reply is sent before that sync.

## Replay Nasdaq data

`itch_replay` rebuilds every book from a TotalView-ITCH 5.0 daily file and
prints the top five levels for the symbols you name:

```sh
gunzip -c 01302020.NASDAQ_ITCH50.gz | ./build/itch_replay - AAPL MSFT
```

Checked against a full real day, 30 December 2019 (268.7 million messages):

- no unknown orders or malformed messages, and every book is empty at the end
- all 5,529,583 executions checked (9:31 to 15:59) hit the order that the rebuilt
  book had next in line, at the best price
- at 15:59, 4 of 8,891 two-sided books were crossed, all in halted stocks

Sample days are at <https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/>.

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
