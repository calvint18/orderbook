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
  struct Entry : NewOrder {  // `quantity` counts down and includes hidden
    Quantity shown;
  };

 public:
  Result add(const NewOrder& order) {
    Result r;
    if (order.quantity == 0) r.status = Status::InvalidQuantity;
    else if (find(order.id) || find_stop(order.id) != stops_.end()) r.status = Status::DuplicateId;
    else if (order.display &&
             (order.quantity / order.display > kMaxIcebergSlices ||
              order.type == OrderType::Market || order.type == OrderType::IOC ||
              order.type == OrderType::FOK || order.type == OrderType::Stop)) {
      r.status = Status::InvalidDisplay;
    }
    if (!r.ok()) return r;
    if (order.type != OrderType::Stop && order.type != OrderType::StopLimit) return submit(order);
    if (last_ && reached(order, *last_)) return submit(activate(order));
    stops_.push_back(order);
    arrival_[order.id] = ++arrivals_;
    r.waiting = true;
    return r;
  }

  Result submit(const NewOrder& order) {
    trades_.clear();
    cancelled_.clear();
    triggered_.clear();
    Result r = execute(order);
    if (!r.ok()) return r;
    std::vector<NewOrder> queue;
    std::size_t seen = 0;
    trigger(queue, seen);
    for (std::size_t i = 0; i < queue.size(); ++i) {
      triggered_.push_back({queue[i].id, queue[i].trader});
      execute(NewOrder(queue[i]));
      trigger(queue, seen);
    }
    r.filled = 0;
    for (const Trade& t : trades_) {
      if (t.maker == order.id || t.taker == order.id) r.filled += t.quantity;
    }
    const Entry* left = find(order.id);
    r.resting = left ? left->quantity : 0;
    r.trades = trades_;
    r.cancelled = cancelled_;
    r.triggered = triggered_;
    return r;
  }

  Result execute(const NewOrder& order) {
    Result r;
    if (order.type == OrderType::PostOnly && best(order) != orders_.end()) {
      r.status = Status::WouldCross;
    } else if (order.type == OrderType::FOK) {  // try it out on a copy
      NaiveBook trial = *this;
      NewOrder ioc = order;
      ioc.type = OrderType::IOC;
      if (trial.execute(ioc).filled < order.quantity) r.status = Status::Unfillable;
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
        cancelled_.push_back({maker->id, maker->trader});
        orders_.erase(maker);
        continue;
      }
      const Quantity n = std::min(left, maker->shown);
      trades_.push_back({maker->id, order.id, maker->price, n, maker->trader, order.trader});
      left -= n;
      maker->quantity -= n;
      maker->shown -= n;
      if (maker->shown > 0) continue;
      const Entry refill = *maker;  // leaves, and rejoins as the newest order
      orders_.erase(maker);
      if (refill.quantity > 0) rest(refill, refill.quantity);
    }
    r.filled = order.quantity - left;
    if (left > 0 && !r.self_trade &&
        (order.type == OrderType::Limit || order.type == OrderType::PostOnly)) {
      rest(order, left);
      r.resting = left;
    }
    return r;
  }

  Status cancel(OrderId id) {
    const auto matches = [&](const NewOrder& e) { return e.id == id; };
    return std::erase_if(orders_, matches) + std::erase_if(stops_, matches)
               ? Status::Accepted
               : Status::UnknownOrder;
  }

  Result modify(OrderId id, Price price, Quantity quantity) {
    Result r;
    Entry* e = find(id);
    if (quantity == 0) r.status = Status::InvalidQuantity;
    else if (find_stop(id) != stops_.end()) r.status = Status::NotModifiable;
    else if (!e) r.status = Status::UnknownOrder;
    if (!r.ok()) return r;
    if (e->price == price && quantity <= e->quantity) {
      e->quantity = r.resting = quantity;
      e->shown = std::min(e->shown, quantity);
      return r;
    }
    if (e->display && quantity / e->display > kMaxIcebergSlices) {
      r.status = Status::InvalidDisplay;
      return r;
    }
    NewOrder replacement = *e;
    replacement.price = price;
    replacement.quantity = quantity;
    const std::vector<Entry> before = orders_;
    cancel(id);
    r = submit(replacement);
    if (!r.ok()) orders_ = before;
    return r;
  }

  std::vector<LevelInfo> depth(Side side) const {
    std::map<Price, LevelInfo> levels;
    for (const Entry& e : orders_) {
      if (e.side != side) continue;
      LevelInfo& level = levels.try_emplace(e.price, LevelInfo{e.price, 0, 0}).first->second;
      level.quantity += e.shown;
      ++level.orders;
    }
    std::vector<LevelInfo> out;
    for (const auto& [price, level] : levels) out.push_back(level);
    if (side == Side::Buy) std::reverse(out.begin(), out.end());
    return out;
  }

  const std::vector<Entry>& orders() const { return orders_; }
  std::size_t waiting_stops() const { return stops_.size(); }
  std::optional<Price> last_trade() const { return last_; }

 private:
  void rest(const NewOrder& order, Quantity quantity) {
    Entry entry{order, order.display ? std::min(order.display, quantity) : quantity};
    entry.quantity = quantity;
    orders_.push_back(entry);
  }
  static bool reached(const NewOrder& stop, Price trade) {
    return stop.side == Side::Buy ? trade >= stop.stop_price : trade <= stop.stop_price;
  }
  static NewOrder activate(NewOrder stop) {
    stop.type = stop.type == OrderType::Stop ? OrderType::Market : OrderType::Limit;
    return stop;
  }
  // Queues every stop reached by a trade since `seen`: buys from the lowest
  // stop price up, then sells from the highest down, oldest first on ties.
  void trigger(std::vector<NewOrder>& queue, std::size_t& seen) {
    std::vector<NewOrder> hit;
    for (; seen < trades_.size(); ++seen) {
      last_ = trades_[seen].price;
      std::erase_if(stops_, [&](const NewOrder& stop) {
        if (!reached(stop, *last_)) return false;
        hit.push_back(stop);
        return true;
      });
    }
    // Different trades can hit stops out of arrival order, so restore it first.
    std::ranges::sort(hit, {}, [&](const NewOrder& stop) { return arrival_.at(stop.id); });
    std::ranges::stable_sort(hit, [](const NewOrder& a, const NewOrder& b) {
      if (a.side != b.side) return a.side == Side::Buy;
      return a.side == Side::Buy ? a.stop_price < b.stop_price : a.stop_price > b.stop_price;
    });
    for (const NewOrder& stop : hit) queue.push_back(activate(stop));
  }
  std::vector<NewOrder>::iterator find_stop(OrderId id) {
    return std::ranges::find(stops_, id, &NewOrder::id);
  }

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
  std::vector<OrderRef> cancelled_;
  std::vector<OrderRef> triggered_;
  std::vector<NewOrder> stops_;  // in arrival order
  std::map<OrderId, int> arrival_;
  int arrivals_ = 0;
  std::optional<Price> last_;
};

