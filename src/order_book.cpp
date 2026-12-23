#include "orderbook/order_book.hpp"

#include <algorithm>

namespace orderbook {
namespace {

// Can a taker on `side` with this limit trade against a resting price?
bool crosses(Side side, Price limit, Price resting) {
  return side == Side::Buy ? resting <= limit : resting >= limit;
}

bool crosses(const NewOrder& taker, Price resting) {
  return taker.type == OrderType::Market || crosses(taker.side, taker.price, resting);
}

bool is_self_trade(const NewOrder& taker, TraderId maker) {
  return taker.trader != 0 && taker.trader == maker;
}

Result reject(Status status) {
  Result result;
  result.status = status;
  return result;
}

}  // namespace

Result OrderBook::add(const NewOrder& order) {
  if (order.quantity == 0) return reject(Status::InvalidQuantity);
  if (index_.find(order.id) != kNone) return reject(Status::DuplicateId);
  return execute(order);
}

Result OrderBook::execute(const NewOrder& order) {
  trades_.clear();
  cancelled_.clear();
  if (order.type == OrderType::PostOnly && would_cross(order.side, order.price)) {
    return reject(Status::WouldCross);
  }
  if (order.type == OrderType::FOK && !can_fill(order)) return reject(Status::Unfillable);

  Result result;
  const Quantity remaining = match(order, result.self_trade);
  result.filled = order.quantity - remaining;
  result.trades = trades_;
  result.cancelled = cancelled_;

  const bool may_rest = order.type == OrderType::Limit || order.type == OrderType::PostOnly;
  if (remaining > 0 && may_rest && !result.self_trade) {
    rest(order, remaining);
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
  if (quantity == 0) return reject(Status::InvalidQuantity);
  const Slot slot = index_.find(id);
  if (slot == kNone) return reject(Status::UnknownOrder);

  Order& order = pool_[slot];
  if (price == order.price && quantity <= order.quantity) {
    levels_[order.level].quantity -= order.quantity - quantity;
    order.quantity = quantity;
    Result result;
    result.resting = quantity;
    return result;
  }
  if (order.post_only && would_cross(order.side, price)) return reject(Status::WouldCross);

  NewOrder replacement;
  replacement.id = id;
  replacement.side = order.side;
  replacement.type = order.post_only ? OrderType::PostOnly : OrderType::Limit;
  replacement.price = price;
  replacement.quantity = quantity;
  replacement.trader = order.trader;
  replacement.self_trade = order.self_trade;
  remove(slot);
  return execute(replacement);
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

Quantity OrderBook::match(const NewOrder& order, bool& stopped) {
  Ladder& resting = ladder(opposite(order.side));
  Quantity remaining = order.quantity;
  while (remaining > 0 && !stopped && !resting.empty()) {
    const auto [price, level_slot] = resting.back();
    if (!crosses(order, price)) break;
    Level& level = levels_[level_slot];

    while (remaining > 0 && level.head != kNone) {
      const Slot slot = level.head;
      Order& maker = pool_[slot];
      if (is_self_trade(order, maker.trader)) {
        if (order.self_trade == SelfTrade::CancelIncoming) {
          stopped = true;
          break;
        }
        cancelled_.push_back(maker.id);
        unlink(slot);
        continue;
      }
      const Quantity traded = std::min(remaining, maker.quantity);
      trades_.push_back({maker.id, order.id, price, traded});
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
  return remaining;
}

bool OrderBook::can_fill(const NewOrder& order) const {
  const Ladder& resting = ladder(opposite(order.side));
  TotalQuantity available = 0;
  for (auto it = resting.rbegin(); it != resting.rend(); ++it) {
    if (!crosses(order, it->price)) break;
    const Level& level = levels_[it->level];
    if (order.trader == 0) {
      available += level.quantity;
    } else {  // the trader's own orders do not count, so look at each one
      for (Slot slot = level.head; slot != kNone; slot = pool_[slot].next) {
        if (!is_self_trade(order, pool_[slot].trader)) {
          available += pool_[slot].quantity;
        } else if (order.self_trade == SelfTrade::CancelIncoming) {
          return available >= order.quantity;
        }
      }
    }
    if (available >= order.quantity) return true;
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

void OrderBook::rest(const NewOrder& order, Quantity quantity) {
  Ladder& refs = ladder(order.side);
  auto it = locate(refs, order.side, order.price);
  if (it == refs.end() || it->price != order.price) {
    Slot fresh;
    if (free_levels_.empty()) {
      fresh = static_cast<Slot>(levels_.size());
      levels_.emplace_back();
    } else {
      fresh = free_levels_.back();
      free_levels_.pop_back();
      levels_[fresh] = {};
    }
    it = refs.insert(it, {order.price, fresh});
  }
  Level& level = levels_[it->level];
  const Order entry{order.id,   order.price, quantity,
                    it->level,  level.tail,  kNone,
                    order.trader, order.side, order.type == OrderType::PostOnly,
                    order.self_trade};
  Slot slot;
  if (free_.empty()) {
    slot = static_cast<Slot>(pool_.size());
    pool_.push_back(entry);
  } else {
    slot = free_.back();
    free_.pop_back();
    pool_[slot] = entry;
  }
  if (level.tail == kNone) {
    level.head = slot;
  } else {
    pool_[level.tail].next = slot;
  }
  level.tail = slot;
  level.quantity += quantity;
  ++level.orders;
  index_.insert(order.id, slot);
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
