#include "orderbook/order_book.hpp"

#include <algorithm>
#include <stdexcept>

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

bool is_stop(const NewOrder& order) {
  return order.type == OrderType::Stop || order.type == OrderType::StopLimit;
}

// The order that a stop turns into when it triggers.
NewOrder activated(NewOrder order) {
  order.type = order.type == OrderType::Stop ? OrderType::Market : OrderType::Limit;
  return order;
}

bool valid_display(Quantity display, Quantity quantity) {
  return display == 0 || quantity / display <= kMaxIcebergSlices;
}

bool may_rest(OrderType type) {
  return type == OrderType::Limit || type == OrderType::PostOnly || type == OrderType::StopLimit;
}

Result reject(Status status) {
  Result result;
  result.status = status;
  return result;
}

}  // namespace

bool OrderBook::exists(OrderId id) const {
  return index_.find(id) != kNone || (!stop_index_.empty() && stop_index_.contains(id));
}

bool OrderBook::stop_reached(const NewOrder& order) const {
  if (!last_trade_) return false;
  return order.side == Side::Buy ? *last_trade_ >= order.stop_price
                                 : *last_trade_ <= order.stop_price;
}

Result OrderBook::add(const NewOrder& order) {
  if (order.quantity == 0) return reject(Status::InvalidQuantity);
  if (exists(order.id)) return reject(Status::DuplicateId);
  if (!valid_display(order.display, order.quantity) ||
      (order.display != 0 && !may_rest(order.type))) {
    return reject(Status::InvalidDisplay);
  }
  if (!is_stop(order)) return submit(order);
  if (stop_reached(order)) return submit(activated(order));

  wait(order);
  Result result;
  result.waiting = true;
  return result;
}

void OrderBook::wait(const NewOrder& order) {
  const StopKey key{order.stop_price, next_sequence_++};
  (order.side == Side::Buy ? buy_stops_ : sell_stops_).emplace(key, order);
  stop_index_.emplace(order.id, std::pair{order.side, key});
}

Status OrderBook::restore(const NewOrder& order) {
  if (order.quantity == 0) return Status::InvalidQuantity;
  if (exists(order.id)) return Status::DuplicateId;
  if (!valid_display(order.display, order.quantity)) return Status::InvalidDisplay;
  rest(order, order.quantity);

  const Slot slot = index_.find(order.id);
  Slot next = slot;
  while (pool_[next].prev != kNone && pool_[pool_[next].prev].id > order.id) {
    next = pool_[next].prev;
  }
  if (next != slot) {
    detach(slot);
    insert_before(slot, next);
  }
  return Status::Accepted;
}

// Moves every stop reached by trades_[first_trade..] to running_. The whole
// range counts, not just the last price: one order can trade through a stop
// and end up beyond it.
void OrderBook::collect_stops(std::size_t first_trade) {
  if (first_trade == trades_.size()) return;
  last_trade_ = trades_.back().price;
  if (stop_index_.empty()) return;

  Price low = trades_[first_trade].price;
  Price high = low;
  for (std::size_t i = first_trade; i < trades_.size(); ++i) {
    low = std::min(low, trades_[i].price);
    high = std::max(high, trades_[i].price);
  }
  const auto take = [&](Stops& stops, auto reached) {
    while (!stops.empty() && reached(stops.begin()->first.price)) {
      running_.push_back(activated(stops.begin()->second));
      stop_index_.erase(running_.back().id);
      stops.erase(stops.begin());
    }
  };
  take(buy_stops_, [&](Price stop) { return stop <= high; });
  take(sell_stops_, [&](Price stop) { return stop >= low; });
}

Result OrderBook::submit(const NewOrder& order) {
  trades_.clear();
  cancelled_.clear();
  triggered_.clear();
  running_.clear();

  Result result = execute(order);
  if (!result.ok()) return result;
  const std::size_t own_trades = trades_.size();
  collect_stops(0);
  for (std::size_t i = 0; i < running_.size(); ++i) {
    const NewOrder stop = running_[i];  // a copy: running_ may grow below
    const std::size_t first_trade = trades_.size();
    triggered_.push_back({stop.id, stop.trader});
    execute(stop);
    collect_stops(first_trade);
  }

  if (result.resting > 0 && !triggered_.empty()) {  // a stop may have hit this order
    for (std::size_t i = own_trades; i < trades_.size(); ++i) {
      if (trades_[i].maker == order.id) result.filled += trades_[i].quantity;
    }
    const auto left = find(order.id);
    result.resting = left ? left->quantity : 0;
  }
  result.trades = trades_;
  result.cancelled = cancelled_;
  result.triggered = triggered_;
  return result;
}

