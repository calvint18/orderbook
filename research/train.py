#!/usr/bin/env python3
"""Finds the weights of the price model, and measures it on days it has not seen.

  train.py <signals folder> --train 120825 120925 ... --choose 121225 --test 121625 ... --out models.txt

The signals folder has one folder for each day, made by signal_export. The
weights come from the --train days only. The horizon and the amount of
smoothing are chosen on the --choose days. The --test days are used once, at the
end, and nothing may be changed because of them.
"""
import argparse
import pathlib

import numpy as np

SIGNALS = ["imbalance", "depth", "lean", "flow fast", "flow mid", "flow slow", "trades fast",
           "trades mid", "trades slow", "move fast", "move mid", "move slow", "SPY fast",
           "SPY mid", "SPY slow", "QQQ fast", "QQQ mid", "QQQ slow"]
N = len(SIGNALS)
STEP = 0.25  # seconds between rows


def load(folder, day, stock):
    rows = np.fromfile(folder / day / f"{stock}.f32", np.float32).reshape(-1, N + 2)
    return rows[:, :N], rows[:, N], rows[:, N + 1]


def ahead(bid, ask, seconds):
    """How far the middle price moves in this time, and where that is known."""
    n = round(seconds / STEP)
    mid = (bid + ask) / 2
    known = np.zeros(len(mid), bool)
    known[:-n] = (bid[:-n] > 0) & (bid[n:] > 0)
    move = np.zeros(len(mid), np.float32)
    move[:-n] = mid[n:] - mid[:-n]
    return move, known


class Fit:
    """Ridge regression without a constant: with no signal, no opinion."""

    def __init__(self, days, seconds, limits):
        xx, xy = np.zeros((N, N)), np.zeros(N)
        self.limits = limits
        for x, bid, ask in days:
            y, known = ahead(bid, ask, seconds)
            # A few huge moves would otherwise decide the weights.
            cut = 5 * y[known].std()
            x = np.clip(x[known], -limits, limits).astype(np.float64)
            y = np.clip(y[known], -cut, cut).astype(np.float64)
            xx += x.T @ x
            xy += x.T @ y
        self.scale = np.sqrt(np.diag(xx)) + 1e-12
        self.xx, self.xy = xx / np.outer(self.scale, self.scale), xy / self.scale

    def weights(self, ridge):
        return np.linalg.solve(self.xx + ridge * np.eye(N), self.xy) / self.scale


def score(days, seconds, limits, weights):
    """Share of the movement explained, against a guess of no move; and the correlation."""
    error = total = 0.0
    p, m = [], []
    for x, bid, ask in days:
        y, known = ahead(bid, ask, seconds)
        guess = np.clip(x[known], -limits, limits) @ weights.astype(np.float32)
        error += float(((y[known] - guess) ** 2).sum())
        total += float((y[known] ** 2).sum())
        p.append(guess)
        m.append(y[known])
    p, m = np.concatenate(p), np.concatenate(m)
    return 1 - error / total, float(np.corrcoef(p, m)[0, 1]), p, m


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=pathlib.Path)
    for name in ("train", "choose", "test"):
        parser.add_argument(f"--{name}", nargs="+", required=name != "test", default=[])
    parser.add_argument("--seconds", nargs="+", type=float, default=[1, 2, 5, 10, 30])
    parser.add_argument("--out", type=pathlib.Path)
    args = parser.parse_args()
    if set(args.train) & set(args.choose) or set(args.test) & set(args.train + args.choose):
        parser.error("a day may have only one use")

    stocks = sorted(p.stem for p in (args.folder / args.train[0]).glob("*.f32"))
    data = {(d, s): load(args.folder, d, s) for d in args.train + args.choose + args.test for s in stocks}
    lines = []
    print(f"{'':6}{'horizon':>8}{'ridge':>8}{'R2 choose':>11}" + (f"{'R2 test':>9}{'corr':>7}{'right':>7}" if args.test else ""))
    gains = []
    for stock in stocks:
        train = [data[d, stock] for d in args.train]
        choose = [data[d, stock] for d in args.choose]
        limits = np.quantile(np.abs(np.concatenate([x[bid > 0] for x, bid, _ in train])), 0.995, axis=0) + 1e-9
        best = None
        for seconds in args.seconds:
            fit = Fit(train, seconds, limits)
            for ridge in (1e-4, 1e-2, 1e-1, 1):
                weights = fit.weights(ridge)
                r2 = score(choose, seconds, limits, weights)[0]
                # Compare horizons by the size of the move that is predicted, as
                # that is what has to pay for the trade.
                size = np.sqrt(max(r2, 0)) * np.sqrt(np.mean(np.concatenate(
                    [ahead(b, a, seconds)[0][b > 0] for _, b, a in choose]) ** 2))
                if best is None or size > best[0]:
                    best = size, seconds, ridge, weights, r2
        _, seconds, ridge, weights, r2 = best
        line = f"{stock:6}{seconds:7g}s{ridge:8g}{r2:10.2%} "
        if args.test:
            test = [data[d, stock] for d in args.test]
            r2, corr, p, m = score(test, seconds, limits, weights)
            sure = (np.abs(p) > np.quantile(np.abs(p), 0.9)) & (m != 0)
            line += f"{r2:8.2%}{corr:7.3f}{np.mean(np.sign(p[sure]) == np.sign(m[sure])):7.1%}"
            gains.append(r2)
        print(line)
        lines.append(stock + "".join(f" {w:.6g} {l:.6g}" for w, l in zip(weights, limits)))
    if gains:
        print(f"R2 above zero on the test days for {sum(g > 0 for g in gains)} of {len(gains)} stocks")
        print("right: how often the direction was right for the strongest tenth of predictions, when the price moved")
    if args.out:
        args.out.write_text("# Made by research/train.py from " + " ".join(args.train) + ".\n" + "\n".join(lines) + "\n")


if __name__ == "__main__":
    main()
