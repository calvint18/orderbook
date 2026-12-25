#pragma once

#include <cstdint>
#include <deque>
#include <optional>

#include "orderbook/itch.hpp"

namespace orderbook {

// Replays a real day for a simple market maker in one stock: it keeps one order
// at the best bid and one at the best ask, and moves them when the best price
// moves. Its orders exist only here, so they do not affect the real market.
//
// What matters is when such an order would have filled. It joins the queue
// behind everything already at its price, moves up as those orders trade or
// leave, and fills when an order that queued after it trades, or when the
// market trades through its price. If a trade empties the queue ahead and
// nothing is behind it, whether more would have traded is unknown, and it is
// not counted. With `first_in_queue` it instead fills on any trade at its
// price, which is a common shortcut and too optimistic.
class QuoteBacktest {
 public:
  struct Settings {
    Quantity size = 100;                // of each order
    std::int64_t max_position = 500;    // stop buying or selling beyond this
    std::uint64_t latency = 100'000;    // ns from seeing a price to being in the queue
    std::uint64_t horizon = 1'000'000'000;  // ns after a fill to look at the price again
    bool first_in_queue = false;
  };

  // Money is in ITCH units of 1/10000 dollar, and doubled so that a midpoint
  // is exact. Prices do not include fees or rebates.
  struct Stats {
    std::uint64_t fills = 0;
    std::uint64_t shares = 0;
    std::int64_t edge = 0;     // gained against the midpoint just before each fill
    std::int64_t drift = 0;    // ... and what the midpoint did in the time after it
    std::int64_t profit = 0;   // after closing the last position at the market
    std::int64_t closed = 0;   // shares closed that way
    std::int64_t largest_position = 0;
  };

  explicit QuoteBacktest(const Settings& settings) : settings_(settings) {}

  // `book` is the real book before `event`, which must be for this stock.
  void before(const ItchEvent& event, const OrderBook& book);
  // ... and after it.
  void after(const ItchEvent& event, const OrderBook& book);
  // Whether to have an order on this side from now on, for a strategy with an
  // opinion about the price. Call it before after(). Both sides start allowed.
  void allow(Side side, bool allowed) { line(side).allowed = allowed; }
  // Closes the position at the given prices, if there is one.
  void finish();

  const Stats& stats() const { return stats_; }
  std::int64_t position() const { return position_; }
  // Shares ahead of the order on this side; nothing if there is no order.
  std::optional<std::uint64_t> ahead(Side side) const;

 private:
  struct Quote {
    Price price;
    Quantity left;
    std::uint64_t ahead;
    OrderId joined;  // orders numbered up to this one were there first
  };
  struct Change {  // sent but not in effect yet
    std::uint64_t at;
    std::optional<Price> price;
  };
  struct Line {
    std::optional<Quote> quote;
    std::optional<Change> change;
    bool allowed = true;
  };
  struct Fill {
    std::uint64_t time;
    std::int64_t signed_shares;
    std::int64_t mid;
  };

  Line& line(Side side) { return lines_[static_cast<int>(side)]; }
  void apply_changes(std::uint64_t time, const OrderBook& book);
  void trade(Side side, Quantity shares);
  void settle_drift(std::uint64_t time);

  Settings settings_;
  Line lines_[2];
  std::deque<Fill> recent_;
  OrderId highest_ = 0;
  std::uint64_t now_ = 0;
  Price bid_ = 0;  // latest prices with a proper spread
  Price ask_ = 0;
  std::int64_t position_ = 0;
  std::int64_t cash_ = 0;  // doubled
  Stats stats_;
};

}  // namespace orderbook
