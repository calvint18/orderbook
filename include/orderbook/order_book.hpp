#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "orderbook/id_map.hpp"
#include "orderbook/ladder.hpp"
#include "orderbook/pool.hpp"

namespace orderbook {

using OrderId = std::uint64_t;
using Price = std::int64_t;  // integer ticks, never floating point
using Quantity = std::uint32_t;
using TraderId = std::uint32_t;
using TotalQuantity = std::uint64_t;  // sums of Quantity

enum class Side : std::uint8_t { Buy, Sell };

constexpr Side opposite(Side side) { return side == Side::Buy ? Side::Sell : Side::Buy; }

enum class OrderType : std::uint8_t {
  Limit,     // match, then rest the remainder
  Market,    // match at any price, cancel the remainder
  IOC,       // match up to the limit, cancel the remainder
  FOK,       // fill completely at once, or do nothing
  PostOnly,  // rest only; rejected if it would match
  Stop,      // becomes Market once a trade reaches the stop price
  StopLimit, // becomes Limit once a trade reaches the stop price
};

// What to do when an order meets a resting order from the same trader.
enum class SelfTrade : std::uint8_t {
  CancelResting,   // cancel the older order and keep matching
  CancelIncoming,  // stop matching and cancel the rest of the new order
};

enum class Status : std::uint8_t {
  Accepted,
  InvalidQuantity,
  DuplicateId,
  UnknownOrder,
  WouldCross,    // PostOnly that would have matched
  Unfillable,    // FOK without enough liquidity
  InvalidDisplay, // too small, or on an order type that never rests
  NotModifiable, // waiting stop orders can only be cancelled
  NotInAuction,  // PostOnly and FOK have no meaning while an auction collects orders
  AuctionOpen,
  NoAuction,
};

// An iceberg may be at most this many times its display size, which bounds the
// number of trades that one order can cause.
inline constexpr Quantity kMaxIcebergSlices = 1000;

struct NewOrder {
  OrderId id = 0;
  Side side = Side::Buy;
  OrderType type = OrderType::Limit;
  Price price = 0;  // ignored for Market and Stop
  Quantity quantity = 0;
  TraderId trader = 0;  // 0 means anonymous: never treated as a self-trade
  SelfTrade self_trade = SelfTrade::CancelResting;
  Price stop_price = 0;  // Stop and StopLimit: buys trigger at or above, sells at or below
  Quantity display = 0;  // iceberg: show at most this much at a time; 0 shows everything
};

struct Trade {
  OrderId maker;
  OrderId taker;
  Price price;  // always the resting (maker) order's price
  Quantity quantity;
  TraderId maker_trader = 0;
  TraderId taker_trader = 0;
  bool operator==(const Trade&) const = default;
};

struct OrderRef {
  OrderId id;
  TraderId trader;
  bool operator==(const OrderRef&) const = default;
};

struct Result {
  Status status = Status::Accepted;
  bool waiting = false;  // a stop order that has not triggered yet
  Quantity filled = 0;
  Quantity resting = 0;  // quantity left on the book
  // Includes trades by any stop orders this call set off. Points into the
  // book: valid until its next add or modify, so copy the
  // trades to keep them longer.
  std::span<const Trade> trades;
  // Stop orders set off by this call, in the order they ran; same lifetime.
  std::span<const OrderRef> triggered;
  // Resting orders removed by self-trade prevention; same lifetime.
  std::span<const OrderRef> cancelled;
  // True if self-trade prevention cancelled the rest of this order.
  bool self_trade = false;
  bool ok() const { return status == Status::Accepted; }
};

// Where an auction would trade: at `price`, `volume` shares, with this many more
// shares willing to buy than to sell (negative if there are more to sell).
struct AuctionPrice {
  Price price;
  TotalQuantity volume;
  std::int64_t imbalance;
  bool operator==(const AuctionPrice&) const = default;
};

struct AuctionResult {
  std::optional<AuctionPrice> price;  // none if nothing traded
  // Trades at that price, with the buy order as `maker` and the sell order as
  // `taker`, followed by those of stops it set off. `cancelled` lists unfilled
  // market and IOC orders, and any that those stops' self-trades removed.
  Result result;
};

struct LevelInfo {
  Price price;
  TotalQuantity quantity;  // displayed only
  std::size_t orders;
  bool operator==(const LevelInfo&) const = default;
};

struct OrderInfo {
  Side side;
  Price price;
  Quantity quantity;  // displayed plus hidden
  bool operator==(const OrderInfo&) const = default;
};

// A resting order as saved in a snapshot. `order.quantity` is what is left.
struct SavedOrder {
  NewOrder order;
  Quantity displayed = 0;
};

// Single-instrument limit order book with price-time priority.
// Not thread-safe: use one book per thread, or serialize access.
class OrderBook {
 public:
  // An id may be reused once its order has left the book.
  Result add(const NewOrder& order);
  Result add(OrderId id, Side side, OrderType type, Price price, Quantity quantity) {
    NewOrder order;
    order.id = id;
    order.side = side;
    order.type = type;
    order.price = price;
    order.quantity = quantity;
    return add(order);
  }

