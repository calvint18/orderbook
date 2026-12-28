// Times each kind of operation separately on pre-generated input. Every
// scenario runs several times (on Linux on one pinned core), after an untimed warm-up,
// and reports the median with the full range so that noise is visible.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <random>
#include <utility>
#include <vector>
#ifdef __linux__
#include <sched.h>
#endif

#include "orderbook/order_book.hpp"
#include "orderbook/same_math.hpp"

using namespace orderbook;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int kRepeats = 9;
constexpr std::size_t kOrders = 300'000;
constexpr std::size_t kMixed = 1'000'000;
std::size_t sink = 0;  // printed, so that work cannot be optimized away

struct Op {
  bool cancel;
  OrderId id;
  Side side;
  Price price;
  Quantity quantity;
};

void apply(OrderBook& book, const Op& op) {
  if (op.cancel) {
    sink += book.cancel(op.id) == Status::Accepted;
  } else {
    sink += book.add(op.id, op.side, OrderType::Limit, op.price, op.quantity).trades.size();
  }
}

double time_ns_per_op(OrderBook& book, const std::vector<Op>& ops) {
  const auto start = Clock::now();
  for (const Op& op : ops) apply(book, op);
  return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
         static_cast<double>(ops.size());
}

void report(const char* name, const std::vector<Op>& setup, const std::vector<Op>& ops,
            std::size_t reserved = 2 * kOrders) {
  std::vector<double> runs;
  for (int i = -1; i < kRepeats; ++i) {
    OrderBook book;
    book.reserve(reserved);
    for (const Op& op : setup) apply(book, op);
    const double ns = time_ns_per_op(book, ops);
    if (i >= 0) runs.push_back(ns);  // run -1 is the warm-up
  }
  std::sort(runs.begin(), runs.end());
  std::cout << std::left << std::setw(8) << name << std::right << std::fixed
            << std::setprecision(1) << std::setw(8) << runs[kRepeats / 2] << " ns/op  ["
            << runs.front() << " - " << runs.back() << "]\n";
}

// The library's shuffle, normal_distribution, log and cos differ between
// systems, so these make the same orders, and the same checksum, on every machine.
void shuffle(std::vector<Op>& ops, std::mt19937_64& rng) {
  for (std::size_t i = ops.size(); i > 1; --i) std::swap(ops[i - 1], ops[rng() % i]);
}

double normal(std::mt19937_64& rng) {  // Box-Muller
  const auto uniform = [&] { return static_cast<double>(rng() >> 11) * 0x1p-53; };
  const double radius = std::sqrt(-2 * same_math::log(1 - uniform()));
  return radius * same_math::cos_turn(uniform());
}

std::vector<Op> mixed_flow(std::mt19937_64& rng) {
  std::vector<Op> ops;
  OrderId next = 1;
  while (ops.size() < kMixed) {
    if (next > 1 && rng() % 100 < 45) {  // cancel a recent order; it may be gone
      const OrderId back = rng() % std::min<OrderId>(next - 1, 10'000);
      ops.push_back({true, next - 1 - back, Side::Buy, 0, 0});
    } else {
      const Side side = rng() % 2 ? Side::Buy : Side::Sell;
      const Price mid = side == Side::Buy ? 9'985 : 10'015;
      ops.push_back({false, next++, side, mid + static_cast<Price>(20 * normal(rng)),
                     static_cast<Quantity>(1 + rng() % 100)});
    }
  }
  return ops;
}

// Single operations take about as long as reading the clock, and some clocks
// move in coarse steps, so show the smallest difference that it can.
void clock_step() {
  auto smallest = std::chrono::nanoseconds::max();
  for (int i = 0; i < 100'000; ++i) {
    const auto start = Clock::now();
    const auto passed = std::chrono::nanoseconds(Clock::now() - start);
    if (passed.count() > 0) smallest = std::min(smallest, passed);
  }
  std::cout << "clock: a reading takes, or steps by, at least " << smallest.count() << " ns\n";
}

void latency(const std::vector<Op>& ops) {
  OrderBook book;
  book.reserve(2 * kOrders);
  std::vector<std::int64_t> ns;
  ns.reserve(ops.size());
  for (const Op& op : ops) {
    const auto start = Clock::now();
    apply(book, op);
    ns.push_back(std::chrono::nanoseconds(Clock::now() - start).count());
  }
  std::sort(ns.begin(), ns.end());
  std::cout << "mixed latency ns, clock overhead included: p50 " << ns[ns.size() / 2]
            << "  p99 " << ns[ns.size() * 99 / 100] << "  p99.9 " << ns[ns.size() * 999 / 1000]
            << '\n';
}

}  // namespace

int main() {
#ifdef __linux__
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(sched_getcpu(), &cpus);
  if (sched_setaffinity(0, sizeof cpus, &cpus) != 0) std::cout << "warning: not pinned\n";
#else
  std::cout << "warning: not pinned to one core, which this system does not offer\n";
#endif
  std::mt19937_64 rng(42);

  std::vector<Op> adds, cancels, takes;
  for (OrderId id = 1; id <= kOrders; ++id) {
    const auto distance = static_cast<Price>(rng() % 200);
    const bool buy = rng() % 2;
    adds.push_back({false, id, buy ? Side::Buy : Side::Sell,
                    buy ? 10'000 - distance : 10'001 + distance, 10});
    cancels.push_back({true, id, Side::Buy, 0, 0});
  }
  shuffle(cancels, rng);
  std::vector<Op> asks = adds;
  for (Op& op : asks) {
    if (op.side == Side::Buy) op.price = 20'001 - op.price;
    op.side = Side::Sell;
    takes.push_back({false, op.id + kOrders, Side::Buy, 20'000, 10});
  }

  report("add", {}, adds);
  report("growing", {}, adds, 0);  // the same adds without reserve()
  report("cancel", adds, cancels);
  report("match", asks, takes);
  const std::vector<Op> mixed = mixed_flow(rng);
  report("mixed", {}, mixed);
  latency(mixed);
  clock_step();
  std::cout << "(checksum " << sink << ")\n";
}
