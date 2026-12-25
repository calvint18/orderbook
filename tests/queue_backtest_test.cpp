// Checks the places in the queue, the fills and the money of QueueBacktest on
// small made-up markets where the right answer is clear.
#include <functional>

#include "check.hpp"
#include "orderbook/fill_model.hpp"
#include "orderbook/queue_backtest.hpp"
#include "orderbook/soup.hpp"

using namespace orderbook;

namespace {

constexpr Price kBid = 10'0000, kAsk = 10'0100, kCent = 100;

class Market {
 public:
  explicit Market(const QueueBacktest::Settings& settings) : test(settings) {
    add(1, 'B', 300, kBid);
    add(2, 'S', 300, kAsk);
    add(3, 'B', 500, kBid - kCent);
    add(4, 'S', 500, kAsk + kCent);
  }
  void add(OrderId id, char side, std::uint32_t shares, Price price) {
    Bytes m = start('A', id);
    m.push_back(static_cast<unsigned char>(side));
    append_number(m, shares);
    soup::text(m, "TEST", 8);
    append_number(m, static_cast<std::uint32_t>(price));
    send(m);
  }
  void remove(OrderId id) { send(start('D', id)); }
  void execute(OrderId id, std::uint32_t shares) {
    Bytes m = start('E', id);
    append_number(m, shares);
    append_number(m, std::uint64_t{1});
    send(m);
  }

  QueueBacktest test;
  std::uint64_t time = 1'000'000;
  // By default every order at any price is worth having, on the buying side.
  std::function<bool(Side, Price)> want = [](Side side, Price) { return side == Side::Buy; };
  std::int64_t ahead = -1, behind = -1;  // of the best bid's order, when it rests

 private:
  Bytes start(char type, OrderId id) {
    Bytes m{static_cast<unsigned char>(type), 0, 1, 0, 0};
    for (int shift = 40; shift >= 0; shift -= 8) m.push_back(static_cast<unsigned char>(time >> shift));
    append_number(m, id);
    return m;
  }
  void send(const Bytes& m) {
    CHECK(m.size() == fast_itch::itch_size(m[0]));
    test.arrive(time, book_);
    const auto update = fast_itch::apply(book_, m.data());
    test.happened(m.data(), update, [](const auto&, const auto&) {});
    const auto bid = book_.best(Side::Buy), ask = book_.best(Side::Sell);
    if (bid.shares && ask.shares) {
      ahead = behind = -1;
      test.quote(time, book_, bid.price, ask.price,
                 [&](Side side, Price price, std::int64_t front, std::int64_t back, bool resting) {
        if (side == Side::Buy && price == bid.price && resting) ahead = front, behind = back;
        return want(side, price);
      });
    }
    time += 1'000'000;
  }
  FeedBook book_;
};

QueueBacktest::Settings settings(int levels) {
  QueueBacktest::Settings s;
  s.levels = levels;
  return s;
}

void place_in_queue() {
  Market m(settings(1));
  // The order for the best bid left after message 2, and arrived behind order 1.
  m.add(5, 'B', 200, kBid);
  CHECK(m.ahead == 300 && m.behind == 200);
  m.execute(1, 100);  // someone ahead trades, or cancels
  CHECK(m.ahead == 200 && m.test.position() == 0);
  m.remove(5);  // someone behind leaves: no change
  CHECK(m.ahead == 200 && m.behind == 0);
  m.add(6, 'B', 400, kBid);
  m.execute(1, 200);
  CHECK(m.ahead == 0 && m.test.position() == 0);
  m.execute(6, 30);  // this trade would have been with the order in front of 6
  CHECK(m.test.position() == 30 && m.test.cash() == -30 * kBid);
  m.execute(6, 200);
  CHECK(m.test.position() == 100 && m.test.shares() == 100);
  m.test.finish(kBid, kAsk);
  CHECK(m.test.position() == 0 && m.test.cash() == 0 && m.test.closed() == 100);
}

void keeps_its_place() {
  // The price goes up a cent and comes back. With three prices the order is still
  // ahead of what came later. With one it was cancelled and starts again.
  for (const int levels : {1, 3}) {
    Market m(settings(levels));
    m.add(5, 'B', 200, kBid);
    m.remove(2);
    m.add(6, 'B', 100, kBid + kCent);
    m.add(7, 'B', 900, kBid);
    m.remove(6);
    m.add(8, 'S', 1, kAsk + 5 * kCent);
    CHECK(m.ahead == (levels == 3 ? 300 : 1'400));
  }
}

void price_goes_through() {
  // A trade below the price of an order means that the order was filled. Another
  // one was ahead of order 3 at its price, so it gets the 10 shares as well.
  Market m(settings(3));
  m.execute(3, 10);
  CHECK(m.test.position() == 110 && m.test.cash() == -100 * kBid - 10 * (kBid - kCent));
}

void latency() {
  auto s = settings(1);
  s.latency = 4'500'000;  // four and a half messages
  Market m(s);
  // Decided on at message 2, so it arrives after message 6.
  m.add(5, 'B', 200, kBid);
  m.add(6, 'B', 200, kBid);
  CHECK(m.ahead == 700);
  // A cancel is just as slow, so it can still trade.
  m.want = [](Side, Price) { return false; };
  m.remove(1);
  m.remove(5);
  m.execute(6, 200);
  CHECK(m.test.position() == 0);
  m.add(7, 'B', 100, kBid);
  m.execute(7, 100);
  CHECK(m.test.position() == 100);
}

void never_takes() {
  // The market moves while an order is on its way: it must not trade at once.
  auto s = settings(1);
  s.latency = 1'500'000;
  Market m(s);
  m.want = [](Side side, Price price) { return side == Side::Buy && price == kBid + kCent; };
  m.remove(2);
  m.add(5, 'B', 100, kBid + kCent);  // now an order for this price leaves
  m.remove(5);
  m.add(6, 'S', 100, kBid + kCent);  // it arrives after this
  m.add(7, 'S', 100, kBid + kCent);
  m.execute(6, 100);
  CHECK(m.test.position() == 0 && m.test.orders().empty());
}

void position_limit() {
  auto s = settings(3);
  s.position = 200;
  Market m(s);
  m.add(5, 'B', 100, kBid - 2 * kCent);
  CHECK(m.test.orders().size() == 2);  // the third would make 300
}

void model() {
  FillModel model;
  model.limits.fill(1'000);
  model.weights[Signals::kImbalance] = 10;
  model.weights[FillModel::kThin] = -3;
  Signals::Values signals{};
  signals[Signals::kImbalance] = 0.5f;
  const auto worth = [&](Side side, float behind) {
    return model.worth(FillModel::values(signals, side, 100, 0, 200, behind));
  };
  CHECK(worth(Side::Buy, 1'000) == 5 && worth(Side::Sell, 1'000) == -5);
  CHECK(worth(Side::Buy, 0) == 2);
  model.limits[Signals::kImbalance] = 0.25f;
  CHECK(worth(Side::Buy, 1'000) == 2.5f);
}

}  // namespace

int main() {
  place_in_queue();
  keeps_its_place();
  price_goes_through();
  latency();
  never_takes();
  position_limit();
  model();
}