  // Rests an order without matching it, to rebuild a book from a feed that
  // reports the matches itself. This can leave the book crossed. Orders at a
  // price queue by id, not arrival: Nasdaq numbers orders by priority, and an
  // order can appear in the feed after others that it ranks ahead of.
  Status restore(const NewOrder& order);

  Status cancel(OrderId id);

  // Sets a resting order's price and open quantity. Reducing quantity at the
  // same price keeps time priority. Any other change sends the order to the
  // back of its queue, and a new price may match immediately. A post-only
  // order stays post-only: if the change would match, it is left as it was.
  Result modify(OrderId id, Price price, Quantity quantity);

  // An auction collects orders without matching them, then trades as much as it
  // can at a single price. Meanwhile limit orders rest even if they cross, and
  // market and IOC orders wait too, but only for the auction. Market orders come
  // first and the rest follow in price-time priority. Self-trades are allowed.
  Status open_auction();
  bool in_auction() const { return auction_; }

  // The price that trades the most shares. Among those, the one that leaves the
  // smallest imbalance, and then the one closest to `reference`, which is the
  // last trade by default. Without either it is the lowest such price.
  std::optional<AuctionPrice> auction_price(std::optional<Price> reference = {}) const;

  // Trades at that price and returns to continuous matching.
  AuctionResult close_auction(std::optional<Price> reference = {});

  std::optional<Price> best_bid() const;
  std::optional<Price> best_ask() const;
  std::optional<OrderInfo> find(OrderId id) const;  // resting orders only
  std::optional<TraderId> owner(OrderId id) const;  // resting or waiting
  std::optional<OrderId> front(Side side) const;  // next order to trade on this side
  std::optional<Price> last_trade() const { return last_trade_; }
  std::size_t waiting_stops() const { return stop_index_.size(); }
  // Allocates room for this many resting orders up front.
  void reserve(std::size_t orders);

  std::size_t size() const { return index_.size(); }

  // Everything needed to rebuild this book with load(): resting orders, best
  // price first and in queue order, and waiting stops, oldest first.
  std::vector<SavedOrder> resting_orders() const;
  std::vector<NewOrder> waiting_orders() const;
  // Throws std::invalid_argument if the orders cannot form a book.
  static OrderBook load(std::span<const SavedOrder> resting, std::span<const NewOrder> waiting,
                        std::optional<Price> last_trade, bool in_auction = false);

  // Aggregated levels, best price first.
  std::vector<LevelInfo> depth(Side side, std::size_t max_levels = SIZE_MAX) const;

 private:
  using Slot = IdMap::Value;
  static constexpr Slot kNone = IdMap::kNone;

