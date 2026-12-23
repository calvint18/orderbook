# orderbook

A single-instrument limit order book and matching engine in C++20, with
price-time priority and no dependencies.

- **Order types:** limit, market, IOC, FOK, post-only
- **Cancel and modify:** reducing quantity at the same price keeps queue
  position; any other change loses it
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
limit 1 sell 101 50
ok filled=0 resting=50
limit 2 buy 101 60
trade 50 @ 101 (maker 1, taker 2)
ok filled=50 resting=10
```

Type `help` for all commands.

## Design

Each side is a `std::map` from price to level, best price first. Orders at a
level form a FIFO linked list by index into a pooled `std::vector`, and a hash
map finds an order by id.

| Operation | Cost (L = price levels) |
|---|---|
| Best bid / ask | O(1) |
| Add | O(log L), plus O(1) amortized per fill |
| Cancel | O(1) average, O(log L) if it empties the level |

## Tests

- `unit`: each rule and edge case
- `fuzz_*`: random operations compared with a naive model after every step
- `cli`: a scripted session against expected output

The book is not thread-safe, and it does not do self-trade prevention.
