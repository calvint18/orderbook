// Replays a pre-generated random order flow and reports throughput and latency.
#include <algorithm>
#include <chrono>
#include <iostream>
#include <random>
#include <vector>

#include "orderbook/order_book.hpp"

using namespace orderbook;
using Clock = std::chrono::steady_clock;

struct Op {
  bool cancel;
  OrderId id;
  Side side;
  Price price;
  Quantity quantity;
};

int main() {
  constexpr std::size_t kOps = 2'000'000;
  std::mt19937_64 rng(42);
  std::normal_distribution<double> offset(0, 20);
  std::vector<Op> ops;
  ops.reserve(kOps);
  OrderId next = 1;
  for (std::size_t i = 0; i < kOps; ++i) {
    if (next > 1 && rng() % 100 < 45) {  // cancel a recent order; it may already be gone
      const OrderId back = rng() % std::min<OrderId>(next - 1, 10'000);
      ops.push_back({true, next - 1 - back, Side::Buy, 0, 0});
    } else {
      const Side side = rng() % 2 ? Side::Buy : Side::Sell;
      const Price mid = side == Side::Buy ? 9'985 : 10'015;
      ops.push_back({false, next++, side, mid + static_cast<Price>(offset(rng)),
                     static_cast<Quantity>(1 + rng() % 100)});
    }
  }

  std::size_t trades = 0;
  const auto apply = [&](OrderBook& book, const Op& op) {
    if (op.cancel) book.cancel(op.id);
    else trades += book.add(op.id, op.side, OrderType::Limit, op.price, op.quantity).trades.size();
  };

  OrderBook book;
  const auto start = Clock::now();
  for (const Op& op : ops) apply(book, op);
  const std::chrono::duration<double> elapsed = Clock::now() - start;
  std::cout << kOps << " ops, " << trades << " trades, " << book.size() << " resting\n"
            << static_cast<double>(kOps) / elapsed.count() / 1e6 << " M ops/s\n";

  // Separate pass, so that reading the clock does not slow the figure above.
  OrderBook timed;
  std::vector<std::int64_t> ns;
  ns.reserve(kOps);
  for (const Op& op : ops) {
    const auto t0 = Clock::now();
    apply(timed, op);
    ns.push_back(std::chrono::nanoseconds(Clock::now() - t0).count());
  }
  std::sort(ns.begin(), ns.end());
  std::cout << "latency ns (including clock overhead): p50 " << ns[kOps / 2] << ", p99 "
            << ns[kOps * 99 / 100] << ", p99.9 " << ns[kOps * 999 / 1000] << '\n';
}
