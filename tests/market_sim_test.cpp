// The simulated market must keep honest accounts and react the way it claims.
#include <cmath>

#include "check.hpp"
#include "orderbook/market_sim.hpp"

using namespace orderbook;

namespace {

// Every trade has a buyer and a seller, so shares and money only move around.
void check_accounts(const MarketSim& sim) {
  std::int64_t position = 0, cash = 0;
  std::uint64_t traded = 0;
  for (TraderId t = 1; t <= MarketSim::kTraders; ++t) {
    position += sim.account(t).position;
    cash += sim.account(t).cash;
    traded += sim.account(t).traded;
  }
  CHECK(position == 0 && cash == 0 && traded % 2 == 0);
  const auto bid = sim.book().best_bid();
  const auto ask = sim.book().best_ask();
  CHECK(sim.halted() || !bid || !ask || *bid < *ask);
}

// Over the steps with both a buyer and a seller; `share` is how many had both.
double average_spread(MarketSim& sim, int steps, double& share) {
  double sum = 0;
  int seen = 0;
  for (int i = 0; i < steps; ++i) {
    sim.step();
    const auto bid = sim.book().best_bid();
    const auto ask = sim.book().best_ask();
    if (bid && ask) sum += static_cast<double>(*ask - *bid), ++seen;
  }
  CHECK(seen > 0);
  share += static_cast<double>(seen) / steps;
  return sum / seen;
}

void random_use(std::uint32_t seed) {
  MarketSim sim(seed);
  std::mt19937 rng(seed);
  const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
  for (int i = 0; i < 4000; ++i) {
    sim.step(1 + pick(4));
    switch (pick(40)) {
      case 0: sim.set_active(static_cast<TraderId>(1 + pick(7)), pick(3) > 0); break;
      case 1: sim.news(pick(81) - 40); break;
      case 2: sim.fund_sells(static_cast<Quantity>(pick(6000))); break;
      case 3: sim.halt(pick(100)); break;
      case 4:
      case 5: {
        const Side side = pick(2) ? Side::Buy : Side::Sell;
        const auto price = static_cast<Price>(sim.mid()) + pick(21) - 10;
        sim.place(side, pick(3) ? OrderType::Limit : OrderType::Market, price,
                  static_cast<Quantity>(pick(500)));
        break;
      }
      case 6: sim.cancel(static_cast<OrderId>(pick(5000))); break;
      case 7: CHECK(sim.json().front() == '{'); break;
    }
    check_accounts(sim);
  }
  CHECK(sim.trades() > 100);
}

}  // namespace

int main() {
  for (std::uint32_t seed = 0; seed < 25; ++seed) random_use(seed);

  double value_gap = 0, normal = 0, without_makers = 0;
  double makers = 0, informed = 0, both_sides = 0, both_sides_without = 0;
  constexpr int kSeeds = 20;
  for (std::uint32_t seed = 1; seed <= kSeeds; ++seed) {
    MarketSim sim(seed), same(seed);
    normal += average_spread(sim, 10'000, both_sides);
    same.step(10'000);
    CHECK(sim.json() == same.json());  // repeatable
    value_gap += std::abs(sim.mid() - sim.value());
    makers += static_cast<double>(sim.profit(MarketSim::TightMaker) +
                                  sim.profit(MarketSim::WideMaker));
    informed += static_cast<double>(sim.profit(MarketSim::Informed));

    MarketSim news(seed);
    news.news(60);
    news.step(3'000);
    CHECK(std::abs(news.mid() - news.value()) < 25);  // the price finds it

    sim.set_active(MarketSim::TightMaker, false);
    sim.set_active(MarketSim::WideMaker, false);
    without_makers += average_spread(sim, 5'000, both_sides_without);

    MarketSim sold(seed);
    sold.fund_sells(5'000);
    sold.step(8'000);
    CHECK(sold.account(MarketSim::Fund).position < 0);

    MarketSim halted(seed);
    halted.halt(300);
    CHECK(halted.halted());
    halted.step(299);
    CHECK(halted.halted());
    halted.step(1);
    CHECK(!halted.halted());
    check_accounts(halted);
  }
  std::cout << "spread " << normal / kSeeds << ", without makers " << without_makers / kSeeds
            << "; price from value " << value_gap / kSeeds << "; profit in dollars: makers "
            << makers / kSeeds / 100 << ", informed " << informed / kSeeds / 100 << '\n';
  std::cout << "both sides present " << both_sides / kSeeds << ", without makers "
            << both_sides_without / kSeeds << '\n';
  CHECK(both_sides / kSeeds > 0.99 && both_sides_without / kSeeds < 0.8);
  CHECK(without_makers > 1.5 * normal);
  CHECK(value_gap / kSeeds < 8);
  CHECK(informed > 0);
}
