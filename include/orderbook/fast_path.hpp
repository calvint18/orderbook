#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <istream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "orderbook/fill_model.hpp"
#include "orderbook/risk.hpp"
#include "orderbook/signals.hpp"

namespace orderbook {

// Predicts how far a stock's middle price will move, as a weighted sum of its
// signals. research/train.py finds the weights.
struct Model {
  std::array<float, Signals::kCount> weights{};
  std::array<float, Signals::kCount> limits{};  // signals are cut off here
  float predict(const Signals::Values& v) const {
    float sum = 0;
    for (std::size_t i = 0; i < v.size(); ++i) {
      sum += weights[i] * std::min(std::max(v[i], -limits[i]), limits[i]);
    }
    return sum;
  }
};

struct StockModel {
  std::string symbol;
  Model model;
};
// One line for each stock: symbol, then a weight and a limit for each signal.
// Throws std::runtime_error if the file is not valid.
std::vector<StockModel> read_models(std::istream& in);

struct StockFillModel {
  std::string symbol;
  FillModel model;
};
// The same for research/fill_models.txt.
std::vector<StockFillModel> read_fill_models(std::istream& in);

// A message to the exchange, laid out like Enter Order, Replace Order and Cancel
// Order in Nasdaq's OUCH 5.0.
struct OrderMessage {
  std::array<unsigned char, 47> bytes{};
  std::size_t size = 0;

  char type() const { return static_cast<char>(bytes[0]); }
  void enter(std::uint32_t reference, Side side, const std::array<char, 8>& symbol, Quantity shares,
             Price price) {
    bytes[0] = 'O';
    put(1, reference);
    bytes[5] = side == Side::Buy ? 'B' : 'S';
    put(6, shares);
    std::memcpy(&bytes[10], symbol.data(), 8);
    put(18, static_cast<std::uint64_t>(price));
    std::memcpy(&bytes[26], "0YPNN              ", 19);  // for the day, displayed, own account
    bytes[45] = 0;
    bytes[46] = 0;
    size = 47;
  }
  void replace(std::uint32_t old, std::uint32_t reference, Quantity shares, Price price) {
    bytes[0] = 'U';
    put(1, old);
    put(5, reference);
    put(9, shares);
    put(13, static_cast<std::uint64_t>(price));
    std::memcpy(&bytes[21], "0YN              ", 17);
    bytes[38] = 0;
    bytes[39] = 0;
    size = 40;
  }
  void cancel(std::uint32_t reference) {
    bytes[0] = 'X';
    put(1, reference);
    put(5, std::uint32_t{0});  // leave nothing open
    size = 9;
  }

 private:
  template <class T>
  void put(std::size_t at, T value) {
    // Swapping bytes undoes itself, so load() also converts for sending.
    value = fast_itch::load<T>(reinterpret_cast<const unsigned char*>(&value));
    std::memcpy(&bytes[at], &value, sizeof value);
  }
};

// Everything between a market data message and an order: the book, the signals,
// the strategy, the risk checks and the message to send.
//
// The strategy is the one of queue_backtest. It keeps an order at the best bid
// while a fill there would be worth having, given the order's place in the queue,
// and the same at the best ask. It finds its own orders in the feed, so it knows
// that place exactly.
class FastPath {
 public:
  struct Settings {
    // What a fill must be worth for a new order, in 1/10000 dollar a share after the
    // rebate. An order stays until that falls below half.
    float margin = 20;
    // How much more it must be worth when the position is at its limit on that side,
    // and less if it brings the position back.
    float lean = 40;
    float rebate = 20;
    Quantity shares = 100;
    std::int64_t position = 500;  // no buying or selling beyond this
    RiskGate::Limits limits;
  };

  FastPath(const Settings& settings, const std::vector<StockFillModel>& models);

  // Starts following a stock, if there is a model for it.
  void listen(std::uint16_t locate, const std::string& symbol);

  // Returns the messages to send, at most one for each side. They stay valid
  // until the next call. The message must have the size that
  // fast_itch::itch_size() gives.
  std::span<const OrderMessage> message(const unsigned char* m) {
    const std::uint16_t number = index_[fast_itch::locate(m)];
    if (number == 0) return {};
    const std::size_t stock = number - 1u;
    Stock& s = stocks_[stock];
    const std::uint64_t time = fast_itch::time(m);
    const auto update = fast_itch::apply(s.book, m);
    follow(s, m, update);
    s.signals.update(time, s.book, update);
    const bool valid = s.signals.valid();
    const Price bid = s.signals.bid().price, ask = s.signals.ask().price;
    if (valid) risk_.quote(stock, (bid + ask) / 2, time);
    bool wanted[2] = {};
    if (valid && time >= kFrom && time < kTo && !risk_.stopped()) [[likely]] {
      const auto spy = spy_ ? stocks_[spy_ - 1u].signals.moves(time) : Signals::Three{};
      const auto qqq = qqq_ ? stocks_[qqq_ - 1u].signals.moves(time) : Signals::Three{};
      const auto values = s.signals.values(time, s.book, spy, qqq);
      const auto spread = static_cast<float>(ask - bid);
      ++predictions_;
      for (const int side : {0, 1}) {
        const Working& w = s.working[side];
        const Price best = side == 0 ? bid : ask;
        const bool resting = w.price == best;
        const auto there = static_cast<std::int64_t>(s.book.shares_at(static_cast<Side>(side), best));
        const std::int64_t ahead = resting && !w.busy ? std::min(w.ahead, there) : there;
        const std::int64_t behind = std::max<std::int64_t>(there - ahead - (w.shown ? w.left : 0), 0);
        const float worth = settings_.rebate +
            s.model.worth(FillModel::values(values, static_cast<Side>(side), spread, 0,
                                            static_cast<float>(ahead), static_cast<float>(behind)));
        const std::int64_t held = side == 0 ? risk_.position(stock) : -risk_.position(stock);
        const float needed = (resting ? settings_.margin / 2 : settings_.margin) +
            settings_.lean * static_cast<float>(held) / static_cast<float>(settings_.position);
        wanted[side] = worth > needed && held + settings_.shares <= settings_.position;
      }
    }
    if (paused_ || late_) return {};
    std::size_t count = 0;
    for (const int side : {0, 1}) {
      Working& w = s.working[side];
      const Price price = wanted[side] ? (side == 0 ? bid : ask) : 0;
      if (price == w.price || w.busy) [[likely]] continue;
      count += change(stock, s, static_cast<Side>(side), price, time, out_[count]);
    }
    return {out_.data(), count};
  }

