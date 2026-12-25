#pragma once

#include <array>
#include <cstdint>

#include "orderbook/fast_itch.hpp"

namespace orderbook {

// Numbers that may say where a stock's price goes next, kept up to date with
// every message. The research and the trading use this same code, so a model
// sees exactly what it was trained on.
//
// "Recent" means an average in which old events fade out. Prices are in ITCH
// units of 1/10000 dollar.
class Signals {
 public:
  enum Feature {
    kImbalance,       // shares at the best bid against the best ask, -1 to 1
    kDepth,           // the same for the five best prices, nearest weighted most
    kLean,            // imbalance times half the spread
    kFlowFast, kFlowMid, kFlowSlow,     // recent change of the best quotes
    kTradeFast, kTradeMid, kTradeSlow,  // recent shares bought less shares sold
    kMoveFast, kMoveMid, kMoveSlow,     // price against its recent average
    kSpyFast, kSpyMid, kSpySlow,        // the same for the whole market, as a
    kQqqFast, kQqqMid, kQqqSlow,        // ... move of this stock's price
    kCount
  };
  using Values = std::array<float, kCount>;
  using Three = std::array<float, 3>;
  static constexpr Three kFade{0.25e9f, 2e9f, 15e9f};      // ns
  static constexpr Three kMoveFade{1e9f, 10e9f, 60e9f};

  explicit Signals(Price tick = 100) : tick_(tick) {}

  // Call after each message has been applied to the book.
  void update(std::uint64_t time, const FeedBook& book, const fast_itch::Update& event) {
    if (event.trade && event.removed.known) {
      fade(time);
      // Shares leave the ask when someone buys.
      const auto bought = static_cast<float>(event.removed.side == Side::Sell
                                                 ? -event.removed.shares : event.removed.shares);
      for (float& f : trades_) f += bought;
    }
    const auto bid = book.best(Side::Buy), ask = book.best(Side::Sell);
    if (bid.price == bid_.price && bid.shares == bid_.shares && ask.price == ask_.price &&
        ask.shares == ask_.shares) {
      return;
    }
    fade(time);
    if (valid()) {
      // Order flow imbalance (Cont, Kukanov and Stoikov 2014).
      float flow = 0;
      if (bid.price >= bid_.price) flow += static_cast<float>(bid.shares);
      if (bid.price <= bid_.price) flow -= static_cast<float>(bid_.shares);
      if (ask.price <= ask_.price) flow -= static_cast<float>(ask.shares);
      if (ask.price >= ask_.price) flow += static_cast<float>(ask_.shares);
      for (float& f : flow_) f += flow;
    }
    bid_ = bid;
    ask_ = ask;
    if (!valid()) return;
    const float mid = this->mid();
    if (!started_) {
      average_.fill(mid);
      size_ = shares_now();
      started_ = true;
    }
  }

  // Both quotes are there, and the bid is below the ask.
  bool valid() const { return bid_.shares && ask_.shares && bid_.price < ask_.price; }
  const FeedBook::Quote& bid() const { return bid_; }
  const FeedBook::Quote& ask() const { return ask_; }
  float mid() const { return static_cast<float>(bid_.price + ask_.price) * 0.5f; }

  // Price against its recent averages, as a fraction. Brings itself up to date.
  Three moves(std::uint64_t time) {
    fade(time);
    Three out{};
    if (!started_ || !valid()) return out;
    for (std::size_t i = 0; i < 3; ++i) out[i] = (mid() - average_[i]) / average_[i];
    return out;
  }

  Values values(std::uint64_t time, const FeedBook& book, const Three& spy, const Three& qqq) {
    Values v{};
    const Three own = moves(time);
    if (!started_ || !valid()) return v;
    const auto b = static_cast<float>(bid_.shares), a = static_cast<float>(ask_.shares);
    v[kImbalance] = (b - a) / (b + a);
    float deep_bid = 0, deep_ask = 0;
    for (int i = 0; i < 5; ++i) {
      const auto weight = static_cast<float>(5 - i);
      if (bid_.price >= i * tick_) {
        deep_bid += weight * static_cast<float>(book.shares_at(Side::Buy, bid_.price - i * tick_));
      }
      deep_ask += weight * static_cast<float>(book.shares_at(Side::Sell, ask_.price + i * tick_));
    }
    v[kDepth] = (deep_bid - deep_ask) / (deep_bid + deep_ask);
    v[kLean] = v[kImbalance] * static_cast<float>(ask_.price - bid_.price) * 0.5f;
    const float scale = 1 / size_, price = mid();
    for (std::size_t i = 0; i < 3; ++i) {
      v[kFlowFast + i] = flow_[i] * scale;
      v[kTradeFast + i] = trades_[i] * scale;
      v[kMoveFast + i] = own[i] * price;
      v[kSpyFast + i] = spy[i] * price;
      v[kQqqFast + i] = qqq[i] * price;
    }
    return v;
  }

 private:
  // About exp(-x), without a call to the library.
  static float faded(float x) { return 1 / (1 + x * (1 + x * (0.5f + x * (1.f / 6)))); }
  float shares_now() const { return static_cast<float>(bid_.shares + ask_.shares) * 0.5f; }

  void fade(std::uint64_t time) {
    if (time <= time_) return;
    const auto passed = static_cast<float>(time - time_);
    time_ = time;
    for (std::size_t i = 0; i < 3; ++i) {
      const float keep = faded(passed / kFade[i]);
      flow_[i] *= keep;
      trades_[i] *= keep;
    }
    if (!started_ || !valid()) return;
    // The quote that stood until now counts for the time that it stood.
    for (std::size_t i = 0; i < 3; ++i) {
      average_[i] = mid() + (average_[i] - mid()) * faded(passed / kMoveFade[i]);
    }
    size_ = shares_now() + (size_ - shares_now()) * faded(passed / 60e9f);
  }

  Price tick_;
  std::uint64_t time_ = 0;
  FeedBook::Quote bid_, ask_;
  Three flow_{}, trades_{}, average_{};
  float size_ = 1;  // usual shares at the best price
  bool started_ = false;
};

}  // namespace orderbook
