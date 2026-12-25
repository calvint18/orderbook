// Runs real market data through the simulated hardware and compares it with a
// software model after every message:
//   hardware_test <day.itch> <symbol> [seed]
//
// 1. Correctness: packets of random sizes, with random gaps, and random reports
//    of what became of the orders. Every quote and every order must be equal.
// 2. Timing: every message arrives at its real time over a 10-gigabit link.
#include <algorithm>
#include <cstdio>
#include <deque>
#include <fstream>
#include <iostream>
#include <random>
#include <unordered_map>

#include "Vtick_to_trade.h"
#include "orderbook/fast_itch.hpp"
#include "orderbook/itch.hpp"

using namespace orderbook;

namespace {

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

struct Bench {
  Vtick_to_trade top;
  std::uint64_t cycle = 0;

  Bench(std::uint16_t locate, std::uint32_t base) {
    top.locate = locate;
    top.base = base;
    top.threshold = kThreshold;
    top.order_shares = kShares;
    top.max_position = kMaxPosition;
    top.pause = kPause;
    top.from = kFrom;
    top.to = kTo;
    top.kill = top.in_valid = top.report_valid = 0;
    top.reset = 1;
    tick();
    tick();
    top.reset = 0;
  }
  void tick() {
    top.clock = 0;
    top.eval();
    top.clock = 1;
    top.eval();
    ++cycle;
  }
};

using Message = std::vector<unsigned char>;

std::vector<unsigned char> packet(const std::deque<Message>& messages, std::uint64_t sequence) {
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

void fail(const char* what, std::uint64_t messages) {
  std::printf("FAILED: %s after %llu messages\n", what, static_cast<unsigned long long>(messages));
  std::exit(1);
}

// Puts bytes [at, at + 8) of a packet on the input.
void drive(Vtick_to_trade& top, const std::vector<unsigned char>& bytes, std::size_t at) {
  const std::size_t count = std::min<std::size_t>(8, bytes.size() - at);
  std::uint64_t word = 0;
  for (std::size_t i = 0; i < count; ++i) word |= std::uint64_t{bytes[at + i]} << (8 * i);
  top.in_valid = 1;
  top.in_first = at == 0;
  top.in_last = at + 8 >= bytes.size();
  top.in_count = static_cast<unsigned char>(count);
  top.in_data = word;
}

template <class Next>
void correctness(Next next, std::uint16_t locate, std::uint32_t base, unsigned seed) {
  Bench bench(locate, base);
  Reference reference(base);
  auto& top = bench.top;
  std::mt19937 random(seed);
  std::deque<Quote> quotes;
  std::deque<Order> orders, unreported;
  std::uint64_t messages = 0, checked = 0, sent = 0, sequence = 7;

  const auto tick = [&] {
    bench.tick();
    if (top.book_valid) {
      if (quotes.empty()) fail("a quote too many", messages);
      const Quote q = quotes.front();
      quotes.pop_front();
      if (top.bid_shares != q.bid_shares || top.ask_shares != q.ask_shares ||
          (q.bid_shares && top.bid != q.bid) || (q.ask_shares && top.ask != q.ask)) {
        std::printf("want %u x %llu / %u x %llu, got %u x %u / %u x %u\n", q.bid,
                    static_cast<unsigned long long>(q.bid_shares), q.ask,
                    static_cast<unsigned long long>(q.ask_shares), top.bid, top.bid_shares, top.ask,
                    top.ask_shares);
        fail("the quote is wrong", messages);
      }
      ++checked;
    }
    if (top.order_valid) {
      if (orders.empty() || !(orders.front() == Order{bool(top.order_side), top.order_level}) ||
          top.order_size != kShares) fail("the order is wrong", messages);
      unreported.push_back(orders.front());
      orders.pop_front();
      ++sent;
    }
    if (top.stopped) fail("the hardware stopped", messages);
  };

  Message m;
  for (bool more = true; more;) {
    std::deque<Message> batch;
    const std::size_t size = 1 + random() % (random() % 4 ? 4 : 30);
    while (batch.size() < size && (more = next(m))) {
      batch.push_back(m);
      ++messages;
      if (m.size() != fast_itch::itch_size(m[0]) || fast_itch::locate(m.data()) != locate) continue;
      quotes.push_back(reference.message(m.data()));
      const auto order = reference.decide(quotes.back(), fast_itch::time(m.data()));
      if (order) orders.push_back(*order);
    }
    const auto bytes = packet(batch, sequence);
    sequence += batch.size();
    for (std::size_t at = 0; at < bytes.size(); at += 8) {
      while (random() % 8 == 0) {  // a gap in the packet
        top.in_valid = 0;
        tick();
      }
      drive(top, bytes, at);
      tick();
    }
    top.in_valid = 0;
    // Let the queue empty: it holds 32 messages.
    for (int i = 0; i < 2'000 && !quotes.empty(); ++i) tick();
    for (int i = 0; i < 6; ++i) tick();  // an order follows its quote
    if (!quotes.empty() || !orders.empty()) fail("something is missing", messages);
    // Reports come late half of the time, so that the position limit is reached.
    if (!unreported.empty() && random() % (messages / 40'000 % 2 ? 3 : 3'000) == 0) {
      const Order o = unreported.front();
      unreported.pop_front();
      const std::uint32_t filled = random() % (kShares + 1);
      for (const bool fill : {true, false}) {
        const std::uint32_t shares = fill ? filled : kShares - filled;
        top.report_valid = 1;
        top.report_filled = fill;
        top.report_side = o.sell;
        top.report_shares = static_cast<std::uint16_t>(shares);
        tick();
        reference.open[o.sell] -= shares;
        if (fill) reference.position += o.sell ? -std::int64_t{shares} : std::int64_t{shares};
      }
      top.report_valid = 0;
      tick();
    }
  }
  std::printf("correct: %llu messages, %llu quotes and %llu orders equal, up to %zu open orders\n",
              static_cast<unsigned long long>(messages), static_cast<unsigned long long>(checked),
              static_cast<unsigned long long>(sent), reference.most_orders());

  // The safety stops: a lost packet, and then an order must not leave.
  bench.top.in_valid = 0;
  const auto lost = packet({m}, sequence + 1);
  for (std::size_t at = 0; at < lost.size(); at += 8) {
    drive(top, lost, at);
    bench.tick();
  }
  top.in_valid = 0;
  bench.tick();
  bench.tick();
  if (!top.stopped) fail("a lost packet did not stop it", messages);
  std::puts("stops: a lost packet stops trading");
}

template <class Next>
void timing(Next next, std::uint16_t locate, std::uint32_t base) {
  constexpr double kCycle = 6.4;  // ns at 156.25 MHz, the pace of a 10-gigabit link
  Bench bench(locate, base);
  auto& top = bench.top;
  std::vector<std::uint32_t> book, order;
  std::deque<std::uint64_t> arrived;
  double skipped = 0;  // cycles without any work, which are not simulated
  std::uint64_t last = 0, sequence = 1;
  std::int64_t open[2] = {};
  const auto tick = [&] {
    bench.tick();
    top.report_valid = 0;
    if (top.book_valid) {
      last = arrived.front();
      arrived.pop_front();
      book.push_back(static_cast<std::uint32_t>(bench.cycle - last));
    }
    if (top.order_valid) {
      order.push_back(static_cast<std::uint32_t>(bench.cycle - last));
      top.report_valid = 1;  // filled at once, on the side that brings it back to 0 later
      top.report_filled = 1;
      top.report_side = top.order_side;
      top.report_shares = kShares;
      open[top.order_side] += kShares;
    }
  };
  Message m;
  while (next(m)) {
    if (m.size() != fast_itch::itch_size(m[0])) continue;
    const double due = static_cast<double>(fast_itch::time(m.data())) / kCycle;
    top.in_valid = 0;
    for (int i = 0; static_cast<double>(bench.cycle) + skipped < due && (i < 12 || !arrived.empty()); ++i) tick();
    skipped = std::max(skipped, due - static_cast<double>(bench.cycle));
    const auto bytes = packet({m}, sequence++);
    for (std::size_t at = 0; at < bytes.size(); at += 8) {
      drive(top, bytes, at);
      // Counts from the cycle that brings the last byte.
      if (top.in_last && fast_itch::locate(m.data()) == locate) arrived.push_back(bench.cycle);
      tick();
    }
    top.in_valid = 0;
    if (top.stopped) fail("the queue was too short", sequence);
  }
  for (auto* t : {&book, &order}) {
    if (t->empty()) continue;
    std::sort(t->begin(), t->end());
    const auto at = [&](double p) { return (*t)[static_cast<std::size_t>(p * static_cast<double>(t->size() - 1))]; };
    std::printf("cycles from last byte in to %s: p50 %u  p99 %u  p99.9 %u  max %u  (%zu)\n",
                t == &book ? "new quote" : "order out", at(.5), at(.99), at(.999), at(1), t->size());
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::puts("usage: hardware_test <day.itch> <symbol> [seed]");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  std::vector<unsigned char> all;
  std::vector<std::size_t> starts;
  std::uint16_t locate = 0;
  std::uint32_t price = 0;
  read_itch(in, [&](std::span<const unsigned char> m) {
    if (m[0] == 'R') {
      const auto event = decode_itch(m);
      if (event && event->symbol == argv[2]) locate = event->locate;
    }
    // The first trade gives the window of prices to follow.
    if (!price && m[0] == 'P' && fast_itch::locate(m.data()) == locate) {
      price = fast_itch::load<std::uint32_t>(m.data() + 32);
    }
    starts.push_back(all.size());
    all.insert(all.end(), m.begin(), m.end());
  });
  if (!locate || !price) {
    std::puts("the symbol is not in the file");
    return 1;
  }
  price = price / 10'000 * 10'000;
  const std::uint32_t base = price > kWindow / 2 ? price - kWindow / 2 : 0;
  starts.push_back(all.size());
  const auto reader = [&] {
    return [&, i = std::size_t{0}](Message& m) mutable {
      if (i + 1 >= starts.size()) return false;
      m.assign(all.begin() + static_cast<std::ptrdiff_t>(starts[i]),
               all.begin() + static_cast<std::ptrdiff_t>(starts[i + 1]));
      ++i;
      return true;
    };
  };
  std::printf("%s, prices from $%.2f\n", argv[2], base / 10'000.0);
  correctness(reader(), locate, base, argc > 3 ? static_cast<unsigned>(std::atoi(argv[3])) : 1);
  timing(reader(), locate, base);
}
