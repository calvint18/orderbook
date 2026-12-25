// Trades a real day with orders that keep their place in the queue.
//   queue_backtest <day.itch> <latency in us> <models.txt> [until]
//   queue_backtest <day.itch> <latency in us> --record <folder> [until]
//
// The first form tries many variations: an order is sent when a fill at its
// place is expected to earn more than the margin, in 1/10000 dollar a share after
// the rebate, and cancelled when that falls below half of it. "all" quotes
// always. One line for each stock and variation: symbol, position, lean, margin,
// shares, then profit before fees, fees, and profit after them, in dollars.
//
// The second form saves every fill of "all", without a position limit, for
// research/fills.py: what was known one latency before the fill, and the middle
// price at several times after it. `until` is when trading ends, in minutes after
// midnight (959, or 779 on a half day).
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>

#include "orderbook/fast_path.hpp"
#include "orderbook/itch.hpp"
#include "orderbook/queue_backtest.hpp"

using namespace orderbook;

namespace {

// The most shares to hold, the margin, and how much more an order must earn when
// the position is already at its limit on that side. An order that brings the
// position back to zero may earn that much less.
struct Variation {
  std::int64_t position;
  float margin, lean;
};
constexpr float kMargins[] = {-INFINITY, 10, 20, 30, 40};
constexpr std::int64_t kPositions[] = {100, 500};
constexpr float kLeans[] = {0, 20, 40, 80};
constexpr std::int64_t kTakeFee = 30, kMakeRebate = 20;
constexpr std::uint64_t kSecond = 1'000'000'000, kMinute = 60 * kSecond;
constexpr std::uint64_t kLater[] = {kSecond, 10 * kSecond, 60 * kSecond};

struct Snapshot {
  std::uint64_t time;
  Signals::Values signals;
  Price bid, ask;
  // Shares ahead and behind of each order that was there.
  struct Place { Side side; Price price; float ahead, behind; };
  std::vector<Place> places;
};
struct Row {
  FillModel::Values values;
  float sign, price, shares, second;
  float mid[3];
};

struct Stock {
  std::string symbol;
  FillModel model;
  FeedBook book;
  Signals signals;
  std::vector<QueueBacktest> tests;
  std::vector<Variation> variations;
  std::deque<Snapshot> history;
  std::vector<Row> rows;
  std::vector<std::uint64_t> times;  // of each row
  std::size_t settled[3] = {};       // rows whose later price is known
};

}  // namespace

