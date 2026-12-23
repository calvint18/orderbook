// Runs random operations through OrderBook and a deliberately naive model (an
// unsorted list, scanned in full for every match) and requires identical
// results and identical book state after every step.
#include <algorithm>
#include <map>
#include <random>
#include <string>

#include "check.hpp"
#include "orderbook/order_book.hpp"

using namespace orderbook;

namespace {

class NaiveBook {
  using Entry = NewOrder;  // with `quantity` counting down

 public:
  Result add(const NewOrder& order) {
    Result r;
    trades_.clear();
    cancelled_.clear();
    if (order.quantity == 0) r.status = Status::InvalidQuantity;
    else if (find(order.id)) r.status = Status::DuplicateId;
    else if (order.type == OrderType::PostOnly && best(order) != orders_.end())
      r.status = Status::WouldCross;
    else if (order.type == OrderType::FOK) {  // try it out on a copy
      NaiveBook trial = *this;
      NewOrder ioc = order;
      ioc.type = OrderType::IOC;
      if (trial.add(ioc).filled < order.quantity) r.status = Status::Unfillable;
    }
    if (!r.ok()) return r;

    Quantity left = order.quantity;
    while (left > 0) {
      const auto maker = best(order);
      if (maker == orders_.end()) break;
      if (order.trader != 0 && order.trader == maker->trader) {
        if (order.self_trade == SelfTrade::CancelIncoming) {
          r.self_trade = true;
          break;
        }
        cancelled_.push_back(maker->id);
        orders_.erase(maker);
        continue;
      }
      const Quantity n = std::min(left, maker->quantity);
      trades_.push_back({maker->id, order.id, maker->price, n});
      left -= n;
      maker->quantity -= n;
      if (maker->quantity == 0) orders_.erase(maker);
    }
    r.filled = order.quantity - left;
    r.trades = trades_;
    r.cancelled = cancelled_;
    if (left > 0 && !r.self_trade &&
        (order.type == OrderType::Limit || order.type == OrderType::PostOnly)) {
      orders_.push_back(order);
      orders_.back().quantity = r.resting = left;
    }
    return r;
  }

  Status cancel(OrderId id) {
    return std::erase_if(orders_, [&](const Entry& e) { return e.id == id; })
               ? Status::Accepted
               : Status::UnknownOrder;
  }

  Result modify(OrderId id, Price price, Quantity quantity) {
    Result r;
    Entry* e = find(id);
    if (quantity == 0) r.status = Status::InvalidQuantity;
    else if (!e) r.status = Status::UnknownOrder;
    if (!r.ok()) return r;
    if (e->price == price && quantity <= e->quantity) {
      e->quantity = r.resting = quantity;
      return r;
    }
    NewOrder replacement = *e;
    replacement.price = price;
    replacement.quantity = quantity;
    const std::vector<Entry> before = orders_;
    cancel(id);
    r = add(replacement);
    if (!r.ok()) orders_ = before;
    return r;
  }

  std::vector<LevelInfo> depth(Side side) const {
    std::map<Price, LevelInfo> levels;
    for (const Entry& e : orders_) {
      if (e.side != side) continue;
      LevelInfo& level = levels.try_emplace(e.price, LevelInfo{e.price, 0, 0}).first->second;
      level.quantity += e.quantity;
      ++level.orders;
    }
    std::vector<LevelInfo> out;
    for (const auto& [price, level] : levels) out.push_back(level);
    if (side == Side::Buy) std::reverse(out.begin(), out.end());
    return out;
  }

  const std::vector<Entry>& orders() const { return orders_; }

 private:
  // The order that `taker` would meet first. orders_ is in arrival order, so
  // a strict price comparison gives time priority.
  std::vector<Entry>::iterator best(const NewOrder& taker) {
    const bool buy = taker.side == Side::Buy;
    auto found = orders_.end();
    for (auto it = orders_.begin(); it != orders_.end(); ++it) {
      if (it->side == taker.side) continue;
      if (taker.type != OrderType::Market &&
          (buy ? it->price > taker.price : it->price < taker.price)) {
        continue;
      }
      if (found == orders_.end() ||
          (buy ? it->price < found->price : it->price > found->price)) {
        found = it;
      }
    }
    return found;
  }
  Entry* find(OrderId id) {
    for (Entry& e : orders_) {
      if (e.id == id) return &e;
    }
    return nullptr;
  }
  std::vector<Entry> orders_;
  std::vector<Trade> trades_;
  std::vector<OrderId> cancelled_;
};

void check_same(const Result& a, const Result& b) {
  CHECK(a.status == b.status);
  CHECK(a.filled == b.filled);
  CHECK(a.resting == b.resting);
  CHECK(std::ranges::equal(a.trades, b.trades));
  CHECK(std::ranges::equal(a.cancelled, b.cancelled));
  CHECK(a.self_trade == b.self_trade);
}

}  // namespace

int main(int argc, char** argv) {
  const auto arg = [&](int i, unsigned fallback) {
    return argc > i ? static_cast<unsigned>(std::stoul(argv[i])) : fallback;
  };
  const unsigned seeds = arg(1, 100);
  const unsigned first = arg(2, 0);
  constexpr int kSteps = 3000;
  std::size_t trades = 0;
  for (unsigned seed = first; seed < first + seeds; ++seed) {
    std::mt19937 rng(seed);
    const auto pick = [&](int lo, int hi) {
      return std::uniform_int_distribution<int>(lo, hi)(rng);
    };
    OrderBook book;
    NaiveBook model;
    for (int step = 0; step < kSteps; ++step) {
      // Small ranges, so that ids collide and prices cross often.
      const auto id = static_cast<OrderId>(pick(1, 150));
      const Price price = pick(-8, 8);
      const auto quantity = static_cast<Quantity>(pick(0, 30));
      const int action = pick(0, 9);
      if (action < 6) {
        NewOrder order;
        order.id = id;
        order.side = pick(0, 1) ? Side::Buy : Side::Sell;
        const int roll = pick(0, 9);
        order.type = roll < 6 ? OrderType::Limit : static_cast<OrderType>(roll - 5);
        order.price = price;
        order.quantity = quantity;
        order.trader = static_cast<TraderId>(pick(0, 4));
        order.self_trade = pick(0, 1) ? SelfTrade::CancelResting : SelfTrade::CancelIncoming;
        const Result r = book.add(order);
        check_same(r, model.add(order));
        trades += r.trades.size();
      } else if (action < 8) {
        CHECK(book.cancel(id) == model.cancel(id));
      } else {
        const Result r = book.modify(id, price, quantity);
        check_same(r, model.modify(id, price, quantity));
        trades += r.trades.size();
      }

      CHECK(book.depth(Side::Buy) == model.depth(Side::Buy));
      CHECK(book.depth(Side::Sell) == model.depth(Side::Sell));
      CHECK(book.size() == model.orders().size());
      for (const auto& e : model.orders()) {
        CHECK((book.find(e.id) == OrderInfo{e.side, e.price, e.quantity}));
      }
      CHECK(!book.best_bid() || !book.best_ask() || *book.best_bid() < *book.best_ask());
    }
  }
  CHECK(seeds == 0 || trades > 0);
  std::cout << seeds * static_cast<unsigned>(kSteps) << " random operations matched the model, "
            << trades << " trades\n";
}
