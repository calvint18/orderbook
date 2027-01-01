# The core engine in five answers

Five things to be able to explain without notes. Links go to the code as it was
at commit `bedc5d5`, so the line numbers stay right.

## 1. Price-time priority

The best price trades first, and at one price the oldest order trades first.
[`match`](https://github.com/calvint18/orderbook/blob/bedc5d5/src/order_book.cpp#L519)
(`src/order_book.cpp:519`) is two loops. The outer one takes the best level on the
other side and stops at the incoming order's limit. The inner one trades with the
front of that level's queue. Trades happen at the resting order's price. What is
left of a limit order joins the back of its queue, as does an iceberg's next slice.

**Example.** Sells arrive: A, 5 at 101; B, 3 at 100; C, 4 at 100. A buy
for 9 at 101 takes B's 3 and C's 4 at 100, then 2 of A's at 101. A keeps 3.

**Q: Why does making an order bigger lose its place?**
([`modify`](https://github.com/calvint18/orderbook/blob/bedc5d5/src/order_book.cpp#L342), `:342`)
Otherwise you could queue early with one share, then grow to 10,000 ahead of people
who showed theirs. Shrinking alone keeps it.

## 2. The blocked level array

[`Ladder`](https://github.com/calvint18/orderbook/blob/bedc5d5/include/orderbook/ladder.hpp#L18)
(`include/orderbook/ladder.hpp:18`) holds one side's prices, sorted, best at the end.
Reading or removing the best is O(1).

Inserting into one long array moves everything after the new price. So the array is cut
into blocks of up to 64. An insert finds its block by binary search and moves at most
64 entries. A full block splits in two, which also shifts the short list of blocks
([`split`](https://github.com/calvint18/orderbook/blob/bedc5d5/include/orderbook/ladder.hpp#L147), `:147`).

Sell prices are stored with their bits flipped, which reverses their order. The best is
then always the highest key, and the same code serves both sides.

**Q: Why not `std::map`, whose inserts are O(log L)?**
The first version used one. A map allocates every price separately, so walking it jumps
around memory. Here up to 64 neighbours sit side by side. Be honest: blocks were
measured against a single array, not against a map.

## 3. First in, first out, by index

Orders at one price form a doubly linked list. The links are 32-bit positions in a
pool, not pointers
([`Order`](https://github.com/calvint18/orderbook/blob/bedc5d5/include/orderbook/order_book.hpp#L228),
`include/orderbook/order_book.hpp:228`). New orders join at the tail, and matching takes
from the head.
[`detach`](https://github.com/calvint18/orderbook/blob/bedc5d5/src/order_book.cpp#L617)
(`src/order_book.cpp:617`) takes an order out of the middle by joining its neighbours,
so a cancel never walks the queue.

Freed positions are reused. The
[pool](https://github.com/calvint18/orderbook/blob/bedc5d5/include/orderbook/pool.hpp#L16)
grows 1,024 orders at a time and never moves the ones it has.

**Q: Why indexes instead of pointers?**
They take 4 bytes instead of 8, and a copied book still works, because position 7 means
the same order in the copy. A copied pointer would point into the old book.

## 4. The id map

A cancel arrives with only an order id.
[`IdMap`](https://github.com/calvint18/orderbook/blob/bedc5d5/include/orderbook/id_map.hpp#L13)
(`include/orderbook/id_map.hpp:13`) turns it into a pool position. It is one flat array:
hash the id to a place, and step forward until you find it or an empty place. The array
is never more than half full, so walks stay short.

Ids usually arrive in sequence, so each run of 8 stays together in memory and only the
runs are scattered
([`home`](https://github.com/calvint18/orderbook/blob/bedc5d5/include/orderbook/id_map.hpp#L79), `:79`).

**Q: How do you erase without breaking later lookups?**
An emptied place would cut off ids stored past it. So
[`erase`](https://github.com/calvint18/orderbook/blob/bedc5d5/include/orderbook/id_map.hpp#L45)
(`:45`) checks the entries that follow and moves one back whenever the hole lies on its
path. No "deleted" markers build up. The worst case is an insert that doubles the array,
because it copies everything. Reserving enough up front avoids it.

## 5. How `itch_match` checks the engine

Nasdaq's feed shows which resting orders traded, but not the order that hit them. All
its fills share a nanosecond, so
[`finish`](https://github.com/calvint18/orderbook/blob/bedc5d5/src/itch_match.cpp#L141)
(`src/itch_match.cpp:141`) rebuilds it: the opposite side, the sum of the fills plus any
remainder, and the worst price paid as its limit, unless a remainder shows the real one. The engine must then produce the same fills in
sequence. All 6,580,846 rebuilt orders matched on 9 December 2025, and all 3,633,068 on
30 December 2019.

**Q: Isn't that circular, since you build the order from the answer?**
Partly. Size and limit come from the fills, so it mostly can't show that the engine stops
at the right moment. It does show that the engine picks the right resting orders in the
right sequence. Only 9:31 to 15:59 is checked, without halts, hidden
orders or fills reported at another price.
