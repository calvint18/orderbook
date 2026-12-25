#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "orderbook/signals.hpp"

namespace orderbook {

// Predicts what a fill would be worth, for an order with a certain place in the
// queue. That is a different question from where the price will go: a resting
// order fills mostly when the price is about to move against it, and the more so
// the fewer orders wait behind it. research/fills.py finds the weights, from
// fills only.
//
// The signals are turned around for sells, so buys and sells share one model.
struct FillModel {
  enum Value {
    kOne = Signals::kCount,
    kSpread,  // in 1/10000 dollar
    kAway,    // ticks behind the best price
    kFront,   // share of the queue that is ahead
    kAhead, kBehind,  // log(1 + shares / 100)
    // Some signals count for more in a long queue: the signal times kBehind / 5.
    kLongImbalance, kLongDepth, kLongFlow, kLongTrades,
    kThin,    // 1 if kBehind is below 1
    kWide,    // 1 if the spread is more than a cent
    kCount
  };
  static constexpr std::array<int, 4> kLong{Signals::kImbalance, Signals::kDepth, Signals::kFlowFast,
                                            Signals::kTradeFast};
  using Values = std::array<float, kCount>;

  std::array<float, kCount> weights{};
  std::array<float, kCount> limits{};  // values are cut off here

  static Values values(const Signals::Values& signals, Side side, float spread, float away,
                       float ahead, float behind) {
    Values v;
    const float sign = side == Side::Buy ? 1.f : -1.f;
    for (std::size_t i = 0; i < signals.size(); ++i) v[i] = sign * signals[i];
    v[kOne] = 1;
    v[kSpread] = spread;
    v[kAway] = away;
    v[kFront] = ahead / (ahead + behind + 100);
    v[kAhead] = std::log1p(ahead * 0.01f);
    v[kBehind] = std::log1p(behind * 0.01f);
    for (std::size_t i = 0; i < kLong.size(); ++i) {
      v[kLongImbalance + i] = v[static_cast<std::size_t>(kLong[i])] * v[kBehind] * 0.2f;
    }
    v[kThin] = v[kBehind] < 1 ? 1.f : 0.f;
    v[kWide] = spread > 100 ? 1.f : 0.f;
    return v;
  }

  // In 1/10000 dollar for each share: the middle price a second later against the
  // price paid.
  float worth(const Values& v) const {
    float sum = 0;
    for (std::size_t i = 0; i < v.size(); ++i) {
      sum += weights[i] * std::min(std::max(v[i], -limits[i]), limits[i]);
    }
    return sum;
  }
};

}  // namespace orderbook