int main(int argc, char** argv) {
  const bool record = argc > 4 && std::string(argv[3]) == "--record";
  if (argc < 4) {
    std::cerr << "usage: queue_backtest <day.itch> <latency in us> <models.txt | --record folder> [until]\n";
    return 2;
  }
  const char* until = argc > (record ? 5 : 4) ? argv[record ? 5 : 4] : "959";
  const std::uint64_t from = 571 * kMinute, to = std::stoull(until) * kMinute;
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    std::cerr << "cannot open " << argv[1] << '\n';
    return 1;
  }
  std::vector<StockFillModel> models;
  if (!record) {
    std::ifstream file(argv[3]);
    models = read_fill_models(file);
  }
  QueueBacktest::Settings settings;
  settings.latency = static_cast<std::uint64_t>(std::stod(argv[2]) * 1000);
  settings.levels = 1;

  std::vector<std::unique_ptr<Stock>> stocks(1 << 16);
  Stock* spy = nullptr;
  Stock* qqq = nullptr;
  const bool complete = read_itch(in, [&](std::span<const unsigned char> bytes) {
    if (bytes.size() < 11) return;
    const unsigned char* m = bytes.data();
    if (m[0] == 'R') {
      const auto event = decode_itch(bytes);
      if (!event) return;
      auto s = std::make_unique<Stock>();
      s->symbol = event->symbol;
      bool found = record;
      for (const auto& [symbol, model] : models) {
        if (symbol == s->symbol) s->model = model, found = true;
      }
      if (!found) return;
      const auto add = [&](const Variation& v) {
        settings.position = v.position;
        s->variations.push_back(v);
        s->tests.emplace_back(settings);
      };
      if (record) {
        settings.levels = 3;
        add({1'000'000'000, -INFINITY, 0});
      } else {
        for (const std::int64_t position : kPositions) {
          for (const float lean : kLeans) {
            for (const float margin : kMargins) {
              if (!std::isinf(margin) || lean == 0) add({position, margin, lean});
            }
          }
        }
      }
      if (s->symbol == "SPY") spy = s.get();
      if (s->symbol == "QQQ") qqq = s.get();
      stocks[event->locate] = std::move(s);
      return;
    }
    if (bytes.size() != fast_itch::itch_size(m[0])) return;
    Stock* s = stocks[fast_itch::locate(m)].get();
    if (!s) return;
    const std::uint64_t time = fast_itch::time(m);
    const bool open = time >= from && time < to;
    const float before = s->signals.valid() ? s->signals.mid() : 0;

    if (record && before > 0) {  // the price that stood until now
      for (int k = 0; k < 3; ++k) {
        for (std::size_t& i = s->settled[k]; i < s->rows.size() && s->times[i] + kLater[k] <= time; ++i) {
          s->rows[i].mid[k] = before;
        }
      }
    }
    if (open) for (QueueBacktest& t : s->tests) t.arrive(time, s->book);
    const auto update = fast_itch::apply(s->book, m);
    for (QueueBacktest& t : s->tests) {
      t.happened(m, update, [&](const QueueBacktest::Order&, const QueueBacktest::Fill& f) {
        if (!record) return;
        // The latest snapshot from which a cancel would still have been in time.
        const Snapshot* seen = nullptr;
        for (const Snapshot& h : s->history) {
          if (h.time + settings.latency <= time) seen = &h;
        }
        if (!seen) return;
        for (const Snapshot::Place& p : seen->places) {
          if (p.side != f.side || p.price != f.price) continue;
          const Price best = f.side == Side::Buy ? seen->bid : seen->ask;
          const float row_sign = f.side == Side::Buy ? 1.f : -1.f;
          Row row;
          row.values = FillModel::values(seen->signals, f.side, static_cast<float>(seen->ask - seen->bid),
                                         row_sign * static_cast<float>(best - f.price) / 100, p.ahead, p.behind);
          row.sign = row_sign;
          row.price = static_cast<float>(f.price);
          row.shares = static_cast<float>(f.shares);
          row.second = static_cast<float>(time / kSecond);
          for (float& mid : row.mid) mid = 0;
          s->rows.push_back(row);
          s->times.push_back(time);
        }
      });
    }
    s->signals.update(time, s->book, update);
    if (!open) {
      if (time >= to && s->signals.valid()) {
        for (QueueBacktest& t : s->tests) t.finish(s->signals.bid().price, s->signals.ask().price);
      }
      return;
    }
    if (!s->signals.valid()) return;
    const auto values = s->signals.values(time, s->book, spy ? spy->signals.moves(time) : Signals::Three{},
                                          qqq ? qqq->signals.moves(time) : Signals::Three{});
    const Price bid = s->signals.bid().price, ask = s->signals.ask().price;
    const auto spread = static_cast<float>(ask - bid);
    for (std::size_t i = 0; i < s->tests.size(); ++i) {
      const Variation& v = s->variations[i];
      const float held = static_cast<float>(s->tests[i].position()) / static_cast<float>(v.position);
      s->tests[i].quote(time, s->book, bid, ask,
                        [&](Side side, Price price, std::int64_t ahead, std::int64_t behind, bool resting) {
                          if (std::isinf(v.margin)) return true;
                          const Price best = side == Side::Buy ? bid : ask;
                          const float sign = side == Side::Buy ? 1.f : -1.f;
                          const float worth = static_cast<float>(kMakeRebate) +
                              s->model.worth(FillModel::values(
                                  values, side, spread, sign * static_cast<float>(best - price) / 100,
                                  static_cast<float>(ahead), static_cast<float>(behind)));
                          return worth > (resting ? v.margin / 2 : v.margin) + sign * held * v.lean;
                        });
    }
    if (record) {
      Snapshot now{time, values, bid, ask, {}};
      for (const auto& o : s->tests[0].orders()) {
        const auto there = static_cast<std::int64_t>(s->book.shares_at(o.side, o.price));
        const std::int64_t ahead = o.live ? std::min(o.ahead, there) : there;
        now.places.push_back({o.side, o.price, static_cast<float>(ahead), static_cast<float>(there - ahead)});
      }
      s->history.push_back(std::move(now));
      while (s->history.size() > 1 && s->history[1].time + settings.latency <= time) s->history.pop_front();
    }
  });

  std::cout << std::fixed << std::setprecision(2);
  for (auto& s : stocks) {
    if (!s) continue;
    if (record) {
      const float last = s->signals.mid();
      for (int k = 0; k < 3; ++k) {
        for (std::size_t i = s->settled[k]; i < s->rows.size(); ++i) s->rows[i].mid[k] = last;
      }
      std::filesystem::create_directories(argv[4]);
      std::ofstream out(std::string(argv[4]) + "/" + s->symbol + ".f32", std::ios::binary);
      out.write(reinterpret_cast<const char*>(s->rows.data()),
                static_cast<std::streamsize>(s->rows.size() * sizeof(Row)));
    }
    for (std::size_t i = 0; i < s->tests.size(); ++i) {
      QueueBacktest& t = s->tests[i];
      if (s->signals.valid()) t.finish(s->signals.bid().price, s->signals.ask().price);
      const double cash = static_cast<double>(t.cash()) / 10'000;
      const double fees = static_cast<double>(t.closed() * kTakeFee - t.shares() * kMakeRebate) / 10'000;
      const Variation& v = s->variations[i];
      std::cout << s->symbol << ' ' << v.position << ' ' << static_cast<int>(v.lean) << ' ';
      if (std::isinf(v.margin)) std::cout << "all";
      else std::cout << static_cast<int>(v.margin);
      std::cout << ' ' << t.shares() + t.closed() << ' ' << cash << ' ' << fees << ' ' << cash - fees << '\n';
    }
  }
  return complete ? 0 : 1;
}
