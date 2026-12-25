// Compares FeedBook with the matching engine's book: on random events, and on a
// real file if one is given: feed_book_test [file.itch]
#include <fstream>
#include <iostream>
#include <random>

#include "check.hpp"
#include "orderbook/fast_itch.hpp"
#include "orderbook/itch.hpp"

using namespace orderbook;

namespace {

void compare(const FeedBook& fast, const OrderBook& slow, std::size_t levels) {
  for (const Side side : {Side::Buy, Side::Sell}) {
    const auto depth = slow.depth(side, levels);
    const auto best = fast.best(side);
    CHECK(depth.empty() ? best.shares == 0
                        : best.price == depth[0].price && best.shares == depth[0].quantity);
    for (const auto& level : depth) CHECK(fast.shares_at(side, level.price) == level.quantity);
  }
  CHECK(fast.size() == slow.size());
}

void random_events(unsigned seed) {
  std::mt19937_64 random(seed);
  const auto pick = [&](std::uint64_t n) { return random() % n; };
  FeedBook fast(100, 16);  // small, so that it has to grow
  OrderBook slow;
  std::vector<OrderId> ids{1};
  OrderId next = 1;
  for (int i = 0; i < 40'000; ++i) {
    // Mostly cents near one price; sometimes sub-penny prices and very high ones.
    const auto kind = pick(40);
    const Price price = kind == 0   ? static_cast<Price>(pick(40'000'000))
                        : kind == 1 ? static_cast<Price>(990'000 + pick(20'000))
                                    : static_cast<Price>(990'000 + 100 * pick(200));
    const auto shares = static_cast<Quantity>(1 + pick(500));
    const OrderId id = ids[pick(ids.size())];
    const auto old = slow.find(id);
    switch (pick(i % 8'000 < 5'000 ? 5 : 9)) {  // grow for a while, then shrink
      case 0:
      case 1:
      case 2: {
        NewOrder order;
        order.id = pick(30) == 0 ? id : ++next * 7;  // sometimes a duplicate
        order.side = pick(2) ? Side::Buy : Side::Sell;
        order.price = price;
        order.quantity = shares;
        const auto change = fast.add(order.id, order.side, price, shares);
        CHECK(change.known == (slow.restore(order) == Status::Accepted));
        if (change.known) ids.push_back(order.id);
        break;
      }
      case 3: {
        const auto change = fast.reduce(id, shares);
        CHECK(change.known == (old && old->quantity >= shares));
        if (old) CHECK((reduce_order(slow, id, shares) == Status::Accepted) == change.known);
        if (change.known) CHECK(change.price == old->price && change.shares == -std::int64_t{shares});
        break;
      }
      default: {
        const auto change = fast.remove(id);
        CHECK(change.known == old.has_value());
        if (old) CHECK(change.shares == -std::int64_t{old->quantity} && change.side == old->side);
        slow.cancel(id);
      }
    }
    compare(fast, slow, i % 64 ? 2 : SIZE_MAX);
  }
}

int real_file(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return 2;
  std::vector<std::unique_ptr<FeedBook>> fast(1 << 16);
  std::vector<OrderBook> slow(1 << 16);
  std::uint64_t events = 0;
  const bool complete = read_itch(in, [&](std::span<const unsigned char> bytes) {
    if (bytes.empty() || bytes.size() != fast_itch::itch_size(bytes[0])) return;
    const auto event = decode_itch(bytes);
    CHECK(event && event->time == fast_itch::time(bytes.data()));
    auto& book = fast[event->locate];
    if (!book) book = std::make_unique<FeedBook>();
    fast_itch::apply(*book, bytes.data());
    OrderBook& other = slow[event->locate];
    NewOrder order{event->id, event->side};
    order.price = event->price;
    order.quantity = event->shares;
    switch (event->type) {
      case 'A':
      case 'F': other.restore(order); break;
      case 'E':
      case 'C':
      case 'X': reduce_order(other, event->id, event->shares); break;
      case 'D': other.cancel(event->id); break;
      default:
        if (const auto old = other.find(event->id)) {
          other.cancel(event->id);
          order.id = event->new_id;
          order.side = old->side;
          other.restore(order);
        }
    }
    compare(*book, other, ++events % 4096 ? 1 : SIZE_MAX);
  });
  std::cout << events << " events, both books equal after every one\n";
  return complete ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) return real_file(argv[1]);
  for (unsigned seed = 1; seed <= 6; ++seed) random_events(seed);
}