void check_same(const Result& a, const Result& b) {
  CHECK(a.status == b.status);
  CHECK(a.filled == b.filled);
  CHECK(a.resting == b.resting);
  CHECK(std::ranges::equal(a.trades, b.trades));
  CHECK(std::ranges::equal(a.cancelled, b.cancelled));
  CHECK(std::ranges::equal(a.triggered, b.triggered));
  CHECK(a.self_trade == b.self_trade);
  CHECK(a.waiting == b.waiting);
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
  std::size_t triggered = 0;
  for (unsigned seed = first; seed < first + seeds; ++seed) {
    std::mt19937 rng(seed);
    const auto pick = [&](int lo, int hi) {
      return std::uniform_int_distribution<int>(lo, hi)(rng);
    };
    OrderBook book;
    NaiveBook model;
    for (int step = 0; step < kSteps; ++step) {
      if (step % 100 == 99) {  // a saved and reloaded book must carry on identically
        book = OrderBook::load(book.resting_orders(), book.waiting_orders(), book.last_trade());
      }
      // Small ranges, so that ids collide and prices cross often.
      const auto id = static_cast<OrderId>(pick(1, 150));
      const Price price = pick(-8, 8);
      const auto quantity = static_cast<Quantity>(pick(0, 30));
      const int action = pick(0, 9);
      if (action < 6) {
        NewOrder order;
        order.id = id;
        order.side = pick(0, 1) ? Side::Buy : Side::Sell;
        const int roll = pick(0, 11);
        order.type = roll < 6 ? OrderType::Limit : static_cast<OrderType>(roll - 5);
        order.stop_price = pick(-8, 8);
        order.display = pick(0, 2) ? 0 : static_cast<Quantity>(pick(1, 10));
        order.price = price;
        order.quantity = quantity;
        order.trader = static_cast<TraderId>(pick(0, 4));
        order.self_trade = pick(0, 1) ? SelfTrade::CancelResting : SelfTrade::CancelIncoming;
        const Result r = book.add(order);
        check_same(r, model.add(order));
        trades += r.trades.size();
        triggered += r.triggered.size();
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
      CHECK(book.waiting_stops() == model.waiting_stops());
      CHECK(book.last_trade() == model.last_trade());
      for (const auto& e : model.orders()) {
        CHECK((book.find(e.id) == OrderInfo{e.side, e.price, e.quantity}));
        CHECK(book.owner(e.id) == e.trader);
      }
      CHECK(!book.best_bid() || !book.best_ask() || *book.best_bid() < *book.best_ask());
    }
  }
  CHECK(seeds == 0 || (trades > 0 && triggered > 0));
  std::cout << seeds * static_cast<unsigned>(kSteps) << " random operations matched the model, "
            << trades << " trades, " << triggered << " stops triggered\n";
}
