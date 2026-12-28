// Trades a real day on the predictions of a model, in many variations at once:
//   signal_backtest <day.itch> <models.txt> <latency in us>
//
// "make" keeps orders at the best prices like itch_backtest, with their real
// place in the queue, but has a bid only while the model does not expect the price
// to fall, and an ask only while it does not expect it to rise. The threshold is
// a share of half the spread: "make 0.2" bids while the predicted move is above
// 0.2 half spreads, and pulls the bid when it is below 0. "make all" ignores the
// model. "take" crosses the spread when the predicted move is worth more than
// the threshold times the cost, and leaves again when the prediction turns.
//
// One line for each stock and variation: symbol, kind, threshold, shares traded,
// then profit before fees, fees, and profit after them, in dollars.
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>

#include "orderbook/backtest.hpp"
#include "orderbook/fast_path.hpp"
#include "orderbook/itch.hpp"

using namespace orderbook;

namespace {

// Usual prices at Nasdaq for a member without volume discounts, per share in
// 1/10000 dollar.
constexpr std::int64_t kTakeFee = 30, kMakeRebate = 20;
constexpr float kPull = 0.2f;  // in half spreads
constexpr float kMake[] = {-0.4f, -0.2f, 0.f, 0.2f, 0.4f, 0.6f, 0.8f, 1.f, 1.5f};
constexpr float kTake[] = {0.5f, 0.75f, 1.f, 1.5f};

// Buys and sells against displayed orders only, if they are still there when
// the order arrives. Holds at most one order's worth of shares.
class Taker {
 public:
  Taker(float threshold, std::uint64_t latency) : threshold_(threshold), latency_(latency) {}

  // Sends orders with the quotes that it sees, which must be the latest ones.
  void quote(std::uint64_t time, const FeedBook::Quote& bid, const FeedBook::Quote& ask, float move) {
    bid_ = bid;
    ask_ = ask;
    if (sent_) return;
    const float cost = static_cast<float>(ask.price - bid.price) * 0.5f + static_cast<float>(kTakeFee);
    const float needed = threshold_ * cost;
    int wanted = position_ == 0 ? 0 : position_ > 0 ? 1 : -1;
    if (move > needed) wanted = 1;
    else if (move < -needed) wanted = -1;
    else if (static_cast<float>(wanted) * move < 0) wanted = 0;
    const std::int64_t change = wanted * kSize - position_;
    if (change == 0) return;
    sent_ = Sent{time + latency_, change, change > 0 ? ask.price : bid.price};
  }

  // Call before the quotes change.
  void arrive(std::uint64_t time) {
    if (!sent_ || time < sent_->at) return;
    const bool buys = sent_->shares > 0;
    const auto& quote = buys ? ask_ : bid_;
    const bool there = buys ? quote.price <= sent_->limit : quote.price >= sent_->limit;
    if (there) {
      const auto filled = std::min<std::int64_t>(std::abs(sent_->shares), static_cast<std::int64_t>(quote.shares));
      trade(buys ? filled : -filled, quote.price);
    }
    sent_.reset();
  }

  void finish() {
    if (position_ != 0) trade(-position_, position_ > 0 ? bid_.price : ask_.price);
  }
  std::int64_t shares = 0, cash = 0;

 private:
  static constexpr std::int64_t kSize = 100;
  struct Sent {
    std::uint64_t at;
    std::int64_t shares;
    Price limit;
  };
  void trade(std::int64_t change, Price price) {
    position_ += change;
    cash -= change * price;
    shares += std::abs(change);
  }
  float threshold_;
  std::uint64_t latency_;
  FeedBook::Quote bid_, ask_;
  std::optional<Sent> sent_;
  std::int64_t position_ = 0;
};

struct Maker {
  float threshold;
  QuoteBacktest test;
  bool on[2] = {};
};

struct Stock {
  std::string symbol;
  Model model;
  FeedBook book;
  Signals signals;
  std::vector<Maker> makers;
  std::vector<Taker> takers;
};

void print(const std::string& symbol, const char* kind, const std::string& threshold,
           std::int64_t shares, double before, double fees) {
  std::cout << symbol << ' ' << kind << ' ' << threshold << ' ' << shares << ' ' << before << ' '
            << fees << ' ' << before - fees << '\n';
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 4) {
    std::cerr << "usage: signal_backtest <day.itch> <models.txt> <latency in us>\n";
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary), model_file(argv[2]);
  if (!in || !model_file) {
    std::cerr << "cannot open the files\n";
    return 1;
  }
  const auto models = read_models(model_file);
  QuoteBacktest::Settings settings;
  settings.latency = static_cast<std::uint64_t>(std::stod(argv[3]) * 1000);

