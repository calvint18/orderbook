# A test of the fill model on days it has never seen

Written before any of these days was run.

- **Days:** every full day on Nasdaq's public site that the strategy was not built
  or tested on. 2019: January 30, March 27, July 30, August 30, October 18,
  October 30, December 30. 2020: January 30. 2021: July 13, August 13. 2026: May 15,
  May 18. There are 12, not the 20 or more that I wanted. December 30, 2019 was
  used before, but only to measure speed.
- **Strategy:** `research/fill_models.txt` as committed in 915a434, all ten stocks,
  at most 500 shares held, 40 of lean, margin 20, 10 us of latency, 9:31 to 15:59.
  Nothing is changed or left out afterwards.
- **Main result:** profit after fees over all ten stocks, day by day, and whether
  its average is more than two standard errors above zero.
- **Beside it:** always quoting on the same days, and the result for each share.
- **Known weakness:** most of these days are four to seven years older than the
  days it learned from. Some stocks had very different prices then.

# Results

Run once, with nothing changed afterwards.

| | always quoting | fill model | shares, fill model | cents a share |
|---|---|---|---|---|
| January 30, 2019 | -$13,031 | -$941 | 116,680 | -0.806 |
| March 27, 2019 | -$5,476 | -$533 | 50,884 | -1.047 |
| July 30, 2019 | -$11,677 | +$17 | 19,776 | +0.084 |
| August 30, 2019 | -$13,847 | -$6,173 | 48,274 | -12.788 |
| October 18, 2019 | -$7,297 | -$1,533 | 43,780 | -3.502 |
| October 30, 2019 | +$1,849 | +$1,264 | 71,488 | +1.769 |
| December 30, 2019 | -$29,113 | -$1,429 | 47,758 | -2.992 |
| January 30, 2020 | -$11,863 | -$2,273 | 110,484 | -2.057 |
| July 13, 2021 | -$22,532 | -$146 | 54,528 | -0.268 |
| August 13, 2021 | -$4,672 | +$740 | 30,640 | +2.414 |
| May 15, 2026 | -$16,069 | +$2,594 | 691,294 | +0.375 |
| May 18, 2026 | -$27,828 | +$6,848 | 908,902 | +0.753 |
| **All 12** | **-$161,556** | **-$1,566** | **2,194,488** | **-0.071** |

**It did not pass.** The average was -$131 a day with a standard error of $889, so
the result is zero as far as this can tell. It made money on 5 of the 12 days.
Always quoting lost $13,463 a day on average, with a standard error of $2,697.

Seen only afterwards, so ideas for a next test and not findings:

- The ten days from 2019 to 2021 lost $11,008 and the two from 2026 made $9,442.
  Two days are too few to say that it works on recent ones.
- AMZN lost $11,605. Until its split in 2022 it cost well over $1,000 a share,
  which the model never saw in the days it learned from.
