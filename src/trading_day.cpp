#include "orderbook/trading_day.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

#include "orderbook/same_math.hpp"

namespace orderbook {
namespace {

constexpr int sign_of(Side side) { return side == Side::Buy ? 1 : -1; }
constexpr double kStepsPerMinute = 60.0 * TradingDay::kStepsPerSecond;

struct Story {
  const char* text;
  double low, high;  // effect in basis points
};

// The fictional company makes heat pumps. Some headlines matter less than they
// sound, and a rumour can be denied later.
constexpr Story kGood[] = {
    {"Halden Thermal raises full-year revenue forecast by 4%", 30, 82},
    {"Halden Thermal wins $310 million heat pump order from a European utility", 22, 68},
    {"Regulator clears Halden Thermal's new compressor without conditions", 26, 71},
    {"Large pension fund discloses a 5% stake in Halden Thermal", 11, 38},
    {"Broker raises Halden Thermal from hold to buy", 8, 26},
    {"Halden Thermal says third plant will open two months early", 11, 34},
};
constexpr Story kBad[] = {
    {"Halden Thermal cuts full-year margin forecast, citing copper costs", -90, -34},
    {"Halden Thermal recalls 18,000 units over a faulty valve", -75, -26},
    {"Halden Thermal finance chief to leave at the end of the month", -52, -15},
    {"Largest customer of Halden Thermal says it will add a second supplier", -60, -19},
    {"Broker lowers Halden Thermal from buy to hold", -26, -8},
    {"Strike vote called at Halden Thermal's main plant", -38, -9},
};
constexpr Story kNothing[] = {
    {"Halden Thermal to present at an industry conference next month", -2, 2},
    {"Halden Thermal opens new visitor centre", -2, 2},
    {"Halden Thermal repeats its full-year forecast", -6, 6},
    {"Halden Thermal shares are heavily discussed on social media", -6, 6},
};
constexpr const char* kRumours[2][2] = {
    {"Rumour: rival is preparing a bid for Halden Thermal, unnamed source says",
     "Rival says it is not in talks to buy Halden Thermal"},
    {"Rumour: Halden Thermal is under investigation, unnamed source says",
     "Regulator says there is no investigation into Halden Thermal"},
};

}  // namespace

TradingDay::TradingDay(std::uint32_t seed)
    : rng_(seed),
      makers_{{{0.9, 80, 0.0014, {}},
                {1.3, 130, 0.0010, {}},
                {1.8, 200, 0.0008, {}},
                {3.0, 350, 0.0006, {}}}} {
  book_.reserve(20'000);
  value_ = 15'000 + 10'000 * uniform();
  heat_ = 0.45 * normal();
  believed_ = mid_ = value_;
  make_news();

  // Orders gather for the opening auction. The makers' overnight view differs
  // from the crowd's, so the two sides overlap.
  book_.open_auction();
  for (int i = 0; i < 260; ++i) {
    const Side side = uniform() < 0.5 ? Side::Buy : Side::Sell;
    const double away = 14 * normal() + 10;
    const auto price = static_cast<Price>(std::llround(value_ - sign_of(side) * away));
    const OrderId id = next_;
    send(kPatient, side, OrderType::Limit, price, static_cast<Quantity>(50 * between(1, 10)));
    resting_.push_back({between(600, 12'000), id});
  }
  std::stable_sort(resting_.begin(), resting_.end(),
            [](const Expiring& a, const Expiring& b) { return a.until < b.until; });
  for (int i = 0; i < 40; ++i) {
    const Side side = uniform() < 0.5 ? Side::Buy : Side::Sell;
    send(kFlow, side, OrderType::Market, 0, static_cast<Quantity>(100 * between(1, 8)));
  }
}

// Box-Muller, because std::normal_distribution differs between libraries. Below,
// no two random numbers are drawn among the arguments of one function call, as
// compilers may do those in any order.
double TradingDay::normal() {
  const double radius = std::sqrt(-2 * same_math::log(1 - uniform()));
  return radius * same_math::cos_turn(uniform());
}

void TradingDay::make_news() {
  const auto at = [&] { return between(10 * 600, 370 * 600); };
  const int real = between(2, 5);
  for (int i = 0; i < real; ++i) {
    const double kind = uniform();
    const Story* story = kind < 0.4   ? &kGood[between(0, 5)]
                         : kind < 0.8 ? &kBad[between(0, 5)]
                                      : &kNothing[between(0, 3)];
    const bool told = std::any_of(news_.begin(), news_.end(),
                                  [&](const News& n) { return n.headline == story->text; });
    if (told) continue;
    // Most news is believed too little at first, and some of it too much.
    const double first = uniform() < 0.7 ? 0.25 + 0.35 * uniform() : 1.1 + 0.4 * uniform();
    news_.push_back({at(), story->text, story->low + (story->high - story->low) * uniform(), first,
                     1 + 8 * uniform()});
  }
  if (uniform() < 0.45) {
    const int bad = uniform() < 0.5 ? 0 : 1;
    const int when = between(10 * 600, 300 * 600);
    const int denied = when + between(8 * 600, 60 * 600);
    const double size = (bad ? -1.0 : 1.0) * (30 + 50 * uniform());
    news_.push_back({when, kRumours[bad][0], size, 0.5, 4});
    if (uniform() < 0.7) news_.push_back({denied, kRumours[bad][1], -size, 0.8, 1.5});
  }
  std::stable_sort(news_.begin(), news_.end(), [](const News& a, const News& b) { return a.step < b.step; });
}

double TradingDay::activity() const {
  const double minute = step_ / kStepsPerMinute;
  return 0.85 + 3.6 * same_math::exp(-minute / 18) + 2.6 * same_math::exp(-(390 - minute) / 14);
}

double TradingDay::profit(std::size_t agent) const {
  const Account& a = accounts_[agent + 1];
  return (static_cast<double>(a.cash) / 10 + static_cast<double>(a.position) * mid_) / 100;
}

std::int64_t TradingDay::most_shares(std::size_t agent) const {
  const double equity = std::max(0.0, kStartingCash + profit(agent));
  return static_cast<std::int64_t>(kLeverage * equity * 100 / mid_);
}

bool TradingDay::balanced() const {
  std::int64_t shares = 0, cash = exchange_;
  for (const Account& a : accounts_) shares += a.position, cash += a.cash;
  return shares == 0 && cash == 0;
}

void TradingDay::settle(std::span<const Trade> trades, std::optional<Side> taker) {
  for (const Trade& t : trades) {
    // In an auction the engine lists the buy order as the maker.
    const bool maker_buys = !taker || *taker == Side::Sell;
    for (const bool is_maker : {true, false}) {
      Account& a = accounts_[is_maker ? t.maker_trader : t.taker_trader];
      const std::int64_t shares =
          is_maker == maker_buys ? std::int64_t{t.quantity} : -std::int64_t{t.quantity};
      const std::int64_t fee = !taker ? 0 : (is_maker ? -2 : 3) * std::int64_t{t.quantity};
      a.position += shares;
      a.cash -= shares * t.price * 10 + fee;
      a.fees += fee;
      exchange_ += fee;
      (is_maker ? a.made : a.taken) += t.quantity;
    }
    ++trades_;
    if (bars_.empty()) continue;
    Bar& bar = bars_.back();
    if (bar.volume == 0) bar.open = bar.high = bar.low = t.price;
    bar.high = std::max(bar.high, t.price);
    bar.low = std::min(bar.low, t.price);
    bar.close = t.price;
    bar.volume += t.quantity;
    if (taker) {
      stats_.trade(step_ / kStepsPerSecond, static_cast<std::uint64_t>(requests_),
                   static_cast<int>(opposite(*taker)), t.quantity);
      // Everyone knows that the makers only follow the price.
      if (t.taker_trader < kMakers || t.taker_trader >= kFlow) {
        pressure_ += sign_of(*taker) * 0.0008 * t.quantity * mid_ / 20'000;
      }
    }
  }
}

Result TradingDay::send(TraderId trader, Side side, OrderType type, Price price, Quantity quantity) {
  NewOrder order;
  order.id = next_++;
  order.side = side;
  order.type = type;
  order.price = std::max<Price>(1, price);
  order.quantity = quantity;
  order.trader = trader;
  ++requests_;
  stats_.order(step_ / kStepsPerSecond);
  const Result result = book_.add(order);
  settle(result.trades, side);
  return result;
}

void TradingDay::drop(OrderId& id) {
  if (id != 0 && book_.find(id)) {
    ++requests_;
    stats_.cancel(step_ / kStepsPerSecond);
    book_.cancel(id);
  }
  id = 0;
}

void TradingDay::think() {
  // Volatility drifts between calm and busy over about half an hour.
  heat_ += -heat_ / (30 * kStepsPerMinute) + 0.55 * std::sqrt(2 / (30 * kStepsPerMinute)) * normal();
  excitement_ *= 1 - 1 / (6 * kStepsPerMinute);
  pressure_ *= 1 - 1 / (12 * kStepsPerMinute);
  const double basis_points =
      0.115 * std::sqrt(activity()) * same_math::exp(heat_) * (1 + 0.5 * excitement_);
  value_ *= 1 + basis_points * normal() / 10'000;
  double known = 0;
  for (const News& n : news_) {
    if (n.step > step_) break;
    if (n.step == step_) excitement_ += std::min(4.0, std::abs(n.effect) / 25);
    const double minutes = (step_ - n.step) / kStepsPerMinute;
    // People take a while to read it and act.
    const double reached = 1 - same_math::exp(-minutes * 60 / 40);
    known += n.effect * reached * (1 + (n.first - 1) * same_math::exp(-minutes / n.minutes));
  }
  believed_ = value_ * (1 + known / 10'000) + pressure_;
}

// Quotes several prices on both sides of what the stock seems to be worth.
// Holding shares shifts them all, to attract the trades that get rid of them.
void TradingDay::make(std::size_t index) {
  Maker& maker = makers_[index];
  const TraderId trader = kMakers + static_cast<TraderId>(index);
  const double center = believed_ + 0.25 * normal() -
                        maker.skew * static_cast<double>(accounts_[trader].position);
  const double risk = same_math::exp(0.6 * heat_) * std::sqrt(activity()) * (1 + 0.35 * excitement_);
  const double half = std::max(0.5, maker.spread * (0.55 + 0.45 * risk) * mid_ / 20'000);
  // An order that someone left at an outdated price gets picked off.
  for (const Side side : {Side::Buy, Side::Sell}) {
    const auto stale = side == Side::Buy ? book_.best_ask() : book_.best_bid();
    if (stale && sign_of(side) * (center - static_cast<double>(*stale)) > 0.4) {
      const double limit = center - sign_of(side) * 0.4;
      send(trader, side, OrderType::IOC,
           static_cast<Price>(side == Side::Buy ? std::floor(limit) : std::ceil(limit)),
           maker.size);
    }
  }
  for (const Side side : {Side::Buy, Side::Sell}) {
    const int sign = sign_of(side);
    for (std::size_t level = 0; level < kLevels; ++level) {
      Quote& quote = maker.quotes[static_cast<std::size_t>(side)][level];
      const double target = center - sign * half * (1 + 1.4 * static_cast<double>(level));
      const auto price =
          static_cast<Price>(side == Side::Buy ? std::floor(target) : std::ceil(target));
      if (quote.id != 0 && quote.price == price && book_.find(quote.id)) continue;
      drop(quote.id);
      const OrderId id = next_;
      const auto size = maker.size * static_cast<Quantity>(level + 1) / 3 + 10;
      if (send(trader, side, OrderType::PostOnly, price, size).resting > 0) quote = {id, price};
    }
  }
}

// People who want to trade now, mostly in pieces of something larger.
void TradingDay::flow() {
  const double busy = activity() * same_math::exp(0.8 * heat_) * (1 + 0.6 * excitement_);
  if (uniform() < 0.0082 * busy) {
    // After news more of them trade in the direction it points.
    double lean = 0;
    for (const News& n : news_) {
      if (n.step > step_) break;
      lean += n.effect / 160 * same_math::exp(-(step_ - n.step) / (5 * kStepsPerMinute));
    }
    const Side side = uniform() < 0.5 + std::clamp(lean, -0.3, 0.3) ? Side::Buy : Side::Sell;
    const int pieces = static_cast<int>(std::min(150.0, 3 * tail(1.4)));
    parents_.push_back({side, pieces, 0.01 + 0.05 * uniform()});
  }
  for (std::size_t i = 0; i < parents_.size();) {
    Parent& p = parents_[i];
    if (uniform() < p.rate) {
      const double roll = uniform();
      const int size = roll < 0.4 ? between(1, 60) : roll < 0.92 ? 100 : 100 * between(2, 4);
      const auto best = p.side == Side::Buy ? book_.best_ask() : book_.best_bid();
      if (best) send(kFlow, p.side, OrderType::IOC, *best, static_cast<Quantity>(size));
      if (--p.left <= 0) {
        p = parents_.back();
        parents_.pop_back();
        continue;
      }
    }
    ++i;
  }
}

// People who name a price and wait. Most give up within minutes.
void TradingDay::patient() {
  while (!resting_.empty() && resting_.front().until <= step_) {
    drop(resting_.front().id);
    resting_.pop_front();
  }
  if (uniform() > 0.22 * std::min(3.0, activity())) return;
  const Side side = uniform() < 0.5 ? Side::Buy : Side::Sell;
  const double away = std::min(400.0, 1.5 * tail(1.1)) * mid_ / 20'000;
  const auto best = side == Side::Buy ? book_.best_bid() : book_.best_ask();
  if (!best) return;
  const auto price = *best - sign_of(side) * (std::llround(away) - 1);
  const OrderId id = next_;
  const auto size = static_cast<Quantity>(uniform() < 0.5 ? between(1, 90) : 100 * between(1, 3));
  if (send(kPatient, side, OrderType::PostOnly, price, size).resting > 0) {
    resting_.push_back({step_ + 1'800, id});
  }
}

void TradingDay::set_plan(std::size_t agent, const Plan& plan, int delay) {
  if (agent >= kAgents) return;
  agents_[agent].next = plan;
  agents_[agent].next_at = step_ + std::max(0, delay);
}

// Carries out a competitor's plan, once a second. These are ordinary orders:
// they wait in line, pay the spread and move the price like anyone else's.
void TradingDay::act(std::size_t index) {
  Agent& agent = agents_[index];
  const TraderId trader = static_cast<TraderId>(index + 1);
  if (agent.next && step_ >= agent.next_at) {
    agent.plan = *agent.next;
    agent.next.reset();
    agent.waiting = 0;
  }
  const Plan& plan = agent.plan;
  const std::int64_t position = accounts_[trader].position;
  const std::int64_t most = most_shares(index);
  const std::int64_t target = std::clamp(plan.target, -most, most);
  const auto bid = book_.best_bid();
  const auto ask = book_.best_ask();
  if (!bid || !ask) return;

  const bool quoting = plan.quote_spread > 0 && plan.quote_size > 0;
  const std::int64_t gap = target - position;
  const std::int64_t room = quoting ? 5 * std::int64_t{plan.quote_size} : 0;
  const bool working = std::abs(gap) > room;

  const Side side = gap > 0 ? Side::Buy : Side::Sell;
  const Price near = side == Side::Buy ? *bid : *ask;
  const Price far = side == Side::Buy ? *ask : *bid;
  const auto allowed = [&](Price price) {
    return plan.limit == 0 || (side == Side::Buy ? price <= plan.limit : price >= plan.limit);
  };

  // One order at a time works towards the target.
  if (position != agent.seen) agent.waiting = 0;
  agent.seen = position;
  const auto size = static_cast<Quantity>(std::min<std::int64_t>(300, std::abs(gap)));
  const auto resting = book_.find(agent.work.id);
  const bool keep = working && plan.urgency != Urgency::Aggressive && resting &&
                    resting->side == side && agent.work.price == near &&
                    resting->quantity <= std::abs(gap) && allowed(near);
  if (!keep) drop(agent.work.id);
  if (working && !keep) {
    if (plan.urgency == Urgency::Aggressive) {
      if (allowed(far)) send(trader, side, OrderType::IOC, far, size);
    } else if (allowed(near)) {
      const OrderId id = next_;
      if (send(trader, side, OrderType::PostOnly, near, size).resting > 0) agent.work = {id, near};
    }
  }
  if (working && plan.urgency == Urgency::Normal && ++agent.waiting >= 20) {
    agent.waiting = 0;
    drop(agent.work.id);
    if (allowed(far)) {
      send(trader, side, OrderType::IOC, far, std::min<Quantity>(size, 100));
    }
  }

  // Quotes on both sides, moved to bring the position back to the target.
  const double held = static_cast<double>(accounts_[trader].position - target);
  for (const Side quoted : {Side::Buy, Side::Sell}) {
    Quote& quote = agent.quotes[static_cast<std::size_t>(quoted)];
    const int sign = sign_of(quoted);
    const std::int64_t after = accounts_[trader].position + sign * std::int64_t{plan.quote_size};
    if (!quoting || working || std::abs(after) > most ||
        sign * (after - target) > room) {
      drop(quote.id);
      continue;
    }
    const double shift = held / static_cast<double>(room) * plan.quote_spread;
    const double wish = mid_ - sign * plan.quote_spread - shift;
    const auto price = static_cast<Price>(quoted == Side::Buy ? std::floor(wish) : std::ceil(wish));
    if (quote.id != 0 && quote.price == price && book_.find(quote.id)) continue;
    drop(quote.id);
    const OrderId id = next_;
    if (send(trader, quoted, OrderType::PostOnly, price, plan.quote_size).resting > 0) {
      quote = {id, price};
    }
  }
}

void TradingDay::look() {
  const auto bid = book_.best_bid();
  const auto ask = book_.best_ask();
  if (bid && ask) mid_ = static_cast<double>(*bid + *ask) / 2;
  if (step_ % kStepsPerSecond == 0 && bid && ask) {
    stats_.second(step_ / kStepsPerSecond - 1, static_cast<double>(*bid),
                  static_cast<double>(*ask), book_.depth(Side::Buy, 1)[0].quantity,
                  book_.depth(Side::Sell, 1)[0].quantity);
  }
}

// Everyone's position is sold or bought back in the closing auction, together
// with the funds that trade there every day.
void TradingDay::close() {
  for (Agent& agent : agents_) {
    drop(agent.work.id);
    for (Quote& quote : agent.quotes) drop(quote.id);
  }
  book_.open_auction();
  std::int64_t others = 0;
  for (TraderId trader = 1; trader <= kAgents; ++trader) {
    const std::int64_t position = accounts_[trader].position;
    others += std::abs(position);
    if (position != 0) {
      send(trader, position > 0 ? Side::Sell : Side::Buy, OrderType::Market, 0,
           static_cast<Quantity>(std::abs(position)));
    }
  }
  // Enough on both sides that the competitors always trade, at a price that
  // still moves against them if they all hold the same position.
  for (int away = -3; away <= 40; ++away) {
    for (const Side side : {Side::Buy, Side::Sell}) {
      const auto price = static_cast<Price>(std::llround(believed_ - sign_of(side) * away));
      send(kPatient, side, OrderType::Limit, price,
           static_cast<Quantity>(2'000 + others / 10 + between(0, 1'500)));
    }
  }
  const AuctionResult result = book_.close_auction(static_cast<Price>(std::llround(mid_)));
  settle(result.result.trades, std::nullopt);
  if (result.price) mid_ = static_cast<double>(result.price->price);
  closed_ = true;
}

void TradingDay::step(int count) {
  for (; count > 0 && !closed_; --count) {
    if (step_ == 0) {
      bars_.push_back({});
      const AuctionResult open = book_.close_auction(static_cast<Price>(std::llround(value_)));
      settle(open.result.trades, std::nullopt);
      for (std::size_t i = 0; i < kMakerCount; ++i) make(i);
    }
    if (step_ >= kSteps) {
      close();
      return;
    }
    think();
    // The order in which they act changes, so that none is always first.
    const int first = between(0, 3);
    for (int i = 0; i < 4; ++i) {
      const auto which = static_cast<std::size_t>((first + i) % 4);
      if (uniform() < 0.45) make(which);
      if (i == 1) flow();
      if (i == 2) patient();
    }
    const auto turn = static_cast<std::size_t>(step_ % kStepsPerSecond);
    if (turn < kAgents) {
      // The turn also moves round, every second.
      act((turn + static_cast<std::size_t>(step_ / kStepsPerSecond)) % kAgents);
    }
    ++step_;
    look();
    if (step_ % (60 * kStepsPerSecond) == 0 && step_ < kSteps) {
      const Price last = bars_.back().close;
      bars_.push_back({last, last, last, last, 0});
    }
  }
}

std::string TradingDay::json(bool with_queues) const {
  std::ostringstream out;
  out.precision(12);
  out << "{\"step\":" << step_ << ",\"done\":" << (closed_ ? "true" : "false") << ",\"mid\":" << mid_
      << ",\"requests\":" << requests_ << ",\"trades\":" << trades_ << ",\"news\":[";
  bool first = true;
  for (const News& n : news_) {
    if (n.step >= step_) break;
    out << (first ? "" : ",") << '[' << n.step << ",\"" << n.headline << "\"]";
    first = false;
  }
  out << "],\"agents\":[";
  for (std::size_t i = 0; i < kAgents; ++i) {
    const Account& a = accounts_[i + 1];
    out << (i ? "," : "") << "{\"position\":" << a.position << ",\"profit\":" << profit(i)
        << ",\"fees\":" << static_cast<double>(a.fees) / 1000 << ",\"made\":" << a.made
        << ",\"taken\":" << a.taken << ",\"most\":" << most_shares(i) << '}';
  }
  out << "],\"book\":[";
  for (const Side side : {Side::Buy, Side::Sell}) {
    out << (side == Side::Buy ? "[" : ",[");
    first = true;
    for (const LevelInfo& level : book_.depth(side, with_queues ? 30 : 5)) {
      out << (first ? "" : ",") << '[' << level.price << ',' << level.quantity << ']';
      first = false;
    }
    out << ']';
  }
  out << ']';
  if (with_queues) {
    // The competitors' own orders: [agent, side, price, shares, shares ahead].
    out << ",\"orders\":[";
    first = true;
    TotalQuantity ahead = 0;
    std::optional<std::pair<Side, Price>> level;
    for (const auto& [order, displayed] : book_.resting_orders()) {
      if (level != std::pair{order.side, order.price}) level = {order.side, order.price}, ahead = 0;
      if (order.trader >= 1 && order.trader <= kAgents) {
        out << (first ? "" : ",") << '[' << order.trader - 1 << ',' << static_cast<int>(order.side)
            << ',' << order.price << ',' << displayed << ',' << ahead << ']';
        first = false;
      }
      ahead += displayed;
    }
    out << ']';
  }
  out << '}';
  return out.str();
}

}  // namespace orderbook
