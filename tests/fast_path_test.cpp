// Lets FastPath trade on the practice exchange, with everything in the real
// message formats. The feed and the order connection each have their own delay,
// so what the client knows arrives in any order. The connection also breaks at
// random places, with messages lost on the way in both directions. Afterwards
// both sides must agree on every share and cent.
#include <cmath>
#include <deque>
#include <iostream>
#include <sstream>

#include "check.hpp"
#include "orderbook/exchange_sim.hpp"
#include "orderbook/fast_path.hpp"
#include "orderbook/itch.hpp"
#include "orderbook/order_session.hpp"

using namespace orderbook;

namespace {

constexpr std::uint64_t kSecond = 1'000'000'000;

std::vector<StockFillModel> model() {
  StockFillModel m;
  m.symbol = "TEST";
  m.model.limits.fill(1000);
  m.model.weights[Signals::kImbalance] = 60;
  m.model.weights[FillModel::kBehind] = 5;
  return {m};
}

class Market {
 public:
  Market(const FastPath::Settings& settings, unsigned seed, int cut_one_in)
      : settings_(settings), random_(seed), cut_one_in_(cut_one_in),
        exchange_("TEST", "ann", "secret", seed), path_(settings, model()), session_(path_, "ann", "secret") {
    exchange_.publish = [this](std::span<const unsigned char> m) { feed_.emplace_back(m.begin(), m.end()); };
    exchange_.open(time_);
    connect();
  }

  void run(int steps) {
    for (int i = 0; i < steps; ++i) {
      time_ += random_() % 20'000'000;
      if (random_() % 3 == 0) exchange_.step(time_);
      if (random_() % 50 == 0) exchange_.heartbeat();
      if (cut_one_in_ && random_() % static_cast<unsigned>(cut_one_in_) == 0) cut();
      // Move some of what is under way.
      if (random_() % 2) read_feed(random_() % 4);
      if (random_() % 2) to_client(random_() % 200);
      if (random_() % 2) to_exchange(random_() % 200);
      session_.tick(time_);
      if (i % 200 == 0) check();
    }
  }