Result OrderBook::execute(const NewOrder& order) {
  if (order.type == OrderType::PostOnly && would_cross(order.side, order.price)) {
    return reject(Status::WouldCross);
  }
  if (order.type == OrderType::FOK && !can_fill(order)) return reject(Status::Unfillable);

  Result result;
  const Quantity remaining = match(order, result.self_trade);
  result.filled = order.quantity - remaining;

  if (remaining > 0 && may_rest(order.type) && !result.self_trade) {
    rest(order, remaining);
    result.resting = remaining;
  }
  return result;
}

Status OrderBook::cancel(OrderId id) {
  const Slot slot = index_.find(id);
  if (slot != kNone) {
    remove(slot);
    return Status::Accepted;
  }
  const auto stop = stop_index_.find(id);
  if (stop == stop_index_.end()) return Status::UnknownOrder;
  const auto [side, key] = stop->second;
  (side == Side::Buy ? buy_stops_ : sell_stops_).erase(key);
  stop_index_.erase(stop);
  return Status::Accepted;
}

Result OrderBook::modify(OrderId id, Price price, Quantity quantity) {
  if (quantity == 0) return reject(Status::InvalidQuantity);
  const Slot slot = index_.find(id);
  if (slot == kNone) {
    return reject(stop_index_.contains(id) ? Status::NotModifiable : Status::UnknownOrder);
  }

  Order& order = pool_[slot];
  const Quantity open = order.quantity + order.hidden;
  if (price == order.price && quantity <= open) {  // take from the hidden part first
    const Quantity from_hidden = std::min(open - quantity, order.hidden);
    const Quantity from_displayed = open - quantity - from_hidden;
    order.hidden -= from_hidden;
    order.quantity -= from_displayed;
    levels_[order.level].hidden -= from_hidden;
    levels_[order.level].quantity -= from_displayed;
    Result result;
    result.resting = quantity;
    return result;
  }
  if (!valid_display(order.display, quantity)) return reject(Status::InvalidDisplay);
  if (order.post_only && would_cross(order.side, price)) return reject(Status::WouldCross);

  NewOrder replacement;
  replacement.id = id;
  replacement.side = order.side;
  replacement.type = order.post_only ? OrderType::PostOnly : OrderType::Limit;
  replacement.price = price;
  replacement.quantity = quantity;
  replacement.trader = order.trader;
  replacement.self_trade = order.self_trade;
  replacement.display = order.display;
  remove(slot);
  return submit(replacement);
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
  return OrderInfo{order.side, order.price, order.quantity + order.hidden};
}

std::optional<TraderId> OrderBook::owner(OrderId id) const {
  const Slot slot = index_.find(id);
  if (slot != kNone) return pool_[slot].trader;
  const auto stop = stop_index_.find(id);
  if (stop == stop_index_.end()) return std::nullopt;
  const auto& [side, key] = stop->second;
  return (side == Side::Buy ? buy_stops_ : sell_stops_).at(key).trader;
}

std::vector<SavedOrder> OrderBook::resting_orders() const {
  std::vector<SavedOrder> out;
  out.reserve(index_.size());
  for (Side side : {Side::Buy, Side::Sell}) {
    const Ladder& refs = ladder(side);
    for (auto ref = refs.rbegin(); ref != refs.rend(); ++ref) {
      for (Slot slot = levels_[ref->level].head; slot != kNone; slot = pool_[slot].next) {
        const Order& order = pool_[slot];
        SavedOrder saved;
        saved.order.id = order.id;
        saved.order.side = order.side;
        saved.order.type = order.post_only ? OrderType::PostOnly : OrderType::Limit;
        saved.order.price = order.price;
        saved.order.quantity = order.quantity + order.hidden;
        saved.order.trader = order.trader;
        saved.order.self_trade = order.self_trade;
        saved.order.display = order.display;
        saved.displayed = order.quantity;
        out.push_back(saved);
      }
    }
  }
  return out;
}

std::vector<NewOrder> OrderBook::waiting_orders() const {
  std::map<std::uint64_t, const NewOrder*> by_age;
  for (const Stops* stops : {&buy_stops_, &sell_stops_}) {
    for (const auto& [key, order] : *stops) by_age.emplace(key.sequence, &order);
  }
  std::vector<NewOrder> out;
  out.reserve(by_age.size());
  for (const auto& [sequence, order] : by_age) out.push_back(*order);
  return out;
}

