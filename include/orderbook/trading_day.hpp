#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "orderbook/market_stats.hpp"
#include "orderbook/order_book.hpp"
#include "orderbook/same_math.hpp"

namespace orderbook {

// One simulated trading day in one stock, from the opening auction to the
// closing one, where up to eight competitors trade through a real OrderBook
// against market makers and a crowd. A step is a tenth of a second. Prices are
// in cents. The same seed and plans always give the same day.
//
// Nobody sets the price. News and slow changes move what the background traders
// think the stock is worth, every trade moves it too, and the price is whatever
// people then agree to trade at.
class TradingDay {
 public:
  static constexpr int kStepsPerSecond = 10;
  static constexpr int kSeconds = 23'400;
  static constexpr int kSteps = kSeconds * kStepsPerSecond;
  static constexpr std::size_t kAgents = 8;
  static constexpr double kStartingCash = 1'000'000;  // dollars
  static constexpr double kLeverage = 2;
  // Dollars a share, typical of US exchanges: taking pays, being taken from earns.
  static constexpr double kTakerFee = 0.0030;
  static constexpr double kMakerRebate = 0.0020;

  enum class Urgency { Passive, Normal, Aggressive };

  // What a competitor wants until it says otherwise. Fast code carries it out.
  struct Plan {
    std::int64_t target = 0;  // shares to hold, negative to be short
    Urgency urgency = Urgency::Normal;
    Price limit = 0;          // never buy above or sell below this; 0 for none
    int quote_spread = 0;     // also quote both sides this many cents from the middle; 0 for none
    Quantity quote_size = 0;
  };

  struct Account {
    std::int64_t position = 0;
    std::int64_t cash = 0;  // tenths of a cent, since the start of the day
    std::int64_t fees = 0;  // the same, already taken from cash
    std::uint64_t made = 0, taken = 0;  // shares
  };

  struct News {
    int step;
    std::string headline;
    double effect;  // on the value in the end, in basis points
    double first;   // share of it that is believed at first
    double minutes; // until most of the difference is gone
  };

  struct Bar {
    Price open = 0, high = 0, low = 0, close = 0;
    std::uint64_t volume = 0;
  };

  explicit TradingDay(std::uint32_t seed);

  // Takes effect `delay` steps from now, as deciding takes time.
  void set_plan(std::size_t agent, const Plan& plan, int delay = 0);

  void step(int count = 1);  // stops at the end of the day
  int now() const { return step_; }  // steps since the opening auction
  bool done() const { return closed_; }

  double mid() const { return mid_; }
  const Account& account(std::size_t agent) const { return accounts_[agent]; }
  double profit(std::size_t agent) const;  // dollars, with the position valued at mid()
  // Shares that this competitor may hold, long or short.
  std::int64_t most_shares(std::size_t agent) const;

  const std::vector<News>& news() const { return news_; }  // all of the day's
  const std::vector<Bar>& minutes() const { return bars_; }
  const OrderBook& book() const { return book_; }
  const MarketStats& stats() const { return stats_; }
  std::uint64_t requests() const { return requests_; }
  std::uint64_t trades() const { return trades_; }

  // Shares and money only change hands, so both must add up to nothing.
  bool balanced() const;

  // What everyone can see, and each competitor's own account.
  std::string json(bool with_queues = false) const;

 private:
  static constexpr TraderId kMakers = 9;  // 1 to 8 are the competitors
  static constexpr std::size_t kMakerCount = 4;
  static constexpr TraderId kFlow = 13;
  static constexpr TraderId kPatient = 14;
  static constexpr std::size_t kLevels = 3;

  struct Quote {
    OrderId id = 0;
    Price price = 0;
  };
  struct Maker {
    double spread;
    Quantity size;
    double skew;  // cents for each share held
    std::array<std::array<Quote, kLevels>, 2> quotes{};
  };
  // Someone buying or selling a large amount in many small orders.
  struct Parent {
    Side side;
    int left;
    double rate;  // chance to trade in each step
  };
  struct Expiring {
    int until;
    OrderId id;
  };
  struct Agent {
    Plan plan;
    std::optional<Plan> next;
    int next_at = 0;
    Quote work;
    Quantity work_size = 0;
    int waiting = 0;  // seconds since the working order last made progress
    std::int64_t seen = 0;
    std::array<Quote, 2> quotes{};
  };

  void make_news();
  Result send(TraderId trader, Side side, OrderType type, Price price, Quantity quantity);
  void drop(OrderId& id);
  void settle(std::span<const Trade> trades, std::optional<Side> taker);
  void think();  // updates what the background traders believe
  void make(std::size_t index);
  void flow();
  void patient();
  void act(std::size_t index);
  void look();
  void close();
  double activity() const;  // how busy this time of day is; 1 at midday

  double uniform() { return static_cast<double>(rng_() >> 5) / 134'217'728.0; }
  double normal();
  int between(int low, int high) {
    return low + static_cast<int>(uniform() * static_cast<double>(high - low + 1));
  }
  double tail(double power) { return same_math::exp(-same_math::log(1 - uniform()) / power); }

  std::mt19937 rng_;
  OrderBook book_;
  std::array<Account, 15> accounts_{};
  std::array<Maker, kMakerCount> makers_;
  std::array<Agent, kAgents> agents_{};
  std::vector<Parent> parents_;
  std::deque<Expiring> resting_;
  std::vector<News> news_;
  std::vector<Bar> bars_;
  MarketStats stats_;
  double value_ = 0;      // cents, without the news
  double believed_ = 0;   // with the news as understood so far
  double pressure_ = 0;   // cents that recent buying and selling added
  double heat_ = 0;       // logarithm of how volatile things are now
  double excitement_ = 0; // extra activity after news
  double mid_ = 0;
  OrderId next_ = 1;
  int step_ = 0;
  bool closed_ = false;
  std::uint64_t requests_ = 0, trades_ = 0;
  std::int64_t exchange_ = 0;  // fees collected
};

}  // namespace orderbook
