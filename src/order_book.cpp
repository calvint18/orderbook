#include "orderbook/order_book.hpp"

#include <algorithm>

namespace orderbook {
namespace {

// Can a taker on `side` with this limit trade against a resting price?
bool crosses(Side side, Price limit, Price resting) {
  return side == Side::Buy ? resting <= limit : resting >= limit;
}

}  // namespace

Result OrderBook::add(OrderId id, Side side, OrderType type, Price price, Quantity quantity) {
  if (quantity == 0) return {.status = Status::InvalidQuantity, .trades = {}};
  if (index_.find(id) != kNone) return {.status = Status::DuplicateId, .trades = {}};
  return execute(id, side, type, price, quantity);
}

Result OrderBook::execute(OrderId id, Side side, OrderType type, Price price,
                          Quantity quantity) {
  Result result;
  if (type == OrderType::PostOnly && would_cross(side, price)) {
    result.status = Status::WouldCross;
    return result;
  }
  if (type == OrderType::FOK) {
    const bool fillable = side == Side::Buy ? can_fill(asks_, side, price, quantity)
                                            : can_fill(bids_, side, price, quantity);
    if (!fillable) {
      result.status = Status::Unfillable;
      return result;
    }
  }

  Quantity remaining = quantity;
  const bool any_price = type == OrderType::Market;
  if (side == Side::Buy) {
    match(asks_, id, side, any_price, price, remaining, result.trades);
  } else {
    match(bids_, id, side, any_price, price, remaining, result.trades);
  }
  result.filled = quantity - remaining;

  if (remaining > 0 && (type == OrderType::Limit || type == OrderType::PostOnly)) {
    rest(id, side, price, remaining, type == OrderType::PostOnly);
    result.resting = remaining;
  }
  return result;
}

Status OrderBook::cancel(OrderId id) {
  const Slot slot = index_.find(id);
  if (slot == kNone) return Status::UnknownOrder;
  remove(slot);
  return Status::Accepted;
}

Result OrderBook::modify(OrderId id, Price price, Quantity quantity) {
  if (quantity == 0) return {.status = Status::InvalidQuantity, .trades = {}};
  const Slot slot = index_.find(id);
  if (slot == kNone) return {.status = Status::UnknownOrder, .trades = {}};

  Order& order = pool_[slot];
  if (price == order.price && quantity <= order.quantity) {
    order.level->quantity -= order.quantity - quantity;
    order.quantity = quantity;
    return {.resting = quantity, .trades = {}};
  }
  const Side side = order.side;
  const bool post_only = order.post_only;
  if (post_only && would_cross(side, price)) {
    return {.status = Status::WouldCross, .trades = {}};
  }
  remove(slot);
  return execute(id, side, post_only ? OrderType::PostOnly : OrderType::Limit, price, quantity);
}

bool OrderBook::would_cross(Side side, Price price) const {
  const auto opposite = side == Side::Buy ? best_ask() : best_bid();
  return opposite && crosses(side, price, *opposite);
}

std::optional<Price> OrderBook::best_bid() const {
  if (bids_.empty()) return std::nullopt;
  return bids_.begin()->first;
}

std::optional<Price> OrderBook::best_ask() const {
  if (asks_.empty()) return std::nullopt;
  return asks_.begin()->first;
}

std::optional<OrderInfo> OrderBook::find(OrderId id) const {
  const Slot slot = index_.find(id);
  if (slot == kNone) return std::nullopt;
  const Order& order = pool_[slot];
  return OrderInfo{order.side, order.price, order.quantity};
}

void OrderBook::reserve(std::size_t orders) {
  pool_.reserve(orders);
  free_.reserve(orders);
  index_.reserve(orders);
}

std::vector<LevelInfo> OrderBook::depth(Side side, std::size_t max_levels) const {
  std::vector<LevelInfo> out;
  const auto collect = [&](const auto& levels) {
    for (const auto& [price, level] : levels) {
      if (out.size() == max_levels) break;
      out.push_back({price, level.quantity, level.orders});
    }
  };
  if (side == Side::Buy) {
    collect(bids_);
  } else {
    collect(asks_);
  }
  return out;
}

template <class Levels>
void OrderBook::match(Levels& levels, OrderId taker, Side side, bool any_price, Price limit,
                      Quantity& remaining, std::vector<Trade>& trades) {
  while (remaining > 0 && !levels.empty()) {
    const auto best = levels.begin();
    const Price price = best->first;
    Level& level = best->second;
    if (!any_price && !crosses(side, limit, price)) break;

    while (remaining > 0 && level.head != kNone) {
      const Slot slot = level.head;
      Order& maker = pool_[slot];
      const Quantity traded = std::min(remaining, maker.quantity);
      trades.push_back({maker.id, taker, price, traded});
      remaining -= traded;
      maker.quantity -= traded;
      level.quantity -= traded;
      if (maker.quantity == 0) unlink(slot);
    }
    if (level.head == kNone) levels.erase(best);
  }
}

template <class Levels>
bool OrderBook::can_fill(const Levels& levels, Side side, Price limit, Quantity quantity) {
  TotalQuantity available = 0;
  for (const auto& [price, level] : levels) {
    if (!crosses(side, limit, price)) break;
    available += level.quantity;
    if (available >= quantity) return true;
  }
  return false;
}

void OrderBook::rest(OrderId id, Side side, Price price, Quantity quantity, bool post_only) {
  Level& level = side == Side::Buy ? bids_[price] : asks_[price];
  const Order order{id, price, &level, quantity, level.tail, kNone, side, post_only};
  Slot slot;
  if (free_.empty()) {
    slot = static_cast<Slot>(pool_.size());
    pool_.push_back(order);
  } else {
    slot = free_.back();
    free_.pop_back();
    pool_[slot] = order;
  }
  if (level.tail == kNone) {
    level.head = slot;
  } else {
    pool_[level.tail].next = slot;
  }
  level.tail = slot;
  level.quantity += quantity;
  ++level.orders;
  index_.insert(id, slot);
}

void OrderBook::unlink(Slot slot) {
  const Order& order = pool_[slot];
  Level& level = *order.level;
  (order.prev == kNone ? level.head : pool_[order.prev].next) = order.next;
  (order.next == kNone ? level.tail : pool_[order.next].prev) = order.prev;
  level.quantity -= order.quantity;
  --level.orders;
  index_.erase(order.id);
  free_.push_back(slot);
}

void OrderBook::erase_level(Side side, Price price) {
  if (side == Side::Buy) {
    bids_.erase(price);
  } else {
    asks_.erase(price);
  }
}

void OrderBook::remove(Slot slot) {
  const Order order = pool_[slot];
  unlink(slot);
  if (order.level->head == kNone) erase_level(order.side, order.price);
}

}  // namespace orderbook
