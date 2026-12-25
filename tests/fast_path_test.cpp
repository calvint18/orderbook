// Lets FastPath trade against the matching engine. The engine is the exchange:
// it publishes its feed, takes the orders and reports the fills, all through the
// real message formats. Afterwards both sides must agree on every share and cent.
#include <cmath>
#include <iostream>
#include <map>
#include <random>
#include <sstream>

#include "check.hpp"
#include "orderbook/fast_path.hpp"
#include "orderbook/itch.hpp"

using namespace orderbook;

namespace {

constexpr std::uint64_t kSecond = 1'000'000'000;
constexpr Price kCent = 100;
constexpr OrderId kOurs = 1'000'000'000;  // our orders have ids above this
constexpr std::int64_t kRebate = 20;

class Market {
 public:
  Market(const FastPath::Settings& settings, unsigned seed)
      : settings_(settings), random_(seed), path_(settings, model()) {
    path_.listen(7, "TEST");
    path_.listen(8, "OTHER");  // no model: must be ignored
  }

  void run(int steps) {
    for (int i = 0; i < steps; ++i) {
      time_ += pick(20'000'000);
      background();
      if (i % 100 == 0) check();
    }
  }

  // Closes the feed's day, after which every order must be gone.
  void close() {
    time_ = 959 * 60 * kSecond;
    for (int i = 0; i < 50; ++i) background();
    check();
    CHECK(path_.open_orders() == 0);
    CHECK(path_.risk().open(0, Side::Buy) == 0 && path_.risk().open(0, Side::Sell) == 0);
  }

  std::int64_t shares_traded() const { return traded_; }
  FastPath& path() { return path_; }
  int messages[128] = {};

 private:
  static std::vector<StockModel> model() {
    StockModel m;
    m.symbol = "TEST";
    m.model.limits.fill(1000);
    m.model.weights[Signals::kImbalance] = 60;
    return {m};
  }
  std::uint64_t pick(std::uint64_t n) { return random_() % n; }

  // --- The exchange's side ---
  std::vector<unsigned char> start(char type, std::size_t size) {
    std::vector<unsigned char> m(size);
    m[0] = static_cast<unsigned char>(type);
    put(m, 1, 7, 2);
    put(m, 5, time_, 6);
    return m;
  }
  static void put(std::vector<unsigned char>& m, std::size_t at, std::uint64_t value, int bytes) {
    for (int i = bytes; i-- > 0; value >>= 8) m[at + static_cast<std::size_t>(i)] = static_cast<unsigned char>(value);
  }
  static std::uint64_t get(const OrderMessage& m, std::size_t at, int bytes) {
    std::uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) value = value << 8 | m.bytes[at + static_cast<std::size_t>(i)];
    return value;
  }

  void publish(const std::vector<unsigned char>& m) {
    CHECK(m.size() == fast_itch::itch_size(m[0]));
    for (const OrderMessage& order : path_.message(m.data())) inbox_.push_back(order);
    // It must wait for each answer, so there is at most one message for a side,
    // apart from a cancel for an order that has just been filled.
    int waiting[2] = {};
    for (const OrderMessage& order : inbox_) {
      if (order.type() == 'X' && !book_.find(kOurs + get(order, 1, 4))) continue;
      const Side side = order.type() != 'O' ? sides_.at(static_cast<std::uint32_t>(get(order, 1, 4)))
                        : order.bytes[5] == 'B' ? Side::Buy : Side::Sell;
      CHECK(++waiting[static_cast<int>(side)] == 1);
    }
  }

  void add(OrderId id, Side side, Price price, Quantity shares, OrderType type) {
    const Result result = book_.add(id, side, type, price, shares);
    const std::vector<Trade> trades(result.trades.begin(), result.trades.end());
    const Quantity resting = result.resting;
    for (const Trade& t : trades) {
      CHECK(t.taker < kOurs);  // ours only ever rest
      auto m = start('E', 31);
      put(m, 11, t.maker, 8);
      put(m, 19, t.quantity, 4);
      if (t.maker > kOurs) {
        const std::int64_t sign = side == Side::Sell ? 1 : -1;  // we took the other side
        position_ += sign * t.quantity;
        cash_ -= sign * t.price * t.quantity;
        cash_ += kRebate * t.quantity;
        traded_ += t.quantity;
        path_.filled(static_cast<std::uint32_t>(t.maker - kOurs), t.price, t.quantity,
                     -kRebate * std::int64_t{t.quantity});
      }
      publish(m);
    }
    if (resting) {
      auto m = start('A', 36);
      put(m, 11, id, 8);
      m[19] = side == Side::Buy ? 'B' : 'S';
      put(m, 20, resting, 4);
      put(m, 32, static_cast<std::uint64_t>(price), 4);
      publish(m);
    }
  }
  void remove(OrderId id) {
    if (book_.cancel(id) != Status::Accepted) return;
    auto m = start('D', 19);
    put(m, 11, id, 8);
    publish(m);
  }

