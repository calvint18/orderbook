#!/usr/bin/env python3
"""Finds the weights of the fill model: what a fill is worth, given what was known before it.

  fills.py <fills folder> --days 120825 120925 ... --out fill_models.txt
  fills.py <fills folder> --days 120825 120925 ... --leave-out <folder>

The fills folder has one folder for each day, made by queue_backtest --record.
The second form writes one file for each day, trained on all the other days, so
that every day can be traded with weights that have not seen it.
"""
import argparse
import pathlib

import numpy as np

SIGNALS = ["imbalance", "depth", "lean", "flow fast", "flow mid", "flow slow", "trades fast",
           "trades mid", "trades slow", "move fast", "move mid", "move slow", "SPY fast",
           "SPY mid", "SPY slow", "QQQ fast", "QQQ mid", "QQQ slow"]
VALUES = SIGNALS + ["one", "spread", "away", "front", "ahead", "behind",
                    "long imbalance", "long depth", "long flow", "long trades", "thin", "wide"]
N = len(VALUES)
# Trends over 15 seconds and more did not repeat from day to day.
USED = [i for i, name in enumerate(VALUES) if not name.endswith("slow") and name not in ("move mid", "SPY mid", "QQQ mid")]
SIGN, PRICE, SHARES, SECOND, MID = N, N + 1, N + 2, N + 3, N + 4  # columns after the values
REBATE = 20  # 1/10000 dollar a share
RIDGE = 3e-3


def load(folder, day, stock):
    rows = np.fromfile(folder / day / f"{stock}.f32", np.float32).reshape(-1, MID + 3)
    # What a share earned: the middle price a second later against the price paid.
    return rows[:, USED], rows[:, SIGN] * (rows[:, MID] - rows[:, PRICE])


class Day:
    def __init__(self, x, y, limits, cut):
        x = np.clip(x, -limits, limits).astype(np.float64) / limits
        self.xx, self.xy = x.T @ x, x.T @ np.clip(y, *cut)


def weights(days, limits):
    xx, xy = sum(d.xx for d in days), sum(d.xy for d in days)
    return np.linalg.solve(xx + RIDGE * np.trace(xx) / len(xx) * np.eye(len(xx)), xy) / limits


def line(stock, w, limits):
    out = np.zeros((N, 2))
    out[USED] = np.stack([w, limits], 1)
    return stock + "".join(f" {a:.6g} {b:.6g}" for a, b in out)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=pathlib.Path)
    parser.add_argument("--days", nargs="+", required=True)
    parser.add_argument("--stocks", nargs="+")
    parser.add_argument("--out", type=pathlib.Path)
    parser.add_argument("--leave-out", type=pathlib.Path)
    args = parser.parse_args()
    stocks = args.stocks or sorted(p.stem for p in (args.folder / args.days[0]).glob("*.f32"))
    files = {day: [] for day in args.days}
    final = []
    for stock in stocks:
        raw = [load(args.folder, d, stock) for d in args.days]

        def fit(chosen):
            limits = np.quantile(np.abs(np.concatenate([x for x, _ in chosen])), 0.99, axis=0) + 1e-6
            cut = np.quantile(np.concatenate([y for _, y in chosen]), [0.005, 0.995])
            return line(stock, weights([Day(x, y, limits, cut) for x, y in chosen], limits), limits)

        if args.leave_out:
            for i, day in enumerate(args.days):
                files[day].append(fit(raw[:i] + raw[i + 1:]))
        if args.out:
            final.append(fit(raw))
    head = "# Made by research/fills.py from "
    if args.leave_out:
        args.leave_out.mkdir(parents=True, exist_ok=True)
        for day, lines in files.items():
            others = " ".join(d for d in args.days if d != day)
            (args.leave_out / f"{day}.txt").write_text(head + others + ".\n" + "\n".join(lines) + "\n")
    if args.out:
        args.out.write_text(head + " ".join(args.days) + ".\n" + "\n".join(final) + "\n")


if __name__ == "__main__":
    main()
