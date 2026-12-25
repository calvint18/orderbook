#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <istream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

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
// the prediction, the strategy, the risk checks and the message to send.
//
// The strategy is "make" of signal_backtest. It keeps an order at the best bid
// while the predicted move is good enough for one, and the same at the best ask.
class FastPath {
 public:
  struct Settings {
    float threshold = 0.8f;  // predicted move that an order needs, in half spreads
    float pull = 0.2f;       // ... and how far it may fall below that before the order goes
    Quantity shares = 100;
    std::int64_t position = 500;  // no buying or selling beyond this
    RiskGate::Limits limits;
  };

  FastPath(const Settings& settings, const std::vector<StockModel>& models);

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
    s.signals.update(time, s.book, fast_itch::apply(s.book, m));
    const bool valid = s.signals.valid();
    const Price bid = s.signals.bid().price, ask = s.signals.ask().price;
    if (valid) risk_.quote(stock, (bid + ask) / 2, time);
    bool wanted[2] = {};
    if (valid && time >= kFrom && time < kTo && !risk_.stopped()) [[likely]] {
      const auto spy = spy_ ? stocks_[spy_ - 1u].signals.moves(time) : Signals::Three{};
      const auto qqq = qqq_ ? stocks_[qqq_ - 1u].signals.moves(time) : Signals::Three{};
      const float move = s.model.predict(s.signals.values(time, s.book, spy, qqq));
      const float half = static_cast<float>(ask - bid) * 0.5f;
      ++predictions_;
      for (const int side : {0, 1}) {
        const float needed = settings_.threshold - (s.on[side] ? settings_.pull : 0);
        s.on[side] = (side == 0 ? move : -move) >= needed * half;
        const std::int64_t held = side == 0 ? risk_.position(stock) : -risk_.position(stock);
        wanted[side] = s.on[side] && held + settings_.shares <= settings_.position;
      }
    }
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
  // it traded, or that what was left is gone. `reference` is from its message.
  void accepted(std::uint32_t reference);
  void filled(std::uint32_t reference, Price price, Quantity shares, std::int64_t fee);
  void closed(std::uint32_t reference);

  RiskGate& risk() { return risk_; }
  std::uint64_t refused() const { return refused_; }
  std::uint64_t predictions() const { return predictions_; }
  std::size_t open_orders() const { return orders_.size(); }

 private:
  static constexpr std::uint64_t kMinute = 60'000'000'000;
  static constexpr std::uint64_t kFrom = (9 * 60 + 31) * kMinute, kTo = (15 * 60 + 59) * kMinute;

  // The one order that the strategy has, or has asked for, on a side.
  struct Working {
    Price price = 0;  // 0 for none
    std::uint32_t reference = 0;
    bool busy = false;  // a message is on its way; wait for the answer
  };
  struct Stock {
    FeedBook book;
    Signals signals;
    Model model;
    std::array<char, 8> symbol{};
    bool on[2] = {};
    Working working[2];
  };
  struct Sent {
    std::uint32_t stock;
    Side side;
    Quantity left;
  };

  std::size_t change(std::size_t stock, Stock& s, Side side, Price price, std::uint64_t time,
                     OrderMessage& out);

  Settings settings_;
  std::vector<StockModel> models_;
  std::vector<Stock> stocks_;
  std::vector<std::uint16_t> index_ = std::vector<std::uint16_t>(1 << 16);  // 0 means not followed
  std::uint16_t spy_ = 0, qqq_ = 0;  // likewise
  RiskGate risk_;
  std::array<OrderMessage, 2> out_;
  std::unordered_map<std::uint32_t, Sent> orders_;  // that may still trade
  std::uint32_t reference_ = 0;
  std::uint64_t refused_ = 0, predictions_ = 0;
};

}  // namespace orderbook
