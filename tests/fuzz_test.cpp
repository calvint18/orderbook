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
 public:
  Result add(OrderId id, Side side, OrderType type, Price price, Quantity quantity) {
    Result r;
    trades_.clear();
    if (quantity == 0) r.status = Status::InvalidQuantity;
    else if (find(id)) r.status = Status::DuplicateId;
    if (!r.ok()) return r;

    TotalQuantity available = 0;
    for (const Entry& e : orders_) {
      if (eligible(e, side, type, price)) available += e.quantity;
    }
    if (type == OrderType::PostOnly && available > 0) r.status = Status::WouldCross;
    if (type == OrderType::FOK && available < quantity) r.status = Status::Unfillable;
    if (!r.ok()) return r;

    Quantity left = quantity;
    while (left > 0) {
      // orders_ is in arrival order, so a strict comparison gives time priority.
      auto best = orders_.end();
      for (auto it = orders_.begin(); it != orders_.end(); ++it) {
        if (!eligible(*it, side, type, price)) continue;
        if (best == orders_.end() ||
            (side == Side::Buy ? it->price < best->price : it->price > best->price)) {
          best = it;
        }
      }
      if (best == orders_.end()) break;
      const Quantity n = std::min(left, best->quantity);
      trades_.push_back({best->id, id, best->price, n});
      left -= n;
      best->quantity -= n;
      if (best->quantity == 0) orders_.erase(best);
    }
    r.filled = quantity - left;
    r.trades = trades_;
    if (left > 0 && (type == OrderType::Limit || type == OrderType::PostOnly)) {
      orders_.push_back({id, side, price, left, type == OrderType::PostOnly});
      r.resting = left;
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
    const Entry old = *e;
    const auto type = old.post_only ? OrderType::PostOnly : OrderType::Limit;
    const std::vector<Entry> before = orders_;
    cancel(id);
    r = add(id, old.side, type, price, quantity);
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

  struct Entry {
    OrderId id;
    Side side;
    Price price;
    Quantity quantity;
    bool post_only;
  };
  const std::vector<Entry>& orders() const { return orders_; }

 private:
  static bool eligible(const Entry& e, Side taker, OrderType type, Price limit) {
    if (e.side == taker) return false;
    if (type == OrderType::Market) return true;
    return taker == Side::Buy ? e.price <= limit : e.price >= limit;
  }
  Entry* find(OrderId id) {
    for (Entry& e : orders_) {
      if (e.id == id) return &e;
    }
    return nullptr;
  }
  std::vector<Entry> orders_;
  std::vector<Trade> trades_;
};

void check_same(const Result& a, const Result& b) {
  CHECK(a.status == b.status);
  CHECK(a.filled == b.filled);
  CHECK(a.resting == b.resting);
  CHECK(std::ranges::equal(a.trades, b.trades));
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
        const Side side = pick(0, 1) ? Side::Buy : Side::Sell;
        const int roll = pick(0, 9);
        const auto type = roll < 6 ? OrderType::Limit : static_cast<OrderType>(roll - 5);
        const Result r = book.add(id, side, type, price, quantity);
        check_same(r, model.add(id, side, type, price, quantity));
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
