#pragma once

#include <cstdint>
#include <optional>

#include "orderbook/order_book.hpp"

namespace orderbook {

// Arbitrage between two securities that hold nearly the same thing, such as two
// funds on one index. When one is cheap against the other, it buys that one and
// sells the other at the same moment, and does the reverse when that turns round.
//
// It always takes the prices on offer, so each trade pays both spreads and both
// fees. The normal ratio between the two prices is a slow average of the past.
// Orders arrive `latency` later, and get the prices and sizes of that moment.
//
// In its favor: both orders always trade the same part of their size, its trades
// move nothing, short selling is free and always possible, and the small fees on
// sales (SEC and FINRA) are left out. Against it: the orders have no price limit,
// so they trade even if the gap has gone, and it never waits for a better price.
class PairArbitrage {
 public:
  struct Settings {
    std::uint64_t latency = 0;            // ns from seeing prices to trading at them
    double edge = 0.5e-4;                 // wanted after spreads and fees, as a fraction
    std::uint64_t memory = 300'000'000'000;  // ns, of the average ratio
    double dollars = 25'000;              // most to buy, and to sell, in one trade
    Price fee = 30;                       // for each share, in 1/10000 dollar
  };
  struct Quote {
    Price bid = 0, ask = 0;
    TotalQuantity bid_shares = 0, ask_shares = 0;
    bool valid() const { return bid > 0 && ask > bid && bid_shares > 0 && ask_shares > 0; }
  };
  struct Stats {
    std::uint64_t trades = 0;   // positions opened, and positions closed
    std::uint64_t left = 0;     // 1 if finish() had to close a position
    double volume = 0;          // dollars, of both
    double fees = 0;            // dollars
    double profit = 0;          // dollars, after fees and closing the position
    double seen = 0;            // dollars of edge at the moment of deciding
    double got = 0;             // ... and when the orders arrived
  };

  explicit PairArbitrage(const Settings& settings) : settings_(settings) {}

  // The best prices of security 0 or 1 from `time` on.
  void quote(int which, std::uint64_t time, const Quote& quote);
  // Closes what is left at the last proper prices, in any size.
  void finish();
  const Stats& stats() const { return stats_; }

 private:
  struct Order {
    std::uint64_t at;
    int buy;  // which one to buy; the other is sold
    double dollars;
  };
  double edge(int buy) const;  // after spreads and fees, as a fraction
  void arrive();
  void trade(int which, double shares, const Quote& q);

  Settings settings_;
  Quote quotes_[2];
  Quote last_[2];  // the last valid ones
  double ratio_ = 0;  // average of log(price 0 / price 1)
  std::uint64_t started_ = 0, updated_ = 0;
  std::optional<Order> order_;
  int position_ = 0;  // 1 if it holds security 0 and is short of 1, -1 the other way
  double shares_[2] = {0, 0};
  double cash_ = 0;
  Stats stats_;
};

}  // namespace orderbook