  void serve() {
    // An answer can lead to more orders, but not without end.
    for (int i = 0; !inbox_.empty() && i < 50; ++i) {
      const OrderMessage m = inbox_.front();
      inbox_.erase(inbox_.begin());
      ++messages[static_cast<int>(m.type())];
      if (m.type() == 'O') {
        CHECK(m.size == 47 && std::string(m.bytes.begin() + 10, m.bytes.begin() + 18) == "TEST    ");
        enter(static_cast<std::uint32_t>(get(m, 1, 4)), m.bytes[5] == 'B' ? Side::Buy : Side::Sell,
              static_cast<Quantity>(get(m, 6, 4)), static_cast<Price>(get(m, 18, 8)));
        continue;
      }
      const auto old = static_cast<std::uint32_t>(get(m, 1, 4));
      const Side side = sides_.at(old);
      const bool there = book_.find(kOurs + old).has_value();
      if (there) remove(kOurs + old);
      path_.closed(old);
      if (m.type() == 'U') {
        CHECK(m.size == 40);
        const auto reference = static_cast<std::uint32_t>(get(m, 5, 4));
        sides_[reference] = side;
        // Like Nasdaq, do not replace an order that is no longer there.
        if (there) enter(reference, side, static_cast<Quantity>(get(m, 9, 4)), static_cast<Price>(get(m, 13, 8)));
        else path_.closed(reference);
      } else {
        CHECK(m.type() == 'X' && m.size == 9);
      }
    }
  }
  void enter(std::uint32_t reference, Side side, Quantity shares, Price price) {
    sides_[reference] = side;
    CHECK(shares == settings_.shares && price % kCent == 0);
    const auto other = side == Side::Buy ? book_.best_ask() : book_.best_bid();
    if (other && (side == Side::Buy ? price >= *other : price <= *other)) {
      path_.closed(reference);  // it would trade at once: rejected
      return;
    }
    path_.accepted(reference);
    add(kOurs + reference, side, price, shares, OrderType::PostOnly);
  }

  // Other traders, around a price that wanders.
  void background() {
    if (pick(20) == 0) center_ += static_cast<Price>(pick(3)) * kCent - kCent;
    const Side side = pick(2) ? Side::Buy : Side::Sell;
    const Price away = static_cast<Price>(pick(6)) * kCent;
    const auto shares = static_cast<Quantity>(1 + pick(300));
    const auto kind = pick(10);
    if (kind < 5) {
      ids_.push_back(++next_);
      add(next_, side, center_ + (side == Side::Buy ? -away : away + kCent), shares, OrderType::Limit);
    } else if (kind < 9 && !ids_.empty()) {
      const std::size_t i = pick(ids_.size());
      remove(ids_[i]);
      ids_.erase(ids_.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      const auto best = side == Side::Buy ? book_.best_ask() : book_.best_bid();
      if (best) add(++next_, side, *best, shares, OrderType::IOC);
    }
    if (pick(3)) serve();  // sometimes our orders arrive late
  }

  void check() {
    const RiskGate& risk = path_.risk();
    CHECK(risk.position(0) == position_);
    CHECK(std::abs(position_) <= settings_.limits.position);
    const auto bid = book_.best_bid(), ask = book_.best_ask();
    if (bid && ask && *bid < *ask) {
      // The gate values the position at the last quote that it saw.
      CHECK(risk.profit() == cash_ + position_ * ((*bid + *ask) / 2));
    }
  }

  FastPath::Settings settings_;
  std::mt19937_64 random_;
  FastPath path_;
  OrderBook book_;
  std::vector<OrderMessage> inbox_;
  std::map<std::uint32_t, Side> sides_;
  std::vector<OrderId> ids_;
  std::uint64_t time_ = 571 * 60 * kSecond;
  Price center_ = 100 * 10'000;
  OrderId next_ = 0;
  std::int64_t position_ = 0, cash_ = 0, traded_ = 0;
};

}  // namespace

int main() {
  FastPath::Settings settings;
  settings.threshold = 0;
  std::int64_t traded = 0;
  for (unsigned seed = 1; seed <= 10; ++seed) {
    Market market(settings, seed);
    market.run(20'000);
    market.close();
    CHECK(!market.path().risk().stopped());
    CHECK(market.messages['O'] > 100 && market.messages['U'] > 10 && market.messages['X'] > 100);
    traded += market.shares_traded();
  }
  CHECK(traded > 50'000);

  // With a small loss limit it must stop, and then take its orders away.
  settings.limits.loss = 5'0000;
  int stopped = 0;
  for (unsigned seed = 1; seed <= 10; ++seed) {
    Market market(settings, seed);
    market.run(20'000);
    if (!market.path().risk().stopped()) continue;
    ++stopped;
    const auto before = market.shares_traded();
    CHECK(market.path().open_orders() == 0);
    market.run(2'000);
    CHECK(market.shares_traded() == before);
  }
  CHECK(stopped > 0);

  // Bad model files are refused.
  for (const char* text : {"TEST 1 2 3\n", "TEST nan 1\n"}) {
    std::istringstream in(text);
    bool refused = false;
    try {
      read_models(in);
    } catch (const std::runtime_error&) {
      refused = true;
    }
    CHECK(refused);
  }
}
