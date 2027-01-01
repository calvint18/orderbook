# Arbitrage between near-identical securities

Written before the test day was opened.

18 pairs, such as SPY/IVV, IBIT/FBTC and GOOG/GOOGL. Six settings of `edge` were
tried on December 9, 2025 (0, 0.5, 1, 2, 4 and 8 basis points). With orders that
take 100 ms to arrive, only 8 made money: $10.68 on 4 trades.

The test: December 8, 2025, once, the same 18 pairs, an edge of 8 basis points and
100 ms. It passes if the profit after fees is above zero on at least 10 trades.
Fewer trades than that say nothing. The other settings are shown next to it, and do
not count.

## Added later, also before the test day was opened

A review found mistakes in the backtest: it closed positions in any size and even at
a missing price, and it opened them in sizes that had gone. The numbers above are
from after the fix (100 ms made $10.70 before it). The rule has not changed.

- The test will probably say nothing. It needs 10 trades, and December 9 had 4: three
  openings and one close. Two positions were still open at the end, and about half of
  the profit comes from valuing them then.
- So here is a second prediction that a day can answer: with 100 ms, each of the edges
  0, 0.5, 1, 2 and 4 loses money on December 8, as each did on December 9 (-$618,
  -$214, -$149, -$86 and -$66).
- December 30, 2019 was also looked at before the rule was written, with an edge of
  0.5: it lost at every delay.

## Result

Run once, on commit `8383e6f`. Profit after fees on December 8, 2025, in dollars:

| Edge (basis points) | No delay | 100 us | 1 ms | 100 ms | Trades at 100 ms |
|---|---|---|---|---|---|
| **8 (the test)** | -42 | -65 | -45 | **-21** | **8** |
| 0 | -144 | -377 | -453 | -541 | 605 |
| 0.5 | -130 | -225 | -205 | -198 | 155 |
| 1 | -63 | -107 | -114 | -163 | 101 |
| 2 | -52 | -83 | -89 | -109 | 64 |
| 4 | -43 | -39 | -40 | -14 | 34 |

- The test says nothing by its own rule: 8 trades, not 10. It did not pass, and it
  lost money. The $10.68 on December 9 was most likely luck.
- The second prediction held: all five other edges lost at 100 ms.
- Every edge lost at every delay, even with none. Speed alone does not rescue this
  simple version.
