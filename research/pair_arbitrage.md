# Arbitrage between near-identical securities

Written before the test day was opened.

18 pairs, such as SPY/IVV, IBIT/FBTC and GOOG/GOOGL. Six settings of `edge` were
tried on December 9, 2025 (0, 0.5, 1, 2, 4 and 8 basis points). With orders that
take 100 ms to arrive, only 8 made money: $10.70 on 4 trades.

The test: December 8, 2025, once, the same 18 pairs, an edge of 8 basis points and
100 ms. It passes if the profit after fees is above zero on at least 10 trades.
Fewer trades than that say nothing. The other settings are shown next to it, and do
not count.
