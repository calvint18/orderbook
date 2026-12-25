#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <limits>
#include <vector>

#include "orderbook/fast_itch.hpp"

namespace orderbook {

// Replays a real day for a strategy that can have an order at each of the best
// few prices of both sides. Like QuoteBacktest, it gives each order its real
// place in the queue. The difference is that an order stays where it is when the
// best price moves, and so keeps its place for when the price comes back.
//
// For each message: arrive(), then apply it to the book, then happened(), then
// quote().
class QueueBacktest {
 public:
  struct Settings {
    std::int64_t size = 100;      // of each order
    std::int64_t position = 500;  // even if all open orders on a side were filled
    std::uint64_t latency = 10'000;  // ns from seeing a price to the order's arrival
    int levels = 3;
  };
  struct Order {
    Side side;
    Price price;
    std::int64_t left;
    std::int64_t ahead = 0;  // shares
    OrderId joined = 0;      // orders numbered up to this one were there first
    std::uint64_t arrives;
    std::uint64_t leaves = kNever;
    bool live = false;
  };
  struct Fill {
    Side side;
    Price price;
    std::int64_t shares;
  };
  static constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();

  explicit QueueBacktest(const Settings& settings, Price tick = 100)
      : settings_(settings), tick_(tick) {}

  // Orders and cancels that reach the exchange before `time`, when the next
  // message changes the book.
  void arrive(std::uint64_t time, const FeedBook& book) {
    for (std::size_t i = 0; i < orders_.size();) {
      Order& o = orders_[i];
      if (!o.live && o.arrives <= time) {
        // Post-only: rejected if it would trade at once.
        const auto other = book.best(o.side == Side::Buy ? Side::Sell : Side::Buy);
        if (other.shares && (o.side == Side::Buy ? o.price >= other.price : o.price <= other.price)) {
          remove(i);
          continue;
        }
        o.live = true;
        o.ahead = static_cast<std::int64_t>(book.shares_at(o.side, o.price));
        o.joined = highest_;
      }
      if (o.leaves <= time) {
        remove(i);
        continue;
      }
      ++i;
    }
  }

  // Works out which orders the message filled, and calls filled(order, fill).
  template <class Filled>
  void happened(const unsigned char* m, const fast_itch::Update& update, Filled&& filled) {
    const OrderId id = fast_itch::id(m);
    if (update.removed.known) {
      const auto& gone = update.removed;
      const std::int64_t shares = -gone.shares;
      for (std::size_t i = 0; i < orders_.size();) {
        Order& o = orders_[i];
        if (!o.live || o.side != gone.side) {
          ++i;
          continue;
        }
        const bool same = gone.price == o.price;
        const bool in_front = same && id <= o.joined;
        std::int64_t fill = 0;
        if (m[0] == 'E') {
          const bool through = o.side == Side::Buy ? gone.price < o.price : gone.price > o.price;
          if (through) fill = o.left;
          else if (same && !in_front) fill = std::min(shares, o.left);
        }
        if (in_front) o.ahead = std::max<std::int64_t>(o.ahead - shares, 0);
        if (fill == 0) {
          ++i;
          continue;
        }
        const std::int64_t sign = o.side == Side::Buy ? 1 : -1;
        position_ += sign * fill;
        cash_ -= sign * fill * o.price;
        shares_ += fill;
        o.left -= fill;
        filled(static_cast<const Order&>(o), Fill{o.side, o.price, fill});
        if (o.left == 0) remove(i);
        else ++i;
      }
    }
    if (update.added.known) {
      const OrderId added = m[0] == 'U' ? fast_itch::load<std::uint64_t>(m + 19) : id;
      // Some orders appear after others that they rank ahead of.
      for (Order& o : orders_) {
        if (o.live && o.side == update.added.side && o.price == update.added.price && added <= o.joined) {
          o.ahead += update.added.shares;
        }
      }
      highest_ = std::max(highest_, added);
    }
  }

  // Sends orders and cancels. want(side, price, ahead, behind, resting) says
  // whether an order with that place in the queue is worth having.
  template <class Want>
  void quote(std::uint64_t time, const FeedBook& book, Price bid, Price ask, Want&& want) {
    for (const Side side : {Side::Buy, Side::Sell}) {
      const std::int64_t sign = side == Side::Buy ? 1 : -1;
      const Price best = side == Side::Buy ? bid : ask;
      std::int64_t room = settings_.position - sign * position_;
      // An order counts until it is really gone.
      for (const Order& o : orders_) {
        if (o.side == side && o.leaves != kNever) room -= o.left;
      }
      for (int level = 0; level < settings_.levels; ++level) {
        const Price price = best - sign * level * tick_;
        if (price <= 0) break;
        Order* mine = nullptr;
        for (Order& o : orders_) {
          if (o.side == side && o.price == price) mine = &o;
        }
        if (mine && mine->leaves != kNever) continue;  // being cancelled
        const auto there = static_cast<std::int64_t>(book.shares_at(side, price));
        const std::int64_t ahead = mine && mine->live ? std::min(mine->ahead, there) : there;
        const std::int64_t size = mine ? mine->left : settings_.size;
        const bool wanted = room >= size && want(side, price, ahead, there - ahead, mine != nullptr);
        if (wanted) room -= size;
        if (wanted && !mine) {
          orders_.push_back({side, price, settings_.size, 0, 0, time + settings_.latency, kNever, false});
        } else if (!wanted && mine) {
          mine->leaves = std::max(time + settings_.latency, mine->arrives);
        }
      }
      // Orders that the price has left behind, or left alone in front of the others.
      for (Order& o : orders_) {
        const Price away = sign * (best - o.price);
        if (o.side == side && o.leaves == kNever && (away < 0 || away >= settings_.levels * tick_)) {
          o.leaves = std::max(time + settings_.latency, o.arrives);
        }
      }
    }
  }

  // Takes all orders away and closes the position at the market.
  void finish(Price bid, Price ask) {
    orders_.clear();
    cash_ += position_ * (position_ > 0 ? bid : ask);
    closed_ += std::abs(position_);
    position_ = 0;
  }

  const std::vector<Order>& orders() const { return orders_; }
  std::int64_t position() const { return position_; }
  std::int64_t cash() const { return cash_; }      // in 1/10000 dollar, before fees
  std::int64_t shares() const { return shares_; }  // traded by orders in the book
  std::int64_t closed() const { return closed_; }  // traded by finish()

 private:
  void remove(std::size_t i) {
    orders_[i] = orders_.back();
    orders_.pop_back();
  }
  Settings settings_;
  Price tick_;
  std::vector<Order> orders_;
  OrderId highest_ = 0;
  std::int64_t position_ = 0, cash_ = 0, shares_ = 0, closed_ = 0;
};

}  // namespace orderbook