  // Levels and orders live in pools and refer to each other by index, which
  // keeps them compact and makes a book safe to copy.
  struct Level {
    TotalQuantity quantity = 0;  // displayed
    TotalQuantity hidden = 0;
    std::size_t orders = 0;
    Slot head = kNone;
    Slot tail = kNone;
  };

  // Orders at a level form a FIFO.
  struct Order {
    OrderId id;
    Price price;
    Quantity quantity;
    Quantity hidden;
    Quantity display;
    Slot level;
    Slot prev;
    Slot next;
    TraderId trader;
    Side side;
    bool post_only;
    bool auction_only;
    SelfTrade self_trade;
  };

  // Head of a list. A moved-from book has an empty pool, so its list must be
  // empty as well.
  struct FreeList {
    Slot head = kNone;
    FreeList() = default;
    FreeList(const FreeList&) = default;
    FreeList& operator=(const FreeList&) = default;
    FreeList(FreeList&& other) noexcept : head(std::exchange(other.head, kNone)) {}
    FreeList& operator=(FreeList&& other) noexcept {
      head = std::exchange(other.head, kNone);
      return *this;
    }
  };

  Ladder& ladder(Side side) { return side == Side::Buy ? bids_ : asks_; }
  const Ladder& ladder(Side side) const { return side == Side::Buy ? bids_ : asks_; }

  // Waiting stops, nearest trigger first and then oldest first.
  struct StopKey {
    Price price;
    std::uint64_t sequence;
  };
  struct StopOrder {
    Side side;
    bool operator()(const StopKey& a, const StopKey& b) const {
      if (a.price != b.price) return (side == Side::Buy) == (a.price < b.price);
      return a.sequence < b.sequence;
    }
  };
  using Stops = std::map<StopKey, NewOrder, StopOrder>;

  // Where a resting order is, or kNone.
  Slot slot_of(OrderId id) const {
    return index_.find(id, [&](Slot slot) { return pool_[slot].id == id; });
  }
  bool exists(OrderId id) const;
  bool stop_reached(const NewOrder& order) const;
  void wait(const NewOrder& order);
  void collect_stops(std::size_t first_trade);
  void clear_results();
  void run_stops();  // those in running_, and any that they set off
  // Trades the first order of a level, which may leave the level empty.
  void fill(Slot slot, Quantity traded);
  Result submit(const NewOrder& order);   // execute, then run any stops set off
  Result execute(const NewOrder& order);  // this order alone
  // Returns the unfilled quantity; sets `stopped` if self-trade prevention
  // cancelled it.
  Quantity match(const NewOrder& order, bool& stopped);
  bool can_fill(const NewOrder& order) const;
  bool would_cross(Side side, Price price) const;
  static OrderType type_of(const Order& order);
  void rest(const NewOrder& order, Quantity quantity);
  // Joins the queue of its level ahead of `next`, or at the back for kNone.
  void insert_before(Slot slot, Slot next);
  void detach(Slot slot);     // leaves that queue, which may become empty
  void unlink(Slot slot);     // detaches and frees the order
  void remove(Slot slot);

  Ladder bids_{true};  // the values are indexes into levels_
  Ladder asks_{false};
  std::vector<Level> levels_;
  std::vector<Slot> free_levels_;
  Pool<Order> pool_;
  FreeList free_;  // unused pool_ slots, linked through Order::next
  IdMap index_;
  // From the latest call; reused to avoid allocating.
  std::vector<Trade> trades_;
  std::vector<OrderRef> cancelled_;
  std::vector<OrderRef> triggered_;
  std::vector<NewOrder> running_;

  Stops buy_stops_{StopOrder{Side::Buy}};
  Stops sell_stops_{StopOrder{Side::Sell}};
  std::unordered_map<OrderId, std::pair<Side, StopKey>> stop_index_;
  std::uint64_t next_sequence_ = 0;
  std::optional<Price> last_trade_;
  bool auction_ = false;
};

}  // namespace orderbook
