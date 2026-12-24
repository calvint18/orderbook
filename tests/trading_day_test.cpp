// A simulated day must keep honest accounts, repeat exactly, treat competitors
// like everyone else, and look like the real days that itch_stats measured.
#include <atomic>
#include <cmath>
#include <future>
#include <mutex>
#include <random>

#include "check.hpp"
#include "orderbook/trading_day.hpp"

using namespace orderbook;
using Plan = TradingDay::Plan;
using Urgency = TradingDay::Urgency;

namespace {

void finish(TradingDay& day) {
  while (!day.done()) day.step(10'000);
}

// Random plans, including ones that ask for far too much.
void any_plans(std::uint32_t seed) {
  std::mt19937 rng(seed);
  const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
  TradingDay day(seed), same(seed);
  while (!day.done()) {
    Plan plan;
    plan.target = pick(3) ? pick(8'000) - 4'000 : pick(2'000'000) - 1'000'000;
    plan.urgency = static_cast<Urgency>(pick(3));
    if (pick(4) == 0) plan.limit = static_cast<Price>(day.mid()) + pick(41) - 20;
    if (pick(3) == 0) plan.quote_spread = 1 + pick(8), plan.quote_size = static_cast<Quantity>(1 + pick(400));
    const auto agent = static_cast<std::size_t>(pick(8));
    const int delay = pick(100), steps = 1 + pick(6'000);
    day.set_plan(agent, plan, delay), same.set_plan(agent, plan, delay);
    day.step(steps), same.step(steps);
    CHECK(day.balanced());
    for (std::size_t i = 0; i < TradingDay::kAgents; ++i) {
      // The price can move after buying up to the limit, so allow a little over.
      CHECK(std::abs(day.account(i + 1).position) <= day.most_shares(i) * 11 / 10 + 300);
    }
  }
  CHECK(day.json(true) == same.json(true));
  for (std::size_t i = 1; i <= TradingDay::kAgents; ++i) CHECK(day.account(i).position == 0);
}

}  // namespace

int main() {
  for (int i = 0; i <= 10'000; ++i) {
    const double x = i / 10'000.0;
    CHECK(std::abs(same_math::cos_turn(x) - std::cos(6.283185307179586 * x)) < 1e-13);
    const double y = x * 60 - 30;
    CHECK(std::abs(same_math::exp(y) / std::exp(y) - 1) < 1e-13);
    if (i) CHECK(std::abs(same_math::log(x * 5) - std::log(x * 5)) < 1e-13);
  }


  constexpr int kDays = 8;
  double spread = 0, trades = 0, cancels = 0, volatility = 0, clustering = 0, sign = 0, open = 0;
  double rushed = 0, patient = 0, quoting = 0, moved = 0;
  std::mutex adding;
  const auto measure = [&](std::uint32_t seed) {
    TradingDay quiet(seed);
    quiet.step(60'000);
    const double before = quiet.mid();
    finish(quiet);
    const auto s = quiet.stats().summary();
    std::unique_lock lock(adding);
    spread += s.spread / kDays, trades += s.trades / kDays, cancels += s.cancels / kDays;
    volatility += s.volatility / kDays, clustering += s.clustering / kDays;
    sign += s.sign / kDays, open += s.open / kDays;
    for (std::size_t i = 0; i < TradingDay::kAgents; ++i) CHECK(quiet.profit(i) == 0);
    lock.unlock();

    // Buying a lot at once pushes the price up and costs more than waiting.
    TradingDay buying(seed);
    buying.step(54'000);
    Plan plan;
    plan.target = 6'000;
    plan.urgency = Urgency::Aggressive;
    buying.set_plan(0, plan);
    buying.step(6'000);
    CHECK(buying.account(1).position == 6'000);
    CHECK(buying.account(1).fees > 0 && buying.account(1).made == 0);

    // Going in and out all day: paying the spread must cost more than earning it.
    for (const Urgency urgency : {Urgency::Aggressive, Urgency::Passive}) {
      TradingDay churn(seed);
      for (int i = 0; i < 38; ++i) {
        plan.urgency = urgency;
        plan.target = i % 2 ? -1'000 : 1'000;
        churn.set_plan(0, plan);
        churn.step(6'000);
      }
      finish(churn);
      const std::lock_guard add(adding);
      (urgency == Urgency::Passive ? patient : rushed) += churn.profit(0) / kDays;
    }
    TradingDay maker(seed);
    Plan quote;
    quote.quote_spread = 3, quote.quote_size = 100;
    maker.set_plan(0, quote);
    finish(maker);
    CHECK(maker.account(1).made > maker.account(1).taken);
    lock.lock();
    moved += (buying.mid() - before) / kDays;
    quoting += maker.profit(0) / kDays;
  };
  // Days do not affect each other, so four at a time can run side by side.
  std::atomic<std::uint32_t> next = 1;
  std::vector<std::future<void>> workers;
  for (int i = 0; i < 4; ++i) {
    workers.push_back(std::async(std::launch::async, [&] {
      for (std::uint32_t seed = next++; seed <= kDays + 3; seed = next++) {
        if (seed <= kDays) measure(seed);
        else any_plans(seed + 100);
      }
    }));
  }
  for (auto& worker : workers) worker.get();
  std::cout << "spread " << spread << ", trades a minute " << trades << ", cancels an order "
            << cancels << ", volatility " << volatility << ", clustering " << clustering
            << ", direction " << sign << ", open " << open << '\n'
            << "buying 6,000 moves the price " << moved << " cents; average profit: in and out fast "
            << rushed << ", patiently " << patient << ", quoting both sides " << quoting << '\n';
  // Wide enough for AAPL, AMZN and MSFT on 9 December 2025.
  CHECK(spread > 1.2 && spread < 5.5);
  CHECK(trades > 60 && trades < 120);
  CHECK(cancels > 0.85 && cancels < 0.97);
  CHECK(volatility > 3 && volatility < 6);
  CHECK(clustering > 0.1 && clustering < 0.4);
  CHECK(sign > 0.25 && sign < 0.55);
  CHECK(open > 2 && open < 5);
  CHECK(moved > 1 && moved < 15);
  CHECK(rushed < patient);
}
