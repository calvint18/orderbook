// The auction check and the backtest, on small made-up feeds.
#include <string>
#include <utility>
#include <vector>

#include "check.hpp"
#include "orderbook/backtest.hpp"
#include "orderbook/itch_auction.hpp"

using namespace orderbook;

namespace {

constexpr std::uint64_t kStart = 34'260'000'000'000;  // 9:31

struct Market {
  explicit Market(bool first = false) : test(settings(first)) {}
  static QuoteBacktest::Settings settings(bool first) {
    QuoteBacktest::Settings s;
    s.latency = 10;
    s.horizon = 1000;
    s.first_in_queue = first;
    return s;
  }
  void send(std::uint64_t at, char type, OrderId id, Quantity shares = 0, Side side = Side::Buy,
            Price price = 0) {
    ItchEvent event;
    event.type = type;
    event.time = kStart + at;
    event.id = id;
    event.shares = shares;
    event.side = side;
    event.price = price;
    static const OrderBook empty;
    test.before(event, replay.stocks().empty() ? empty : replay.stocks()[0].book);
    replay.apply(event);
    test.after(event, replay.stocks()[0].book);
  }
  ItchReplay replay;
  QuoteBacktest test;
};

// Bid 100 with 300 ahead, ask 104 with 200 ahead. Ours join at time 20.
void open(Market& m) {
  m.send(0, 'A', 1, 300, Side::Buy, 100);
  m.send(1, 'A', 2, 200, Side::Sell, 104);
  m.send(20, 'A', 3, 50, Side::Buy, 90);
}

void waits_for_its_turn() {
  Market m;
  open(m);
  CHECK(m.test.ahead(Side::Buy) == 300 && m.test.ahead(Side::Sell) == 200);
  m.send(21, 'A', 4, 500, Side::Buy, 100);  // behind us
  m.send(22, 'E', 1, 100);
  CHECK(m.test.ahead(Side::Buy) == 200);
  m.send(23, 'X', 1, 50);
  CHECK(m.test.ahead(Side::Buy) == 150);
  m.send(24, 'X', 4, 10);  // behind us, so it changes nothing
  CHECK(m.test.ahead(Side::Buy) == 150);
  m.send(25, 'E', 1, 150);
  CHECK(m.test.ahead(Side::Buy) == 0 && m.test.stats().fills == 0);
  m.send(26, 'E', 4, 40);  // this one would have been ours
  CHECK(m.test.stats().fills == 1 && m.test.position() == 40);
  m.send(27, 'E', 4, 100);  // only 60 of ours were left
  CHECK(m.test.stats().shares == 100 && m.test.position() == 100);
  CHECK(!m.test.ahead(Side::Buy));
  // Bought 100 at 100 with the midpoint at 102: 2 a share, counted double.
  CHECK(m.test.stats().edge == 100 * 2 * 2);
  m.test.finish();  // sold at the bid, for what they cost
  CHECK(m.test.stats().profit == 0 && m.test.stats().closed == 100);
}

void the_shortcut_fills_at_once() {
  Market m(true);
  open(m);
  m.send(22, 'E', 1, 30);
  CHECK(m.test.position() == 30);
}

void fills_when_traded_through() {
  Market m;
  open(m);
  m.send(21, 'D', 1);           // the bid is now 90, and ours is still at 100
  m.send(22, 'E', 3, 1);
  CHECK(m.test.position() == 100);
  m.send(2000, 'A', 9, 10, Side::Sell, 110);
  CHECK(m.test.stats().drift == 100 * (90 + 104 - (90 + 104)));
}

void changes_take_time() {
  Market m;
  open(m);
  m.send(30, 'A', 5, 10, Side::Buy, 101);  // new best bid, noticed at 30
  m.send(39, 'A', 6, 10, Side::Buy, 101);
  CHECK(m.test.ahead(Side::Buy) == 300);  // still the old order
  m.send(40, 'A', 7, 10, Side::Buy, 101);
  CHECK(m.test.ahead(Side::Buy) == 20);  // behind 5 and 6 but not 7
}

std::string number(std::uint64_t value, int bytes) {
  std::string out;
  while (bytes-- > 0) out += static_cast<char>(value >> (8 * bytes));
  return out;
}

struct AuctionFeed {
  void send(const std::string& s) {
    check.message({reinterpret_cast<const unsigned char*>(s.data()), s.size()});
  }
  static std::string header(char type, std::uint64_t time) {
    return type + number(1, 2) + number(0, 2) + number(time, 6);
  }
  void add(OrderId id, char side, Quantity shares, Price price) {
    send(header('A', 5) + number(id, 8) + side + number(shares, 4) + "TEST    " +
         number(static_cast<std::uint64_t>(price), 4));
  }
  void fill(OrderId id, Quantity shares, Price price) {
    send(header('C', 9) + number(id, 8) + number(shares, 4) + number(1, 8) + 'N' +
         number(static_cast<std::uint64_t>(price), 4));
  }
  void remove(OrderId id, std::uint64_t time) { send(header('D', time) + number(id, 8)); }
  void restrict_short_sales(char action) { send(header('Y', 6) + "TEST    " + action); }
  void auction(std::uint64_t shares, Price price, char type = 'O') {
    const std::string p = number(static_cast<std::uint64_t>(price), 4);
    send(header('Q', 9) + number(shares, 8) + "TEST    " + p + number(2, 8) + type);
  }
  ItchAuctionCheck check;
};

void compares_auctions() {
  for (const auto& [wrong, late] : {std::pair{false, false}, {true, false}, {false, true}}) {
    AuctionFeed feed;
    feed.add(1, 'B', 100, 50);
    feed.add(2, 'B', 100, 50);
    feed.add(3, 'S', 100, 60);
    // 1000 shares at 50. The first order must fill before the second.
    feed.fill(wrong ? 2 : 1, 100, 50);
    if (late) feed.auction(1000, 50);
    feed.fill(wrong ? 1 : 2, 30, 50);
    if (!late) feed.auction(1000, 50);
    feed.check.finish();
    const auto& stats = feed.check.stats().at('O');
    CHECK(stats.auctions == 1 && stats.visible_orders == 2);
    CHECK(stats.same_fills == (wrong ? 0u : 1u));
  }
}

// Two buys and a cheap sell, but Nasdaq trades only the first buy and deletes the
// sell. That is explained by a restriction on short sales, and by nothing else.
void leaves_out_withheld_short_sales() {
  enum Case { Withheld, PartlyFilled, NotRestricted, DeletedLate, ABuy, NotAHalt, WrongBuy };
  for (const Case c : {Withheld, PartlyFilled, NotRestricted, DeletedLate, ABuy, NotAHalt, WrongBuy}) {
    AuctionFeed feed;
    const char side = c == ABuy ? 'S' : 'B', other = c == ABuy ? 'B' : 'S';
    feed.add(1, side, 100, 50);
    feed.add(2, side, 100, c == PartlyFilled ? 45 : 50);
    feed.add(3, other, 100, c == ABuy ? 60 : 40);
    if (c == PartlyFilled) feed.add(4, 'S', 50, 45);  // fills before what is left of it
    feed.restrict_short_sales(c == NotRestricted ? '0' : '1');
    feed.fill(c == WrongBuy ? 2 : 1, 100, 50);
    if (c == PartlyFilled) feed.fill(4, 50, 50);
    if (c == PartlyFilled) feed.fill(3, 10, 50);
    feed.auction(100, 50, c == NotAHalt ? 'C' : 'H');
    feed.remove(3, c == DeletedLate ? 3'000'000 : 2'000'000);
    feed.check.finish();
    const auto& stats = feed.check.stats().at(c == NotAHalt ? 'C' : 'H');
    CHECK(stats.auctions == 1 && stats.same_fills == 0);  // never hidden
    CHECK(stats.withheld == (c == Withheld || c == PartlyFilled || c == WrongBuy ? 1u : 0u));
    CHECK(stats.same_without_withheld == (c == Withheld || c == PartlyFilled ? 1u : 0u));
  }
}

}  // namespace

int main() {
  waits_for_its_turn();
  the_shortcut_fills_at_once();
  fills_when_traded_through();
  changes_take_time();
  compares_auctions();
  leaves_out_withheld_short_sales();
  std::cout << "market tests passed\n";
}
