// Runs random operations through Ladder and std::map, with enough levels to
// split and empty its blocks.
#include <limits>
#include <map>
#include <random>

#include "check.hpp"
#include "orderbook/ladder.hpp"

using orderbook::Ladder;

namespace {

void compare(const Ladder& ladder, const std::map<std::int64_t, std::uint32_t>& model, bool high) {
  CHECK(ladder.empty() == model.empty());
  std::size_t seen = 0;
  auto up = model.begin();
  auto down = model.rbegin();
  ladder.each([&](const Ladder::Ref& ref) {
    const auto& [price, value] = high ? *down++ : *up++;
    CHECK(ref.price == price && ref.value == value);
    return ++seen < model.size();
  });
  CHECK(seen == model.size());
}

}  // namespace

int main() {
  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
  std::size_t largest = 0;
  for (unsigned seed = 0; seed < 20; ++seed) {
    std::mt19937 rng(seed);
    const bool high = seed % 2 == 0;
    Ladder ladder(high);
    std::map<std::int64_t, std::uint32_t> model;
    const auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    for (std::uint32_t step = 0; step < 30'000; ++step) {
      // Grows for a while, then shrinks, and so on.
      const bool growing = step / 5'000 % 2 == 0;
      const int action = pick(0, 9);
      if (action < (growing ? 7 : 3)) {
        std::int64_t price = pick(-3000, 3000);
        if (pick(0, 500) == 0) price = pick(0, 1) ? kMax : kMin;
        const auto value = ladder.find_or_add(price, [&] { return step; });
        CHECK(value == model.try_emplace(price, step).first->second);
      } else if (!model.empty() && action < 9) {
        auto it = model.lower_bound(pick(-3000, 3000));
        if (it == model.end()) it = model.begin();
        ladder.erase(it->first);
        model.erase(it);
      } else if (!model.empty()) {
        const auto it = high ? std::prev(model.end()) : model.begin();
        CHECK(ladder.best().price == it->first && ladder.best().value == it->second);
        ladder.pop_best();
        model.erase(it);
      }
      if (step % 100 == 0) compare(ladder, model, high);
      if (step % 7'000 == 0) {  // copies are independent
        Ladder copy = ladder;
        ladder.find_or_add(5000, [] { return 1u; });
        compare(copy, model, high);
        ladder = copy;
      }
      largest = std::max(largest, model.size());
    }
    while (!model.empty()) {
      const auto it = high ? std::prev(model.end()) : model.begin();
      CHECK(ladder.best().price == it->first);
      ladder.pop_best();
      model.erase(it);
    }
    CHECK(ladder.empty());
  }
  CHECK(largest > 1000);
  std::cout << "ladder tests passed, up to " << largest << " levels\n";
}
