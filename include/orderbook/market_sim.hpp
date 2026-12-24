#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "orderbook/order_book.hpp"

namespace orderbook {

// A made-up market in one stock, where simple bots trade through a real
// OrderBook. Prices are in cents. The same seed and calls give the same market.
//
// The stock has a true value that wanders at random, and only the informed bot
// sees it. The others know the book and their own trades.
class MarketSim {
 public:
  enum Trader : TraderId { TightMaker = 1, WideMaker, Informed, Trend, Crowd, Fund, You };
  static constexpr std::size_t kTraders = 7;

  struct Account {
    bool active = true;
    std::int64_t position = 0;
    std::int64_t cash = 0;
    std::uint64_t traded = 0;  // shares
  };
  struct Print {
    std::uint64_t step;
    Price price;
    Quantity quantity;
    int direction;  // 1 if the buyer took, -1 if the seller did, 0 in an auction
    TraderId maker;
    TraderId taker;
  };

  explicit MarketSim(std::uint32_t seed);

  void step(int count = 1);

  void set_active(TraderId trader, bool active);  // turning a bot off cancels its orders
  void news(int cents) { value_ += cents; }       // moves the true value
  void fund_sells(Quantity shares);               // as an iceberg that shows 100 at a time
  void halt(int steps);                           // collects orders, then reopens with an auction

  // For the person watching. Returns the engine's answer.
  Result place(Side side, OrderType type, Price price, Quantity quantity);
  bool cancel(OrderId id);  // only their own orders

  const OrderBook& book() const { return book_; }
  const Account& account(TraderId trader) const { return accounts_[trader - 1]; }
  std::int64_t profit(TraderId trader) const;  // with the position valued at mid()
  double value() const { return value_; }
  double mid() const { return mid_; }
  std::uint64_t steps() const { return step_; }
  std::uint64_t requests() const { return requests_; }  // sent to the engine
  std::uint64_t trades() const { return trades_; }
  bool halted() const { return book_.in_auction(); }
  int halt_left() const { return halt_left_; }

  // Everything the page draws. Includes the trades since the last call.
  std::string json();

 private:
  struct Quote {
    OrderId id = 0;
    Price price = 0;
  };
  struct Maker {
    Trader trader;
    double half_spread;
    Quantity size;
    double skew;  // cents that the quotes shift for each share held
    double guess = 0;
    std::int64_t seen = 0;  // position at the last look
    Quote quotes[2];
  };
  struct Aging {
    std::uint64_t until;
    OrderId id;
  };

  Result send(TraderId trader, Side side, OrderType type, Price price, Quantity quantity,
              Quantity display = 0);
  void drop(OrderId id);
  void settle(std::span<const Trade> trades, std::optional<Side> taker);
  void make(Maker& maker);
  void trade_on_value();
  void trade_on_trend();
  void crowd();
  void fund();
  void look();  // updates mid_

  double uniform() { return static_cast<double>(rng_() >> 5) / 134'217'728.0; }
  double normal();
  int between(int low, int high) {
    return low + static_cast<int>(uniform() * static_cast<double>(high - low + 1));
  }

  std::mt19937 rng_;
  OrderBook book_;
  std::array<Account, kTraders> accounts_;
  Maker makers_[2];
  std::deque<Aging> crowd_orders_;
  std::vector<Print> prints_;
  double value_ = 10'000;
  double mid_ = 10'000;
  double slow_ = 10'000;  // what the trend follower compares the price with
  OrderId next_ = 1;
  OrderId fund_order_ = 0;
  Quantity fund_left_ = 0;
  Price fund_price_ = 0;
  std::uint64_t step_ = 0;
  std::uint64_t requests_ = 0;
  std::uint64_t trades_ = 0;
  int halt_left_ = 0;
};

}  // namespace orderbook
