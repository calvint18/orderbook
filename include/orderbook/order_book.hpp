#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "orderbook/id_map.hpp"

namespace orderbook {

using OrderId = std::uint64_t;
using Price = std::int64_t;  // integer ticks, never floating point
using Quantity = std::uint32_t;
using TotalQuantity = std::uint64_t;  // sums of Quantity

enum class Side : std::uint8_t { Buy, Sell };

constexpr Side opposite(Side side) { return side == Side::Buy ? Side::Sell : Side::Buy; }

enum class OrderType : std::uint8_t {
  Limit,     // match, then rest the remainder
  Market,    // match at any price, cancel the remainder
  IOC,       // match up to the limit, cancel the remainder
  FOK,       // fill completely at once, or do nothing
  PostOnly,  // rest only; rejected if it would match
};

enum class Status : std::uint8_t {
  Accepted,
  InvalidQuantity,
  DuplicateId,
  UnknownOrder,
  WouldCross,    // PostOnly that would have matched
  Unfillable,    // FOK without enough liquidity
};

struct Trade {
  OrderId maker;
  OrderId taker;
  Price price;  // always the resting (maker) order's price
  Quantity quantity;
  bool operator==(const Trade&) const = default;
};

struct Result {
  Status status = Status::Accepted;
  Quantity filled = 0;
  Quantity resting = 0;  // quantity left on the book
  // Points into the book: valid until its next add or modify, so copy the
  // trades to keep them longer.
  std::span<const Trade> trades;
  bool ok() const { return status == Status::Accepted; }
};

struct LevelInfo {
  Price price;
  TotalQuantity quantity;
  std::size_t orders;
  bool operator==(const LevelInfo&) const = default;
};

struct OrderInfo {
  Side side;
  Price price;
  Quantity quantity;
  bool operator==(const OrderInfo&) const = default;
};

// Single-instrument limit order book with price-time priority.
// Not thread-safe: use one book per thread, or serialize access.
class OrderBook {
 public:
  // `price` is ignored for Market orders. An id may be reused once its order
  // has left the book.
  Result add(OrderId id, Side side, OrderType type, Price price, Quantity quantity);

  Status cancel(OrderId id);

  // Sets a resting order's price and open quantity. Reducing quantity at the
  // same price keeps time priority. Any other change sends the order to the
  // back of its queue, and a new price may match immediately. A post-only
  // order stays post-only: if the change would match, it is left as it was.
  Result modify(OrderId id, Price price, Quantity quantity);

  std::optional<Price> best_bid() const;
  std::optional<Price> best_ask() const;
  std::optional<OrderInfo> find(OrderId id) const;
  // Allocates room for this many resting orders up front.
  void reserve(std::size_t orders);

  std::size_t size() const { return index_.size(); }

  // Aggregated levels, best price first.
  std::vector<LevelInfo> depth(Side side, std::size_t max_levels = SIZE_MAX) const;

 private:
  using Slot = IdMap::Value;
  static constexpr Slot kNone = IdMap::kNone;

  // Levels and orders live in pools and refer to each other by index, which
  // keeps them compact and makes a book safe to copy.
  struct Level {
    TotalQuantity quantity = 0;
    std::size_t orders = 0;
    Slot head = kNone;
    Slot tail = kNone;
  };

  // Orders at a level form a FIFO.
  struct Order {
    OrderId id;
    Price price;
    Quantity quantity;
    Slot level;
    Slot prev;
    Slot next;
    Side side;
    bool post_only;
  };

  struct LevelRef {
    Price price;
    Slot level;
  };
  // Sorted from worst to best price. Most activity is near the best price, so
  // inserting and erasing there moves little or nothing.
  using Ladder = std::vector<LevelRef>;

  Ladder& ladder(Side side) { return side == Side::Buy ? bids_ : asks_; }
  const Ladder& ladder(Side side) const { return side == Side::Buy ? bids_ : asks_; }
  static Ladder::iterator locate(Ladder& levels, Side side, Price price);

  Result execute(OrderId id, Side side, OrderType type, Price price, Quantity quantity);
  void match(OrderId taker, Side side, bool any_price, Price limit, Quantity& remaining);
  bool can_fill(Side side, Price limit, Quantity quantity) const;
  bool would_cross(Side side, Price price) const;
  void rest(OrderId id, Side side, Price price, Quantity quantity, bool post_only);
  void unlink(Slot slot);  // removes from its level only; the level may be left empty
  void remove(Slot slot);

  Ladder bids_;
  Ladder asks_;
  std::vector<Level> levels_;
  std::vector<Slot> free_levels_;
  std::vector<Order> pool_;
  std::vector<Slot> free_;
  IdMap index_;
  std::vector<Trade> trades_;  // from the latest call; reused to avoid allocating
};

}  // namespace orderbook
