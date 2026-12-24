#include "orderbook/market_sim.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace orderbook {
namespace {

constexpr int kSides[2] = {1, -1};  // Buy, Sell
constexpr std::int64_t kMakerLimit = 2'000;
constexpr std::int64_t kTraderLimit = 10'000;
constexpr std::size_t kPrintsKept = 400;

}  // namespace

MarketSim::MarketSim(std::uint32_t seed)
    : rng_(seed),
      makers_{{TightMaker, 2.0, 100, 0.004, 10'000, 0, {}},
              {WideMaker, 5.0, 300, 0.002, 10'000, 0, {}}} {
  for (int i = 0; i < 400; ++i) step();
}

// Box-Muller, because std::normal_distribution differs between libraries.
double MarketSim::normal() {
  const double radius = std::sqrt(-2 * std::log(1 - uniform()));
  return radius * std::cos(6.283185307179586 * uniform());
}

std::int64_t MarketSim::profit(TraderId trader) const {
  const Account& a = account(trader);
  return a.cash + static_cast<std::int64_t>(
                      std::llround(static_cast<double>(a.position) * mid_));
}

void MarketSim::settle(std::span<const Trade> trades, std::optional<Side> taker) {
  for (const Trade& t : trades) {
    // In an auction the engine lists the buy order as the maker.
    const bool maker_buys = !taker || *taker == Side::Sell;
    for (const bool is_maker : {true, false}) {
      Account& a = accounts_[(is_maker ? t.maker_trader : t.taker_trader) - 1];
      const std::int64_t shares = is_maker == maker_buys ? std::int64_t{t.quantity}
                                                         : -std::int64_t{t.quantity};
      a.position += shares;
      a.cash -= shares * t.price;
      a.traded += t.quantity;
    }
    ++trades_;
    if (t.maker_trader == Fund) fund_left_ -= std::min(fund_left_, t.quantity);
    if (t.taker_trader == Fund) fund_left_ -= std::min(fund_left_, t.quantity);
    prints_.push_back({step_, t.price, t.quantity, !taker ? 0 : *taker == Side::Buy ? 1 : -1,
                       t.maker_trader, t.taker_trader});
  }
  if (prints_.size() > 2 * kPrintsKept) prints_.erase(prints_.begin(), prints_.end() - kPrintsKept);
}

Result MarketSim::send(TraderId trader, Side side, OrderType type, Price price, Quantity quantity,
                       Quantity display) {
  NewOrder order;
  order.id = next_++;
  order.side = side;
  order.type = type;
  order.price = price;
  order.quantity = quantity;
  order.trader = trader;
  order.display = display;
  ++requests_;
  const Result result = book_.add(order);
  settle(result.trades, side);
  return result;
}

void MarketSim::drop(OrderId id) {
  if (id == 0) return;
  ++requests_;
  book_.cancel(id);
}

void MarketSim::look() {
  if (book_.in_auction()) return;
  const auto bid = book_.best_bid();
  const auto ask = book_.best_ask();
  if (bid && ask) mid_ = static_cast<double>(*bid + *ask) / 2;
  else if (bid) mid_ += 0.1;  // sellers have run out, so the price they ask rises
  else if (ask) mid_ = std::max(1.0, mid_ - 0.1);
}

// Quotes both sides around a guess of the value. A fill is a hint that the
// guess was wrong, and holding shares shifts both quotes to get rid of them.
void MarketSim::make(Maker& maker) {
  const Account& a = account(maker.trader);
  if (!a.active) return;
  const double filled = static_cast<double>(a.position - maker.seen);
  maker.seen = a.position;
  maker.guess += 0.05 * (mid_ - maker.guess) - 0.4 * filled / maker.size;
  const double center = maker.guess - maker.skew * static_cast<double>(a.position);

  for (const Side side : {Side::Buy, Side::Sell}) {
    const int sign = kSides[static_cast<int>(side)];
    Quote& quote = maker.quotes[static_cast<int>(side)];
    const bool room = sign * a.position < kMakerLimit;
    const double target = center - sign * maker.half_spread;
    const auto price = static_cast<Price>(side == Side::Buy ? std::floor(target) : std::ceil(target));
    const auto resting = book_.find(quote.id);
    if (resting && room && quote.price == price) continue;
    if (resting) drop(quote.id);
    quote = {};
    if (!room || price < 1) continue;
    const OrderType type = book_.in_auction() ? OrderType::Limit : OrderType::PostOnly;
    quote = {next_, price};
    if (send(maker.trader, side, type, price, maker.size).resting == 0) quote = {};
  }
}

// Knows the value, and takes any price that is clearly wrong.
void MarketSim::trade_on_value() {
  const Account& a = account(Informed);
  if (!a.active || uniform() > 0.15) return;
  const double seen = value_ + normal();
  const double wrong = std::abs(seen - mid_);  // trades more when it is surer
  const auto size = static_cast<Quantity>(between(1, 3) * 50 * std::clamp(static_cast<int>(wrong / 4), 1, 5));
  if (book_.in_auction()) {
    if (uniform() < 0.1) {
      const Side side = seen > mid_ ? Side::Buy : Side::Sell;
      if (std::abs(a.position) < kTraderLimit) {
        crowd_orders_.push_back({step_ + 600, next_});
        send(Informed, side, OrderType::Limit, std::max<Price>(1, std::llround(seen)), size);
      }
    }
    return;
  }
  // Closing a position is worth a smaller gain than opening one.
  const auto ask = book_.best_ask();
  const auto bid = book_.best_bid();
  const double open = 2.5, close = 0.5;
  if (ask && a.position < kTraderLimit &&
      seen - static_cast<double>(*ask) > (a.position < 0 ? close : open)) {
    send(Informed, Side::Buy, OrderType::IOC, *ask, size);
  } else if (bid && a.position > -kTraderLimit &&
             static_cast<double>(*bid) - seen > (a.position > 0 ? close : open)) {
    send(Informed, Side::Sell, OrderType::IOC, *bid, size);
  }
}

// Buys what has been rising and sells what has been falling.
void MarketSim::trade_on_trend() {
  slow_ += 0.01 * (mid_ - slow_);
  const Account& a = account(Trend);
  if (!a.active || book_.in_auction() || uniform() > 0.04) return;
  const double trend = mid_ - slow_;
  if (trend > 4 && a.position < 1'000) send(Trend, Side::Buy, OrderType::Market, 0, 100);
  else if (trend < -4 && a.position > -1'000) send(Trend, Side::Sell, OrderType::Market, 0, 100);
  else if (std::abs(trend) < 1 && a.position != 0) {
    const auto size = static_cast<Quantity>(std::min<std::int64_t>(100, std::abs(a.position)));
    send(Trend, a.position > 0 ? Side::Sell : Side::Buy, OrderType::Market, 0, size);
  }
}

// Many small traders without a view, some patient and some not. Together they
// lean towards selling what they hold, so their position does not grow for ever.
void MarketSim::crowd() {
  while (!crowd_orders_.empty() && crowd_orders_.front().until <= step_) {
    if (book_.find(crowd_orders_.front().id)) drop(crowd_orders_.front().id);
    crowd_orders_.pop_front();
  }
  if (!account(Crowd).active) return;
  const double lean = std::clamp(static_cast<double>(account(Crowd).position) / 10'000, -0.3, 0.3);
  const Side side = uniform() < 0.5 - lean ? Side::Buy : Side::Sell;
  const auto size = static_cast<Quantity>(between(1, 12) * 10);
  const double roll = uniform();
  if (roll < 0.06 && !book_.in_auction()) {
    send(Crowd, side, OrderType::Market, 0, size);
  } else if (roll > 0.8) {
    const int away = book_.in_auction() ? between(-12, 12) : between(1, 14);
    const auto price = static_cast<Price>(std::llround(mid_)) - kSides[static_cast<int>(side)] * away;
    crowd_orders_.push_back({step_ + 600, next_});
    send(Crowd, side, OrderType::Limit, std::max<Price>(1, price), size);
  }
}

void MarketSim::fund_sells(Quantity shares) {
  if (shares == 0) return;
  fund_left_ = std::min<Quantity>(fund_left_ + std::min<Quantity>(shares, 20'000), 20'000);
  drop(fund_order_);
  fund_order_ = 0;
}

// Joins the best ask, and lowers its price every so often until it is done.
void MarketSim::fund() {
  if (fund_left_ == 0 || book_.in_auction()) return;
  const bool resting = book_.find(fund_order_).has_value();
  if (resting && step_ % 40 != 0) return;
  const auto bid = book_.best_bid();
  const auto ask = book_.best_ask();
  if (!bid) return;
  const Price price = ask ? std::max(*bid, *ask - 1) : *bid;
  if (resting && price >= fund_price_) return;
  if (resting) drop(fund_order_);
  fund_order_ = next_;
  fund_price_ = price;
  const Quantity display = std::max<Quantity>(100, fund_left_ / kMaxIcebergSlices + 1);
  send(Fund, Side::Sell, OrderType::Limit, price, fund_left_, display);
}

void MarketSim::halt(int steps) {
  if (steps <= 0 || book_.open_auction() != Status::Accepted) return;
  halt_left_ = steps;
}

void MarketSim::step(int count) {
  for (; count > 0; --count) {
    ++step_;
    value_ = std::max(100.0, value_ + 0.18 * normal());
    if (book_.in_auction() && --halt_left_ <= 0) {
      ++requests_;
      const AuctionResult r = book_.close_auction(static_cast<Price>(std::llround(mid_)));
      settle(r.result.trades, std::nullopt);
      if (r.price) {
        for (Maker& maker : makers_) maker.guess = static_cast<double>(r.price->price);
      }
    }
    look();
    // The order in which they act changes, so that none is always first.
    const int first = between(0, 3);
    for (int i = 0; i < 4; ++i) {
      switch ((first + i) % 4) {
        case 0: make(makers_[step_ % 2]); break;
        case 1: trade_on_value(); break;
        case 2: trade_on_trend(); break;
        case 3: crowd(); break;
      }
    }
    fund();
    look();
  }
}

void MarketSim::set_active(TraderId trader, bool active) {
  if (trader < 1 || trader > Crowd) return;
  Account& a = accounts_[trader - 1];
  if (a.active == active) return;
  a.active = active;
  for (Maker& maker : makers_) {
    if (maker.trader != trader) continue;
    maker.guess = mid_;
    maker.seen = a.position;
    maker.quotes[0] = maker.quotes[1] = {};
  }
  if (active) return;
  for (const auto& [order, displayed] : book_.resting_orders()) {
    if (order.trader == trader) drop(order.id);
  }
  look();
}

Result MarketSim::place(Side side, OrderType type, Price price, Quantity quantity) {
  const Result result = send(You, side, type, price, quantity);
  look();
  return result;
}

bool MarketSim::cancel(OrderId id) {
  if (book_.owner(id) != TraderId{You}) return false;
  drop(id);
  look();
  return true;
}

std::string MarketSim::json() {
  std::ostringstream out;
  out << "{\"step\":" << step_ << ",\"value\":" << value_ << ",\"mid\":" << mid_
      << ",\"requests\":" << requests_ << ",\"trades\":" << trades_
      << ",\"halt\":" << (book_.in_auction() ? halt_left_ : 0) << ",\"fund\":" << fund_left_;
  if (const auto p = book_.in_auction() ? book_.auction_price(static_cast<Price>(std::llround(mid_)))
                                        : std::nullopt) {
    out << ",\"auction\":[" << p->price << ',' << p->volume << ']';
  }

  // Levels, best first, each as [price, total, [trader, shares, ...]] in queue
  // order. Also this person's orders, with the shares ahead of each.
  constexpr int kLevels = 30;
  std::ostringstream levels[2];
  std::ostringstream mine;
  int shown[2] = {0, 0};
  std::optional<Price> current[2];
  std::uint64_t total = 0;
  std::ostringstream queue;
  int side = 0;
  const auto close = [&] {
    if (current[side] && shown[side] <= kLevels) {
      levels[side] << (shown[side] > 1 ? "," : "") << '[' << *current[side] << ',' << total << ",["
                   << queue.str() << "]]";
    }
    queue.str("");
    total = 0;
  };
  for (const auto& [order, displayed] : book_.resting_orders()) {
    const int now = static_cast<int>(order.side);
    if (now != side || current[now] != order.price) {
      close();
      side = now;
      current[now] = order.price;
      ++shown[now];
    }
    if (order.trader == You) {
      mine << (mine.tellp() > 0 ? "," : "") << '[' << order.id << ',' << now << ',' << order.price
           << ',' << order.quantity << ',' << total << ']';
    }
    queue << (total > 0 ? "," : "") << order.trader << ',' << displayed;
    total += displayed;
  }
  close();
  out << ",\"bids\":[" << levels[0].str() << "],\"asks\":[" << levels[1].str() << "],\"mine\":["
      << mine.str() << "],\"traders\":[";
  for (TraderId t = 1; t <= kTraders; ++t) {
    const Account& a = account(t);
    out << (t > 1 ? "," : "") << '[' << a.active << ',' << a.position << ',' << profit(t) << ','
        << a.traded << ']';
  }
  out << "],\"prints\":[";
  const std::size_t from = prints_.size() > kPrintsKept ? prints_.size() - kPrintsKept : 0;
  for (std::size_t i = from; i < prints_.size(); ++i) {
    const Print& p = prints_[i];
    out << (i > from ? "," : "") << '[' << p.step << ',' << p.price << ',' << p.quantity << ','
        << p.direction << ',' << p.maker << ',' << p.taker << ']';
  }
  out << "]}";
  prints_.clear();
  return out.str();
}

}  // namespace orderbook
