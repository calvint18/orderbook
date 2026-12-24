#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <numeric>
#include <ostream>
#include <string>
#include <vector>

namespace orderbook {

// Describes one trading day of 23,400 seconds, for a real or a simulated stock.
// Prices are in cents.
class MarketStats {
 public:
  // The quote at the end of a second.
  void second(int at, double bid, double ask, std::uint64_t bid_size, std::uint64_t ask_size) {
    if (at < 0 || at >= kSeconds) return;
    mids_.resize(kSeconds, 0);
    mids_[static_cast<std::size_t>(at)] = (bid + ask) / 2;
    spread_ += ask - bid;
    depth_ += static_cast<double>(bid_size + ask_size) / 2;
    ++quotes_;
  }
  void order(int at) { orders_ += inside(at); }
  void cancel(int at) { cancels_ += inside(at); }
  // One fill. Fills at the same moment that take from the same side are one trade.
  void trade(int at, std::uint64_t moment, int side, std::uint64_t shares) {
    if (!inside(at)) return;
    shares_ += shares;
    if (moment == last_moment_ && side == last_side_) return;
    last_moment_ = moment;
    last_side_ = side;
    ++trades_;
    signs_.push_back(side ? 1 : -1);
    ++by_half_hour_[static_cast<std::size_t>(at / 1800)];
  }

  struct Summary {
    double price = 0, spread = 0, depth = 0;
    double trades = 0;       // per minute
    double trade_size = 0;
    double cancels = 0;      // per order sent
    double orders = 0;       // per trade
    double volatility = 0;   // of one-minute returns, in basis points
    double kurtosis = 0;     // 3 for a normal distribution
    double clustering = 0;   // autocorrelation of the size of one-minute returns, lags 1 to 5
    double trend = 0;        // autocorrelation of one-minute returns, lag 1
    double sign = 0;         // autocorrelation of trade direction, lag 1
    double open = 0;         // trades in the first half hour, compared with midday
    double close = 0;        // the same for the last
  };

  Summary summary() const {
    Summary s;
    if (quotes_ == 0 || trades_ == 0) return s;
    std::vector<double> returns, sizes;
    double before = 0, total = 0;
    int seen = 0;
    for (std::size_t i = 59; i < mids_.size(); i += 60) {
      if (mids_[i] <= 0) continue;
      if (before > 0) returns.push_back(10'000 * std::log(mids_[i] / before));
      before = mids_[i];
      total += before;
      ++seen;
    }
    for (const double r : returns) sizes.push_back(std::abs(r));
    const double n = static_cast<double>(quotes_), t = static_cast<double>(trades_);
    s.price = seen ? total / seen / 100 : 0;
    s.spread = spread_ / n;
    s.depth = depth_ / n;
    s.trades = t / 390;
    s.trade_size = static_cast<double>(shares_) / t;
    s.cancels = static_cast<double>(cancels_) / static_cast<double>(std::max<std::uint64_t>(1, orders_));
    s.orders = static_cast<double>(orders_) / t;
    double m2 = 0, m4 = 0;
    const double mean = std::accumulate(returns.begin(), returns.end(), 0.0) /
                        static_cast<double>(std::max<std::size_t>(1, returns.size()));
    for (const double r : returns) m2 += std::pow(r - mean, 2), m4 += std::pow(r - mean, 4);
    const double count = static_cast<double>(std::max<std::size_t>(1, returns.size()));
    s.volatility = std::sqrt(m2 / count);
    s.kurtosis = m2 > 0 ? m4 / count / std::pow(m2 / count, 2) : 0;
    for (std::size_t lag = 1; lag <= 5; ++lag) s.clustering += correlation(sizes, lag) / 5;
    s.trend = correlation(returns, 1);
    s.sign = correlation(signs_, 1);
    const double midday =
        static_cast<double>(by_half_hour_[5] + by_half_hour_[6] + by_half_hour_[7]) / 3;
    s.open = static_cast<double>(by_half_hour_[0]) / std::max(1.0, midday);
    s.close = static_cast<double>(by_half_hour_[12]) / std::max(1.0, midday);
    return s;
  }

  static void header(std::ostream& out) {
    out << "stock      price spread  depth trades/min size orders/trade cancels/order vol(bp) "
           "kurtosis clustering trend  sign  open close\n";
  }
  void print(std::ostream& out, const std::string& name) const {
    const Summary s = summary();
    const auto put = [&](double value, int width, int digits) {
      out << std::setw(width) << std::fixed << std::setprecision(digits) << value;
    };
    out << std::left << std::setw(9) << name << std::right;
    put(s.price, 7, 2), put(s.spread, 7, 2), put(s.depth, 7, 0), put(s.trades, 11, 1);
    put(s.trade_size, 5, 0), put(s.orders, 13, 1), put(s.cancels, 14, 2), put(s.volatility, 8, 1);
    put(s.kurtosis, 9, 1), put(s.clustering, 11, 2), put(s.trend, 6, 2), put(s.sign, 6, 2);
    put(s.open, 6, 1), put(s.close, 6, 1);
    out << '\n';
  }

 private:
  static constexpr int kSeconds = 23'400;
  static bool inside(int at) { return at >= 0 && at < kSeconds; }
  static double correlation(const std::vector<double>& x, std::size_t lag) {
    if (x.size() <= lag + 1) return 0;
    const double mean = std::accumulate(x.begin(), x.end(), 0.0) / static_cast<double>(x.size());
    double top = 0, bottom = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
      bottom += (x[i] - mean) * (x[i] - mean);
      if (i >= lag) top += (x[i] - mean) * (x[i - lag] - mean);
    }
    return bottom > 0 ? top / bottom : 0;
  }

  std::vector<double> mids_, signs_;
  double spread_ = 0, depth_ = 0;
  std::uint64_t quotes_ = 0, orders_ = 0, cancels_ = 0, trades_ = 0, shares_ = 0;
  std::uint64_t last_moment_ = 0;
  int last_side_ = -1;
  std::array<std::uint64_t, 13> by_half_hour_{};
};

}  // namespace orderbook