  // What the exchange says about an order: that it is on the book, that some of
  // it traded, or that what was left is gone. `reference` is from its message,
  // and `id` is the order's number in the feed.
  void accepted(std::uint32_t reference, OrderId id);
  void filled(std::uint32_t reference, Price price, Quantity shares, std::int64_t fee);
  void closed(std::uint32_t reference);

  // While paused it follows the market but sends nothing, not even cancels.
  void pause() { paused_ = true; }
  void resume() { paused_ = false; }
  // Likewise while the market data is known to be old.
  void set_late(bool late) { late_ = late; }
  std::vector<std::uint32_t> open_references() const;

  RiskGate& risk() { return risk_; }
  std::uint64_t traded() const { return traded_; }  // shares
  std::uint64_t refused() const { return refused_; }
  std::uint64_t predictions() const { return predictions_; }
  std::size_t open_orders() const { return orders_.size(); }
  // Shares ahead of the order on this side, or -1 if there is none in the feed.
  std::int64_t ahead(std::size_t stock, Side side) const {
    const Working& w = stocks_[stock].working[static_cast<int>(side)];
    return w.shown && w.price != 0 ? w.ahead : -1;
  }

 private:
  static constexpr std::uint64_t kMinute = 60'000'000'000;
  static constexpr std::uint64_t kFrom = (9 * 60 + 31) * kMinute, kTo = (15 * 60 + 59) * kMinute;

  // The one order that the strategy has, or has asked for, on a side.
  struct Working {
    Price price = 0;  // 0 for none
    std::uint32_t reference = 0;
    bool busy = false;  // a message is on its way; wait for the answer
    OrderId id = 0;     // in the feed, once accepted
    std::int64_t left = 0;
    std::int64_t ahead = 0;
    bool shown = false;  // the feed has it
    // Orders in the feed that could be this one, until `id` is known.
    struct Maybe {
      OrderId id;
      std::int64_t ahead;
    };
    std::vector<Maybe> maybe;
  };
  static void reset(Working& w) {
    auto maybe = std::move(w.maybe);  // keeps its memory
    maybe.clear();
    w = {};
    w.maybe = std::move(maybe);
  }
  struct Stock {
    FeedBook book;
    Signals signals;
    FillModel model;
    std::array<char, 8> symbol{};
    Working working[2];
  };
  struct Sent {
    std::uint32_t stock;
    Side side;
    Quantity left;
  };

  // Keeps the places in the queue up to date.
  void follow(Stock& s, const unsigned char* m, const fast_itch::Update& update) {
    for (Working& w : s.working) {
      if (w.price == 0) [[likely]] continue;
      const Side side = &w == s.working ? Side::Buy : Side::Sell;
      if (const auto& gone = update.removed; gone.known && gone.side == side && gone.price == w.price) {
        const OrderId id = fast_itch::id(m);
        if (w.shown && id < w.id) w.ahead = std::max<std::int64_t>(w.ahead + gone.shares, 0);
        for (auto& maybe : w.maybe) {
          if (id < maybe.id) maybe.ahead += gone.shares;
        }
      }
      if (const auto& added = update.added; added.known && added.side == side && added.price == w.price && !w.shown) {
        const OrderId id = m[0] == 'U' ? fast_itch::load<std::uint64_t>(m + 19) : fast_itch::id(m);
        const auto before = static_cast<std::int64_t>(s.book.shares_at(side, w.price)) - added.shares;
        if (id == w.id) {
          w.ahead = before;
          w.shown = true;
        } else if (w.id == 0 && added.shares == settings_.shares) {
          w.maybe.push_back({id, before});
        }
      }
    }
  }
  std::size_t change(std::size_t stock, Stock& s, Side side, Price price, std::uint64_t time,
                     OrderMessage& out);

  Settings settings_;
  std::vector<StockFillModel> models_;
  std::vector<Stock> stocks_;
  std::vector<std::uint16_t> index_ = std::vector<std::uint16_t>(1 << 16);  // 0 means not followed
  std::uint16_t spy_ = 0, qqq_ = 0;  // likewise
  RiskGate risk_;
  std::array<OrderMessage, 2> out_;
  std::unordered_map<std::uint32_t, Sent> orders_;  // that may still trade
  std::uint32_t reference_ = 0;
  std::uint64_t refused_ = 0, predictions_ = 0, traded_ = 0;
  bool paused_ = false, late_ = false;
};

}  // namespace orderbook
