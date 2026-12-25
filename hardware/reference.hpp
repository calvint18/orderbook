#pragma once

// What the hardware should do, for its tests, and the messages to do it with.
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "orderbook/fast_itch.hpp"
#include "orderbook/itch.hpp"

namespace hardware {

using namespace orderbook;

constexpr std::uint64_t kMinute = 60'000'000'000;
constexpr std::uint64_t kFrom = 571 * kMinute, kTo = 959 * kMinute;
constexpr std::uint32_t kThreshold = 180, kShares = 100, kMaxPosition = 1'000;
constexpr std::uint64_t kPause = 50'000'000;
constexpr std::uint32_t kWindow = 4096 * 100;

struct Quote {
  std::uint32_t bid = 0, ask = 0;  // cents above the base
  std::uint64_t bid_shares = 0, ask_shares = 0;
};
struct Order {
  bool sell;
  std::uint32_t level;
  bool operator==(const Order&) const = default;
};

// What the hardware should do, written in the simplest way.
class Reference {
 public:
  explicit Reference(std::uint32_t base) : base_(base) {}

  Quote message(const unsigned char* m) {
    using namespace fast_itch;
    const OrderId order = id(m);
    switch (m[0]) {
      case 'A':
      case 'F': add(order, m[19] == 'S', load<std::uint32_t>(m + 32), load<std::uint32_t>(m + 20)); break;
      case 'D': remove(order, UINT32_MAX); break;
      case 'U': {
        const bool sell = orders_.at(order).sell;
        remove(order, UINT32_MAX);
        add(load<std::uint64_t>(m + 19), sell, load<std::uint32_t>(m + 31), load<std::uint32_t>(m + 27));
        break;
      }
      default: remove(order, load<std::uint32_t>(m + 19));
    }
    Quote q;
    const auto& [bids, asks] = levels_;
    if (!bids.empty()) q.bid = bids.rbegin()->first, q.bid_shares = bids.rbegin()->second;
    if (!asks.empty()) q.ask = asks.begin()->first, q.ask_shares = asks.begin()->second;
    return q;
  }

  std::optional<Order> decide(const Quote& q, std::uint64_t time) {
    if (!q.bid_shares || !q.ask_shares || q.ask != q.bid + 1) return {};
    if (time < quiet_until_ || time < kFrom || time >= kTo) return {};
    const bool sell = q.bid_shares < q.ask_shares;
    const auto gap = sell ? q.ask_shares - q.bid_shares : q.bid_shares - q.ask_shares;
    if (gap * 256 <= kThreshold * (q.bid_shares + q.ask_shares)) return {};
    if (sell ? position - open[1] - kShares < -std::int64_t{kMaxPosition}
             : position + open[0] + kShares > std::int64_t{kMaxPosition}) return {};
    quiet_until_ = time + kPause;
    open[sell] += kShares;
    return Order{sell, sell ? q.bid : q.ask};
  }

  std::int64_t position = 0, open[2] = {};
  std::size_t most_orders() const { return most_; }

 private:
  struct Resting { bool sell; std::uint32_t price; std::uint32_t shares; };
  void add(OrderId order, bool sell, std::uint32_t price, std::uint32_t shares) {
    orders_[order] = {sell, price, shares};
    most_ = std::max(most_, orders_.size());
    if (price >= base_ && price - base_ < kWindow) levels_[sell][(price - base_) / 100] += shares;
  }
  void remove(OrderId order, std::uint32_t shares) {
    Resting& o = orders_.at(order);
    shares = std::min(shares, o.shares);
    if (o.price >= base_ && o.price - base_ < kWindow) {
      const auto level = levels_[o.sell].find((o.price - base_) / 100);
      if ((level->second -= shares) == 0) levels_[o.sell].erase(level);
    }
    if ((o.shares -= shares) == 0) orders_.erase(order);
  }
  std::uint32_t base_;
  std::unordered_map<OrderId, Resting> orders_;
  std::array<std::map<std::uint32_t, std::uint64_t>, 2> levels_;
  std::uint64_t quiet_until_ = 0;
  std::size_t most_ = 0;
};

using Message = std::vector<unsigned char>;

inline std::vector<unsigned char> packet(const std::deque<Message>& messages, std::uint64_t sequence) {
  std::vector<unsigned char> bytes(20, 'S');
  for (int i = 0; i < 8; ++i) bytes[10 + i] = static_cast<unsigned char>(sequence >> (56 - 8 * i));
  bytes[18] = static_cast<unsigned char>(messages.size() >> 8);
  bytes[19] = static_cast<unsigned char>(messages.size());
  for (const Message& m : messages) {
    bytes.push_back(static_cast<unsigned char>(m.size() >> 8));
    bytes.push_back(static_cast<unsigned char>(m.size()));
    bytes.insert(bytes.end(), m.begin(), m.end());
  }
  return bytes;
}

// The messages of a day, with the stock and the prices that the hardware follows.
struct Day {
  std::vector<unsigned char> bytes;  // of all messages: a real day has 60 million
  std::vector<std::size_t> starts{0};
  std::size_t size() const { return starts.size() - 1; }
  Message message(std::size_t i) const {
    const auto at = [&](std::size_t k) { return bytes.begin() + static_cast<std::ptrdiff_t>(starts[k]); };
    return {at(i), at(i + 1)};
  }
  std::uint16_t locate = 0;
  std::uint32_t base = 0;
};

inline Day load_day(const char* file, const std::string& symbol) {
  Day day;
  std::uint32_t price = 0;
  std::ifstream in(file, std::ios::binary);
  read_itch(in, [&](std::span<const unsigned char> m) {
    if (m[0] == 'R') {
      const auto event = decode_itch(m);
      if (event && event->symbol == symbol) day.locate = event->locate;
    }
    // The first trade gives the window of prices to follow.
    if (!price && m[0] == 'P' && fast_itch::locate(m.data()) == day.locate) {
      price = fast_itch::load<std::uint32_t>(m.data() + 32);
    }
    day.bytes.insert(day.bytes.end(), m.begin(), m.end());
    day.starts.push_back(day.bytes.size());
  });
  if (!day.locate || !price) {
    std::puts("the symbol is not in the file");
    std::exit(1);
  }
  price = price / 10'000 * 10'000;
  day.base = price > kWindow / 2 ? price - kWindow / 2 : 0;
  return day;
}

}  // namespace hardware