  // Lets everything arrive.
  void settle() {
    for (int i = 0; i < 100; ++i) {
      read_feed(1000);
      to_client(100'000);
      to_exchange(100'000);
    }
    CHECK(feed_.empty());
  }

  void check() {
    settle();
    CHECK(session_.state() == OrderSession::State::Ready);
    const RiskGate& risk = path_.risk();
    CHECK(risk.position(0) == exchange_.position());
    CHECK(std::abs(exchange_.position()) <= settings_.limits.position);
    CHECK(path_.open_orders() == exchange_.open_orders());
    for (const Side side : {Side::Buy, Side::Sell}) {
      const std::int64_t known = path_.ahead(0, side), real = exchange_.ahead(side);
      CHECK(known == real);
      if (known > 0) ++places_;
    }
    const auto bid = exchange_.book().best_bid(), ask = exchange_.book().best_ask();
    if (bid && ask) CHECK(risk.profit() == exchange_.cash() + exchange_.position() * ((*bid + *ask) / 2));
  }

  // After trading hours every order must go.
  void close() {
    time_ = 959 * 60 * kSecond;
    quiet_down();
    check();
    CHECK(path_.open_orders() == 0 && exchange_.open_orders() == 0);
    CHECK(path_.risk().open(0, Side::Buy) == 0 && path_.risk().open(0, Side::Sell) == 0);
  }

  // The client acts only when the feed moves, so let it move a few times.
  void quiet_down() {
    for (int i = 0; i < 20; ++i) {
      exchange_.step(time_);
      settle();
    }
  }

  // The exchange ends the day while older market data is still on its way. Nobody
  // would answer an order now, so it must not send any. Returns how many it sent.
  int orders_after_the_end() {
    settle();
    Bytes end;
    soup::packet(end, 'Z');
    session_.receive(end, time_);
    CHECK(session_.ended());
    const int before = sent_;
    for (int i = 0; i < 5'000; ++i) exchange_.step(time_ += 10'000'000);
    read_feed(feed_.size());
    return sent_ - before;
  }

  FastPath& path() { return path_; }
  int sent() const { return sent_; }
  const ExchangeSim& exchange() const { return exchange_; }
  int places() const { return places_; }
  int cuts() const { return cuts_; }

 private:
  void connect() {
    up_.clear();
    down_.clear();
    exchange_.connected();
    session_.connected(time_);
    collect();
  }
  // Some of what is under way still arrives, and the rest is lost.
  void cut() {
    ++cuts_;
    if (!up_.empty()) to_exchange(random_() % up_.size());
    if (!down_.empty()) to_client(random_() % down_.size());
    exchange_.disconnected();
    session_.lost();
    // The market goes on without the client.
    for (auto i = random_() % 20; i-- > 0;) exchange_.step(time_);
    connect();
  }
  void collect() {
    up_.insert(up_.end(), session_.output.begin(), session_.output.end());
    down_.insert(down_.end(), exchange_.output.begin(), exchange_.output.end());
    session_.output.clear();
    exchange_.output.clear();
  }
  static Bytes take(std::deque<unsigned char>& from, std::size_t bytes) {
    bytes = std::min(bytes, from.size());
    Bytes out(from.begin(), from.begin() + static_cast<std::ptrdiff_t>(bytes));
    from.erase(from.begin(), from.begin() + static_cast<std::ptrdiff_t>(bytes));
    return out;
  }
  void to_client(std::size_t bytes) {
    collect();
    session_.receive(take(down_, bytes), time_);
    collect();
  }
  void to_exchange(std::size_t bytes) {
    collect();
    exchange_.receive(take(up_, bytes), time_);
    CHECK(!exchange_.failed());
    collect();
  }
  void read_feed(std::size_t messages) {
    for (; messages > 0 && !feed_.empty(); --messages) {
      const Bytes m = std::move(feed_.front());
      feed_.pop_front();
      if (m[0] == 'R') {
        const auto event = decode_itch(m);
        CHECK(event && event->symbol == "TEST");
        path_.listen(event->locate, event->symbol);
        path_.listen(8, "OTHER");  // no model: must be ignored
        continue;
      }
      CHECK(m.size() == fast_itch::itch_size(m[0]));
      for (const OrderMessage& order : path_.message(m.data())) {
        session_.send(order, time_);
        ++sent_;
      }
      collect();
    }
  }

  FastPath::Settings settings_;
  std::mt19937_64 random_;
  int cut_one_in_;
  std::uint64_t time_ = 571 * 60 * kSecond;
  ExchangeSim exchange_;
  FastPath path_;
  OrderSession session_;
  std::deque<Bytes> feed_;
  std::deque<unsigned char> up_, down_;  // bytes under way to the exchange and back
  int places_ = 0, cuts_ = 0, sent_ = 0;
};

}  // namespace

int main() {
  FastPath::Settings settings;
  settings.margin = 10;
  std::int64_t traded = 0;
  int places = 0, cuts = 0;
  for (unsigned seed = 1; seed <= 20; ++seed) {
    Market market(settings, seed, seed % 2 ? 0 : 150);
    market.run(40'000);
    market.close();
    CHECK(!market.path().risk().stopped());
    for (const char type : {'O', 'U', 'X'}) CHECK(market.exchange().count(type) > 10);
    traded += market.exchange().traded();
    places += market.places();
    cuts += market.cuts();
  }
  CHECK(traded > 50'000 && places > 500 && cuts > 1'000);

  {
    Market market(settings, 1, 0);
    market.run(5'000);
    CHECK(market.sent() > 10);
    CHECK(market.orders_after_the_end() == 0);
  }

  // With a small loss limit it must stop, and then take its orders away.
  settings.limits.loss = 5'0000;
  int stopped = 0;
  for (unsigned seed = 1; seed <= 10; ++seed) {
    Market market(settings, seed, 300);
    market.run(40'000);
    if (!market.path().risk().stopped()) continue;
    ++stopped;
    market.quiet_down();
    market.check();
    const auto before = market.exchange().traded();
    CHECK(market.exchange().open_orders() == 0);
    market.run(2'000);
    CHECK(market.exchange().traded() == before);
  }
  CHECK(stopped > 0);

  // A wrong password is refused, and not tried again.
  {
    ExchangeSim exchange("TEST", "ann", "secret", 1);
    FastPath path(settings, model());
    OrderSession session(path, "ann", "guess");
    session.connected(0);
    exchange.connected();
    exchange.receive(session.output, 0);
    session.receive(exchange.output, 0);
    CHECK(exchange.failed() && session.refused() && !session.tick(0));
  }

  // Bad model files are refused.
  for (const char* text : {"TEST 1 2 3\n", "TEST nan 1\n"}) {
    std::istringstream in(text);
    bool refused = false;
    try {
      read_fill_models(in);
    } catch (const std::runtime_error&) {
      refused = true;
    }
    CHECK(refused);
  }
}
