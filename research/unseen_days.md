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
