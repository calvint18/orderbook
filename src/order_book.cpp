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
  trades_.clear();
  Result result;
  if (type == OrderType::PostOnly && would_cross(side, price)) {
    result.status = Status::WouldCross;
    return result;
  }
  if (type == OrderType::FOK && !can_fill(side, price, quantity)) {
    result.status = Status::Unfillable;
    return result;
  }

  Quantity remaining = quantity;
  match(id, side, type == OrderType::Market, price, remaining);
  result.filled = quantity - remaining;
  result.trades = trades_;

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
    levels_[order.level].quantity -= order.quantity - quantity;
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
  const Ladder& resting = ladder(opposite(side));
  return !resting.empty() && crosses(side, price, resting.back().price);
}

std::optional<Price> OrderBook::best_bid() const {
  if (bids_.empty()) return std::nullopt;
  return bids_.back().price;
}

std::optional<Price> OrderBook::best_ask() const {
  if (asks_.empty()) return std::nullopt;
  return asks_.back().price;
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
  const Ladder& refs = ladder(side);
  std::vector<LevelInfo> out;
  out.reserve(std::min(max_levels, refs.size()));
  for (auto it = refs.rbegin(); it != refs.rend() && out.size() < max_levels; ++it) {
    const Level& level = levels_[it->level];
    out.push_back({it->price, level.quantity, level.orders});
  }
  return out;
}

void OrderBook::match(OrderId taker, Side side, bool any_price, Price limit,
                      Quantity& remaining) {
  Ladder& resting = ladder(opposite(side));
  while (remaining > 0 && !resting.empty()) {
    const auto [price, level_slot] = resting.back();
    if (!any_price && !crosses(side, limit, price)) break;
    Level& level = levels_[level_slot];

    while (remaining > 0 && level.head != kNone) {
      const Slot slot = level.head;
      Order& maker = pool_[slot];
      const Quantity traded = std::min(remaining, maker.quantity);
      trades_.push_back({maker.id, taker, price, traded});
      remaining -= traded;
      maker.quantity -= traded;
      level.quantity -= traded;
      if (maker.quantity == 0) unlink(slot);
    }
    if (level.head == kNone) {
      free_levels_.push_back(level_slot);
      resting.pop_back();
    }
  }
}

bool OrderBook::can_fill(Side side, Price limit, Quantity quantity) const {
  const Ladder& resting = ladder(opposite(side));
  TotalQuantity available = 0;
  for (auto it = resting.rbegin(); it != resting.rend(); ++it) {
    if (!crosses(side, limit, it->price)) break;
    available += levels_[it->level].quantity;
    if (available >= quantity) return true;
  }
  return false;
}

// First level that is at least as good as `price`: its own level, or where
// that level belongs.
OrderBook::Ladder::iterator OrderBook::locate(Ladder& levels, Side side, Price price) {
  return std::partition_point(levels.begin(), levels.end(), [&](const LevelRef& ref) {
    return side == Side::Buy ? ref.price < price : ref.price > price;
  });
}

void OrderBook::rest(OrderId id, Side side, Price price, Quantity quantity, bool post_only) {
  Ladder& refs = ladder(side);
  auto it = locate(refs, side, price);
  if (it == refs.end() || it->price != price) {
    Slot fresh;
    if (free_levels_.empty()) {
      fresh = static_cast<Slot>(levels_.size());
      levels_.emplace_back();
    } else {
      fresh = free_levels_.back();
      free_levels_.pop_back();
      levels_[fresh] = {};
    }
    it = refs.insert(it, {price, fresh});
  }
  Level& level = levels_[it->level];
  const Order order{id, price, quantity, it->level, level.tail, kNone, side, post_only};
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
  Level& level = levels_[order.level];
  (order.prev == kNone ? level.head : pool_[order.prev].next) = order.next;
  (order.next == kNone ? level.tail : pool_[order.next].prev) = order.prev;
  level.quantity -= order.quantity;
  --level.orders;
  index_.erase(order.id);
  free_.push_back(slot);
}

void OrderBook::remove(Slot slot) {
  const Order order = pool_[slot];
  unlink(slot);
  if (levels_[order.level].head == kNone) {
    Ladder& refs = ladder(order.side);
    refs.erase(locate(refs, order.side, order.price));
    free_levels_.push_back(order.level);
  }
}

}  // namespace orderbook
