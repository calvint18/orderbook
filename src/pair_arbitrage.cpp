#include "orderbook/pair_arbitrage.hpp"

#include <algorithm>
#include <cmath>

namespace orderbook {
namespace {

constexpr double kUnit = 10'000;  // prices are in 1/10000 dollar

double mid(const PairArbitrage::Quote& q) { return static_cast<double>(q.bid + q.ask) / 2; }

}  // namespace

// Buying at the ask and selling at the bid, against the normal ratio.
double PairArbitrage::edge(int buy) const {
  const Quote& b = quotes_[buy];
  const Quote& s = quotes_[1 - buy];
  const auto fee = static_cast<double>(settings_.fee);
  const double paid = std::log(static_cast<double>(b.ask) + fee);
  const double received = std::log(static_cast<double>(s.bid) - fee);
  return received - paid + (buy == 0 ? ratio_ : -ratio_);
}

void PairArbitrage::trade(int which, double shares, const Quote& q) {
  const double price = static_cast<double>(shares > 0 ? q.ask : q.bid) / kUnit;
  const double fee = std::abs(shares) * static_cast<double>(settings_.fee) / kUnit;
  cash_ -= shares * price + fee;
  shares_[which] += shares;
  stats_.fees += fee;
  stats_.volume += std::abs(shares) * price;
}

void PairArbitrage::arrive() {
  const auto [at, buy, dollars] = *order_;
  order_.reset();
  if (!quotes_[0].valid() || !quotes_[1].valid()) return;  // cancelled
  const int sell = 1 - buy;
  const bool closing = position_ != 0;
  const double bought = closing ? -shares_[buy] : dollars * kUnit / mid(quotes_[buy]);
  const double sold = closing ? shares_[sell] : dollars * kUnit / mid(quotes_[sell]);
  // As much as is on offer now, and the same part of both.
  const double part = std::min({1.0, static_cast<double>(quotes_[buy].ask_shares) / bought,
                                static_cast<double>(quotes_[sell].bid_shares) / sold});
  stats_.got += edge(buy) * dollars * part;
  trade(buy, bought * part, quotes_[buy]);
  trade(sell, -sold * part, quotes_[sell]);
  if (closing && part < 1) return;  // the rest waits for the next chance
  position_ = closing ? 0 : buy == 0 ? 1 : -1;
  ++stats_.trades;
}

void PairArbitrage::quote(int which, std::uint64_t time, const Quote& quote) {
  // Orders that got there by now trade at the prices before this change.
  if (order_ && order_->at <= time) arrive();
  const auto ratio = [&] { return std::log(mid(quotes_[0]) / mid(quotes_[1])); };
  if (started_ != 0 && quotes_[0].valid() && quotes_[1].valid()) {
    // This ratio held from the last change until now.
    const double weight = static_cast<double>(time - updated_) / static_cast<double>(settings_.memory);
    ratio_ += (ratio() - ratio_) * (1 - std::exp(-weight));
  }
  updated_ = time;
  quotes_[which] = quote;
  if (quote.valid()) last_[which] = quote;
  if (started_ == 0 && quotes_[0].valid() && quotes_[1].valid()) {
    started_ = time;
    ratio_ = ratio();
  }
  if (order_ || started_ == 0 || time < started_ + settings_.memory) return;
  if (!quotes_[0].valid() || !quotes_[1].valid()) return;

  for (const int buy : {0, 1}) {
    if (position_ == (buy == 0 ? 1 : -1)) continue;  // has this one already
    const double seen = edge(buy);
    if (seen <= settings_.edge) continue;
    const double there = std::min(static_cast<double>(quotes_[buy].ask_shares) * mid(quotes_[buy]),
                                  static_cast<double>(quotes_[1 - buy].bid_shares) * mid(quotes_[1 - buy]));
    double dollars = std::min(settings_.dollars, there / kUnit);
    if (position_ != 0) dollars = std::abs(shares_[buy]) * mid(quotes_[buy]) / kUnit;
    stats_.seen += seen * dollars;
    order_ = Order{time + settings_.latency, buy, dollars};
    return;
  }
}

void PairArbitrage::finish() {
  order_.reset();
  if (position_ != 0) {
    for (const int i : {0, 1}) trade(i, -shares_[i], last_[i]);
    position_ = 0;
    stats_.left = 1;
  }
  stats_.profit = cash_;
}

}  // namespace orderbook