  ItchReplay replay;
  std::vector<std::unique_ptr<Stock>> stocks(1 << 16);
  Stock* spy = nullptr;
  Stock* qqq = nullptr;
  const bool complete = read_itch(in, [&](std::span<const unsigned char> bytes) {
    const auto event = decode_itch(bytes);
    if (!event || event->type == 0 || event->type == 'H') return;
    if (event->type == 'R') {
      replay.apply(*event);
      for (const StockModel& m : models) {
        if (m.symbol != event->symbol) continue;
        auto& s = stocks[event->locate] = std::make_unique<Stock>();
        s->symbol = m.symbol;
        s->model = m.model;
        s->makers.push_back({-INFINITY, QuoteBacktest(settings)});
        for (const float k : kMake) s->makers.push_back({k, QuoteBacktest(settings)});
        for (const float k : kTake) s->takers.emplace_back(k, settings.latency);
        if (m.symbol == "SPY") spy = s.get();
        if (m.symbol == "QQQ") qqq = s.get();
      }
      return;
    }
    Stock* s = stocks[event->locate].get();
    if (!s) return;
    const bool open = event->regular_hours();
    const OrderBook& real = replay.stocks()[event->locate].book;
    if (open) {
      for (Maker& m : s->makers) m.test.before(*event, real);
      for (Taker& t : s->takers) t.arrive(event->time);
    }
    replay.apply(*event);
    s->signals.update(event->time, s->book, fast_itch::apply(s->book, bytes.data()));
    const bool valid = s->signals.valid();
    if (open && valid) {
      const float move = s->model.predict(s->signals.values(
          event->time, s->book, spy ? spy->signals.moves(event->time) : Signals::Three{},
          qqq ? qqq->signals.moves(event->time) : Signals::Three{}));
      const auto &bid = s->signals.bid(), &ask = s->signals.ask();
      const float half = static_cast<float>(ask.price - bid.price) * 0.5f;
      for (Maker& m : s->makers) {
        for (const Side side : {Side::Buy, Side::Sell}) {
          bool& on = m.on[static_cast<int>(side)];
          const float good = side == Side::Buy ? move : -move;
          on = good >= (on ? m.threshold - kPull : m.threshold) * half;
          m.test.allow(side, on);
        }
      }
      for (Taker& t : s->takers) t.quote(event->time, bid, ask, move);
    }
    for (Maker& m : s->makers) m.test.after(*event, real);
  });

  std::cout << std::fixed << std::setprecision(2);
  const auto name = [](float k) {
    std::ostringstream out;
    out << k;
    return out.str();
  };
  for (const auto& s : stocks) {
    if (!s) continue;
    for (Maker& m : s->makers) {
      m.test.finish();
      const auto& r = m.test.stats();
      const auto shares = static_cast<std::int64_t>(r.shares);
      print(s->symbol, "make", std::isinf(m.threshold) ? "all" : name(m.threshold), shares + r.closed,
            static_cast<double>(r.profit) / 20'000,
            static_cast<double>(r.closed * kTakeFee - shares * kMakeRebate) / 10'000);
    }
    for (std::size_t i = 0; i < s->takers.size(); ++i) {
      Taker& t = s->takers[i];
      t.finish();
      print(s->symbol, "take", name(kTake[i]), t.shares, static_cast<double>(t.cash) / 10'000,
            static_cast<double>(t.shares * kTakeFee) / 10'000);
    }
  }
  return complete ? 0 : 1;
}
