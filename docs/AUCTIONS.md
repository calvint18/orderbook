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
| Closing | 14 | Not proven; a better limit than the one shown is likely |

## After a halt: 8

When a stock has fallen 10% in a day, US rules (Regulation SHO, Rule 201) restrict
short sales in it for the rest of that day and the next. The feed announces this
with a `Y` message. In all 8 auctions the restriction was on, and some sell orders
that were priced to trade did not. They were deleted within 2 ms of the auction.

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

- Many came straight back at a price above the best bid, which is where the rule
  allows short sales. The 3,973 shares that MBOT had left were for sale again
  0.1 ms later, one tick above the bid. In NCPL, odd sizes such as 2,232, 1,787
  and 637 shares returned within 1 ms, at $1.60 instead of $1.47.
- No buy order with a better price than the auction was left out, on either day.
- The 77 auctions after a halt without a restriction all match.
- The check applies one rule to all 32 with a restriction, not just these 8: leave
  out the sells that should have traded, did not, and were deleted within 2 ms. It
  finds the 57 orders above and no others, and then all 32 match, for the size and
  for every other order.

MBOT needs one more step. Its order did trade in part, after sells with worse
prices, so the check puts what it traded at the auction price. No other auction
needs that.

What this does not prove: the feed never says that an order is a short sale, or who
deleted it. The rule also uses what happened to an order to decide that it was kept
out, so it explains these auctions and could not have predicted them.

## Closing, ETHA: 1

Three sell orders shown at $25.18 traded at $25.17, so their real limit was better
than the one shown. The check moves such orders to the auction price and ranks
them there by age. One of them, for 100,000 shares, then came ahead of 600 shares
that were shown at $25.17. Nasdaq filled the 600 first, although they were added
only at 16:00:00.476, 0.1 s before the auction. If orders that were shown
at the price go first, this auction matches, and so do the other 13 closing
auctions with moved orders. But this is the only one where it makes a difference,
so it could also be another case of the kind below, and the check was not changed.

## Closing, not proven: 14

In each one the price and the size match. At the auction price, a newer order was
filled ahead of an older one, against time priority. "Passed over" includes orders
that were filled in part.

This is rare. A queue can show it if some of its orders at the auction price were
filled and some were not. In 2019, 546 of 553 such queues follow time priority, and
in 2025, 811 of 818.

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

**The likely cause is a real limit one tick better than the price shown.** Such an
order goes first. Nasdaq shows an order at a worse price when its real one would
match a quote at another exchange. The feed shows neither real limits nor other
exchanges, so this cannot be proven from it. But some orders give themselves away,
because they trade at a price worse than the one shown. The ones that went first
arrived in the same way as those.

*2025.* All 15 orders that went first were shown two ticks from the best opposite
quote on Nasdaq. For 14 of them that quote had just moved one tick away, 0.7 to 371
microseconds earlier. The quote at another exchange may still have been there.

| 2025: orders behind an unfilled older one | Went first | Waited |
|---|---|---|
| Two ticks from a quote that moved away less than 400 us before | 14 | 14 |
| All others | 1 | 3,068 |

The three orders outside ETHA that gave themselves away (AGNC twice, GBDC) show the
same, at 23 to 26 microseconds. The exception is RXST, at 24 ms.

*2019.* These do not show that pattern. But all seven that went first were added
between 15:59:59.912 and .916. Within a millisecond of that are 10 of the 11 orders
that gave themselves away that day. Over all 553 queues, 7 of the 16 orders added
from .911 to .9165 behind an unfilled older one went first, and none of the 1,745
others did.

Both patterns were found by looking at these cases first, and both also fit orders
that did wait. They are leads and not proof.

Ruled out:

- A wrong price, size or side: they match.
- A short-sale restriction, except for PHAT. It was on there, and the order passed
  over is a sell that was deleted 2.04 ms after the auction, so that could also be
  the cause. It was off for the other 13.
- A place lost by cancelling part of an order. Only two of the orders passed over
  had been reduced (IQ, DVLT), and that was before the orders that went first
  were added.