OrderBook OrderBook::load(std::span<const SavedOrder> resting, std::span<const NewOrder> waiting,
                          std::optional<Price> last_trade) {
  OrderBook book;
  book.last_trade_ = last_trade;
  for (const auto& [order, displayed] : resting) {
    const Quantity most = order.display == 0 ? order.quantity : order.display;
    const bool valid = displayed > 0 && displayed <= order.quantity && displayed <= most &&
                       (order.display != 0 || displayed == order.quantity) &&
                       (order.type == OrderType::Limit || order.type == OrderType::PostOnly);
    if (!valid || book.exists(order.id)) throw std::invalid_argument("bad resting order");
    book.rest(order, order.quantity);
    // rest() shows a full slice; part of this one had already traded.
    Order& entry = book.pool_[book.index_.find(order.id)];
    const Quantity traded = entry.quantity - displayed;
    entry.quantity -= traded;
    entry.hidden += traded;
    book.levels_[entry.level].quantity -= traded;
    book.levels_[entry.level].hidden += traded;
  }
  for (const NewOrder& order : waiting) {
    if (!is_stop(order) || order.quantity == 0 || book.exists(order.id)) {
      throw std::invalid_argument("bad waiting order");
    }
    book.wait(order);
  }
  return book;
}

std::optional<OrderId> OrderBook::front(Side side) const {
  const Ladder& refs = ladder(side);
  if (refs.empty()) return std::nullopt;
  return pool_[levels_[refs.back().level].head].id;
}

void OrderBook::reserve(std::size_t orders) {
  pool_.reserve(orders);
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
        cancelled_.push_back({maker.id, maker.trader});
        unlink(slot);
        continue;
      }
      const Quantity traded = std::min(remaining, maker.quantity);
      trades_.push_back({maker.id, order.id, price, traded, maker.trader, order.trader});
      remaining -= traded;
      maker.quantity -= traded;
      level.quantity -= traded;
      if (maker.quantity > 0) continue;
      if (maker.hidden == 0) {
        unlink(slot);
      } else {  // show the next slice, at the back of the queue
        detach(slot);
        maker.quantity = std::min(maker.display, maker.hidden);
        maker.hidden -= maker.quantity;
        insert_before(slot, kNone);
      }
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
      available += level.quantity + level.hidden;
    } else {  // the trader's own orders do not count, so look at each one
      TotalQuantity hidden = 0;  // only reachable after everything displayed
      for (Slot slot = level.head; slot != kNone; slot = pool_[slot].next) {
        if (!is_self_trade(order, pool_[slot].trader)) {
          available += pool_[slot].quantity;
          hidden += pool_[slot].hidden;
        } else if (order.self_trade == SelfTrade::CancelIncoming) {
          return available >= order.quantity;
        }
      }
      available += hidden;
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
  const Quantity shown = order.display == 0 ? quantity : std::min(order.display, quantity);
  const Order entry{order.id,     order.price,   shown,     quantity - shown,
                    order.display, it->level,     kNone,     kNone,
                    order.trader, order.side, order.type == OrderType::PostOnly,
                    order.self_trade};
  Slot slot;
  if (free_.head == kNone) {
    slot = static_cast<Slot>(pool_.size());
    pool_.push_back(entry);
  } else {
    slot = free_.head;
    free_.head = pool_[slot].next;
    pool_[slot] = entry;
  }
  insert_before(slot, kNone);
  index_.insert(order.id, slot);
}

void OrderBook::insert_before(Slot slot, Slot next) {
  Order& order = pool_[slot];
  Level& level = levels_[order.level];
  order.prev = next == kNone ? level.tail : pool_[next].prev;
  order.next = next;
  (order.prev == kNone ? level.head : pool_[order.prev].next) = slot;
  (next == kNone ? level.tail : pool_[next].prev) = slot;
  level.quantity += order.quantity;
  level.hidden += order.hidden;
  ++level.orders;
}

void OrderBook::detach(Slot slot) {
  const Order& order = pool_[slot];
  Level& level = levels_[order.level];
  (order.prev == kNone ? level.head : pool_[order.prev].next) = order.next;
  (order.next == kNone ? level.tail : pool_[order.next].prev) = order.prev;
  level.quantity -= order.quantity;
  level.hidden -= order.hidden;
  --level.orders;
}

void OrderBook::unlink(Slot slot) {
  detach(slot);
  index_.erase(pool_[slot].id);
  pool_[slot].next = std::exchange(free_.head, slot);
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
