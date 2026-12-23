#include <random>
#include <unordered_map>

#include "check.hpp"
#include "orderbook/id_map.hpp"

using orderbook::IdMap;

int main() {
  IdMap empty;
  CHECK(empty.find(1) == IdMap::kNone);
  empty.erase(1);
  empty.reserve(1000);
  CHECK(empty.size() == 0 && empty.find(0) == IdMap::kNone);

  // Dense, strided and random keys against std::unordered_map.
  for (std::uint64_t stride : {1ull, 1ull << 32, 0x9e3779b97f4a7c15ull}) {
    std::mt19937_64 rng(stride);
    IdMap map;
    std::unordered_map<std::uint64_t, std::uint32_t> model;
    for (std::uint32_t step = 0; step < 100'000; ++step) {
      const std::uint64_t key = (rng() % 500) * stride;  // includes key 0
      const auto it = model.find(key);
      CHECK(map.find(key) == (it == model.end() ? IdMap::kNone : it->second));
      if (it == model.end()) {
        map.insert(key, step);
        model.emplace(key, step);
      } else {
        map.erase(key);
        model.erase(it);
      }
      CHECK(map.size() == model.size());
      if (step % 1000 == 0) {
        for (const auto& [k, v] : model) CHECK(map.find(k) == v);
      }
    }
  }
  std::cout << "id map matched std::unordered_map\n";
}
