#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "orderbook/order_book.hpp"

namespace orderbook {

// Checks that every order must pass before it leaves, whatever the strategy
// wants. The limits count open orders as if all of them had filled, so no
// combination of fills can break one.
//
// Money and prices are integers in units of 1/10000 dollar.
class RiskGate {
 public:
  struct Limits {
    Quantity order_shares = 1'000;
    std::int64_t order_value = 500'000'0000;
    std::int64_t position = 5'000;            // shares in one stock, either way
    std::int64_t gross_value = 5'000'000'0000;  // all positions and open orders
    std::int64_t collar = 100;                // furthest from the market, in 1/10000 of it
    std::uint64_t max_age = 1'000'000'000;    // ns since the stock's last quote
    std::size_t orders_per_second = 1'000;
    std::int64_t loss = 20'000'0000;          // stops everything
  };
  enum class Verdict : std::uint8_t {
    Pass, Stopped, OrderSize, OrderValue, Collar, StaleQuote, Position, GrossValue, TooMany
  };

  RiskGate(const Limits& limits, std::size_t stocks)
      : limits_(limits), stocks_(stocks), sent_(std::max<std::size_t>(limits.orders_per_second, 1)) {}

  // The latest middle price. Also stops trading if the loss limit is reached.
  void quote(std::size_t stock, Price middle, std::uint64_t time) {
    Stock& s = stocks_[stock];
    s.time = time;
    if (middle == s.middle || middle <= 0) return;
    profit_ += s.position * (middle - s.middle);
    gross_ += s.worst() * (middle - s.middle);
    s.middle = middle;
    check_loss();
  }

  // Checks an order and, if it passes, counts it as open.
  Verdict send(std::size_t stock, Side side, Price price, Quantity shares, std::uint64_t time) {
    Stock& s = stocks_[stock];
    if (stopped_) return Verdict::Stopped;
    if (shares == 0 || shares > limits_.order_shares) return Verdict::OrderSize;
    if (price <= 0 || price > limits_.order_value / shares) return Verdict::OrderValue;
    if (s.middle == 0 || time > s.time + limits_.max_age) return Verdict::StaleQuote;
    if (std::abs(price - s.middle) * 10'000 > limits_.collar * s.middle) return Verdict::Collar;
    std::int64_t& open = s.open[static_cast<int>(side)];
    const std::int64_t held = side == Side::Buy ? s.position : -s.position;
    if (held + open + shares > limits_.position) return Verdict::Position;
    const std::int64_t before = s.worst();
    open += shares;
    const std::int64_t added = (s.worst() - before) * s.middle;
    // An order that only reduces what is held is always allowed here.
    if (added > 0 && gross_ + added > limits_.gross_value) {
      open -= shares;
      return Verdict::GrossValue;
    }
    // A ring of the last sends: the oldest must be a second ago.
    if (count_ >= sent_.size() && time < sent_[count_ % sent_.size()] + 1'000'000'000) {
      open -= shares;
      return Verdict::TooMany;
    }
    sent_[count_++ % sent_.size()] = time;
    gross_ += added;
    return Verdict::Pass;
  }

  // Part of an open order traded. `fee` is negative for a rebate.
  void filled(std::size_t stock, Side side, Price price, Quantity shares, std::int64_t fee = 0) {
    Stock& s = stocks_[stock];
    const std::int64_t before = s.worst();
    s.open[static_cast<int>(side)] -= shares;
    const std::int64_t change = side == Side::Buy ? shares : -std::int64_t{shares};
    s.position += change;
    profit_ += change * (s.middle - price) - fee;
    gross_ += (s.worst() - before) * s.middle;
    check_loss();
  }

  // Part of an open order will never trade: it was cancelled or rejected.
  void closed(std::size_t stock, Side side, Quantity shares) {
    Stock& s = stocks_[stock];
    const std::int64_t before = s.worst();
    s.open[static_cast<int>(side)] -= shares;
    gross_ += (s.worst() - before) * s.middle;
  }

  void stop() { stopped_ = true; }  // stays stopped until a person makes a new gate
  bool stopped() const { return stopped_; }
  std::int64_t profit() const { return profit_; }
  std::int64_t gross() const { return gross_; }
  std::int64_t position(std::size_t stock) const { return stocks_[stock].position; }
  std::int64_t open(std::size_t stock, Side side) const {
    return stocks_[stock].open[static_cast<int>(side)];
  }

 private:
  struct Stock {
    Price middle = 0;
    std::uint64_t time = 0;
    std::int64_t position = 0;
    std::int64_t open[2] = {};
    // The largest position, either way, that fills could lead to.
    std::int64_t worst() const { return std::max(position + open[0], open[1] - position); }
  };
  void check_loss() {
    if (profit_ <= -limits_.loss) stopped_ = true;
  }

  Limits limits_;
  std::vector<Stock> stocks_;
  std::vector<std::uint64_t> sent_;
  std::size_t count_ = 0;
  std::int64_t profit_ = 0;
  std::int64_t gross_ = 0;
  bool stopped_ = false;
};

}  // namespace orderbook
