// Replays real order flow saved by `itch_match --record`: flow_bench <file>
//
// Reports throughput for the whole flow, then latency per kind of operation.
// Runs with and without reserving memory first.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <string>
#include <vector>
#ifdef __linux__
#include <sched.h>
#endif

#include "orderbook/order_book.hpp"

using namespace orderbook;
using Clock = std::chrono::steady_clock;

namespace {

// Same layout as ItchMatchCheck::Input. Repeated here so that this file also
// builds against older versions of the engine, for comparison.
struct Op {
  enum class Kind : std::uint8_t { Rest, Limit, IOC, Cancel, Modify };
  Kind kind;
  Side side;
  std::uint16_t book;
  Quantity quantity;
  Price price;
  OrderId id;
};

constexpr int kRepeats = 5;
std::size_t sink = 0;  // printed, so that work cannot be optimized away

void apply(OrderBook& book, const Op& op) {
  switch (op.kind) {
    case Op::Kind::Rest:
      sink += book.add(op.id, op.side, OrderType::PostOnly, op.price, op.quantity).resting;
      break;
    case Op::Kind::Limit:
      sink += book.add(op.id, op.side, OrderType::Limit, op.price, op.quantity).trades.size();
      break;
    case Op::Kind::IOC:
      sink += book.add(op.id, op.side, OrderType::IOC, op.price, op.quantity).trades.size();
      break;
    case Op::Kind::Cancel:
      sink += book.cancel(op.id) == Status::Accepted;
      break;
    case Op::Kind::Modify:
      sink += book.modify(op.id, op.price, op.quantity).filled;
      break;
  }
}

template <class Book>
std::vector<Book> make_books(std::size_t count, bool reserve) {
  std::vector<Book> books(count);
  if constexpr (requires(Book b) { b.reserve(1); }) {
    if (reserve) {
      for (Book& b : books) b.reserve(200'000);
    }
  }
  return books;
}

void run(const std::vector<Op>& ops, std::size_t count, bool reserve) {
  std::cout << (reserve ? "reserved\n" : "growing\n");
  std::vector<double> runs;
  for (int i = -1; i < kRepeats; ++i) {  // run -1 is the warm-up
    auto books = make_books<OrderBook>(count, reserve);
    const auto start = Clock::now();
    for (const Op& op : ops) apply(books[op.book], op);
    const std::chrono::duration<double, std::nano> elapsed = Clock::now() - start;
    if (i >= 0) runs.push_back(elapsed.count() / static_cast<double>(ops.size()));
  }
  std::sort(runs.begin(), runs.end());
  std::cout << std::fixed << std::setprecision(1) << "  all " << runs[kRepeats / 2]
            << " ns/op  [" << runs.front() << " - " << runs.back() << "]\n";

  std::array<std::vector<std::int64_t>, 5> kinds;
  auto books = make_books<OrderBook>(count, reserve);
  for (const Op& op : ops) {
    const auto start = Clock::now();
    apply(books[op.book], op);
    kinds[static_cast<std::size_t>(op.kind)].push_back(
        std::chrono::nanoseconds(Clock::now() - start).count());
  }
  std::vector<std::int64_t> any;  // every operation, whatever its kind
  for (const auto& ns : kinds) any.insert(any.end(), ns.begin(), ns.end());
  kinds[0] = std::move(any);
  const std::array names{"any", "limit", "take", "cancel", "reduce"};
  for (std::size_t k = 0; k < kinds.size(); ++k) {
    auto& ns = kinds[k];
    if (ns.empty()) continue;
    std::sort(ns.begin(), ns.end());
    const auto at = [&](double p) { return ns[static_cast<std::size_t>(p * static_cast<double>(ns.size() - 1))]; };
    std::cout << "  " << std::left << std::setw(7) << names[k] << std::right << " n " << std::setw(8)
              << ns.size() << "  p50 " << std::setw(4) << at(.5) << "  p99 " << std::setw(5)
              << at(.99) << "  p99.9 " << std::setw(6) << at(.999) << "  max " << ns.back() << '\n';
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: flow_bench <file from itch_match --record>\n";
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  std::vector<Op> ops;
  std::map<std::uint16_t, std::uint16_t> books;
  std::array<char, sizeof(Op)> bytes;
  while (in.read(bytes.data(), sizeof(Op))) {
    Op op;
    std::memcpy(&op, bytes.data(), sizeof(Op));
    op.book = books.try_emplace(op.book, static_cast<std::uint16_t>(books.size())).first->second;
    ops.push_back(op);
  }
  if (ops.empty()) {
    std::cerr << "no operations in " << argv[1] << '\n';
    return 1;
  }
#ifdef __linux__
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(sched_getcpu(), &cpus);
  if (sched_setaffinity(0, sizeof cpus, &cpus) != 0) std::cout << "warning: not pinned\n";
#endif
  std::cout << ops.size() << " operations on " << books.size() << " books\n";
  run(ops, books.size(), true);
  run(ops, books.size(), false);
  std::cout << "(checksum " << sink << ")\n";
}
