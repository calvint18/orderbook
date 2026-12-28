# The 23 auctions that differ from Nasdaq

`itch_auction` holds 14,349 of Nasdaq's auctions again. In 23 of them some visible
order gets a different fill. The counts in the README still include all 23 as
differences.

```sh
gunzip -c 12302019.NASDAQ_ITCH50.gz | ./build/itch_auction -
gunzip -c S120925-v50.txt.gz | ./build/itch_auction -
```

| | Auctions | Status |
|---|---|---|
| After a halt | 8 | One cause fits all: sell orders kept out by a short-sale restriction |
| Closing, ETHA | 1 | Probably a choice in this check |
| Closing, 2019 | 7 | Not explained; a hidden better limit is likely |
| Closing, 2025 | 7 | Not explained |

## After a halt: 8

When a stock has fallen 10% in a day, US rules (Regulation SHO, Rule 201) restrict
short sales in it for the rest of that day and the next. The feed announces this
with a `Y` message. In all 8 auctions the restriction was on, and some sell orders
that were priced to trade did not. Nasdaq deleted them within 2 ms of the auction.

| Stock | Time | Sell orders kept out |
|---|---|---|
| MBOT, 2019 | 14:20:41 | 1, after trading 1,027 of its 5,000 shares |
| QCLS | 09:37:58 | 1 |
| QCLS | 09:43:30 | 3 |
| WBUY | 09:48:06 | 2 |
| NCPL | 10:30:50 | 35 |
| JXG | 15:18:27 | 1 |
| JXG | 15:24:39 | 2 |
| OCG | 15:27:33 | 12 |

All but MBOT are from 9 December 2025. The evidence:

- Not one buy order was skipped in this way, only sells.
- The 77 auctions after a halt without a restriction all match.
- The same rule was applied to all 32 with a restriction, not just these 8: leave
  out sells priced to trade that were not filled and were deleted within 2 ms. All
  32 then match, for the size and for every other order.

What it does not prove: the feed never says that an order is a short sale. The
rule also uses what happened to an order to decide that it was kept out, so it
explains these auctions and could not have predicted them.

## Closing, ETHA: 1

Three sell orders shown at $25.18 traded at $25.17, so their real limit was better
than the one shown. The check moves such orders to the auction price and ranks
them there by age. One of them, for 100,000 shares, then came ahead of 600 shares
that were shown at $25.17. Nasdaq filled the 600 first. If orders that were shown
at the price go first, this auction matches, and so do the other 13 closing
auctions with moved orders. But this is the only one where it makes a difference,
so it could also be another case of the kind below, and the check was not changed.

## Closing, not explained: 14

In each one the price and the size match. At the auction price, a newer order was
filled ahead of an older one, against time priority.

| Stock | Passed over | Filled first | Added |
|---|---|---|---|
| PHAT, 2019 | 341 | 1,197 | 15:59:59.914 |
| KMDA, 2019 | 1,200 and 1,300 | 395 | 15:59:59.912 |
| RARX, 2019 | 3,632 | 1,899 | 15:59:59.914 |
| OSPN, 2019 | 8 orders | 1,571 | 15:59:59.914 |
| SPNE, 2019 | 4 orders | 566 | 15:59:59.915 |
| TFSL, 2019 | 6 orders | 2,027 | 15:59:59.915 |
| LIND, 2019 | 3 orders | 1,939 | 15:59:59.912 |
| IQ | 900 and 8,500 | 3 of 1,900 each | 15:59:37.643 |
| XERS | 400 | 200 | 15:59:30.002 |
| RUM | 4 orders | 700 and 300 | 15:59:59.980 |
| RXST | 5 orders | 100 | 15:59:59.926 |
| FOLD | 23,500 | 6 orders | 15:59:59.999 |
| DVLT | 7,002 | 3,200 | 15:58:46.442 |
| CRML | 3 orders | 700 | 15:59:59.992 |

**2019: a better limit than the one shown is likely.** All seven orders that went
first were added between 15:59:59.912 and .916. Within a millisecond of that are 10 of the
11 orders that day which traded at a price worse than the one shown for them, so
their real limit must have been better. A real limit better than the auction price
goes first. In these queues, 7 of the 16 orders from that burst (.911 to .9165) that stood behind
an unfilled older order were filled ahead of it, and none of the 1,745 others. The
burst was picked after seeing the seven, and the feed never shows a real limit, so
this is not proof.

**2025: no cause found.** Ruled out:

- A wrong price, size or side: they match.
- A short-sale restriction: none was on, and one of the seven is on the buy side.
- A place lost by cancelling part of an order. Two of the orders passed over had
  been reduced (IQ, DVLT), but 39 other reduced orders in the same test kept theirs.
- The 2019 burst: no order from those milliseconds went ahead.
- Time priority not being the rule: 811 of the 818 queues that could show a
  difference follow it, and so do 546 of 553 in 2019.
