#include <random>
#include <unordered_map>
#include <vector>

#include "check.hpp"
#include "orderbook/id_map.hpp"

using orderbook::IdMap;

namespace {

// As the book does: remembers which key each value belongs to.
struct Keyed {
  IdMap map;
  std::unordered_map<std::uint32_t, std::uint64_t> key_of;

  std::uint32_t find(std::uint64_t key) const {
    return map.find(key, [&](std::uint32_t value) { return key_of.at(value) == key; });
  }
  void insert(std::uint64_t key, std::uint32_t value) {
    map.insert(key, value);
    key_of[value] = key;
  }
  void erase(std::uint64_t key) { map.erase(key, find(key)); }
};

// The table keeps 32 bits of each hash. Among this many keys, some pairs share
// them: about 300,000^2 / 2^33, or 10.
void tells_apart_ids_with_the_same_hash() {
  constexpr std::uint32_t kKeys = 300'000;
  std::mt19937_64 rng(1);
  Keyed keyed;
  std::vector<std::uint64_t> keys;
  for (std::uint32_t i = 0; i < kKeys; ++i) {
    keys.push_back(rng());
    keyed.insert(keys.back(), i);
  }
  int shared = 0;
  for (std::uint32_t i = 0; i < kKeys; ++i) {
    CHECK(keyed.find(keys[i]) == i);
    // Refusing every slot shows how many it has to ask about.
    int asked = 0;
    CHECK(keyed.map.find(keys[i], [&](std::uint32_t) { return ++asked, false; }) == IdMap::kNone);
    CHECK(asked >= 1);
    shared += asked > 1;
  }
  CHECK(shared >= 2);
  for (std::uint32_t i = 0; i < kKeys; i += 2) keyed.erase(keys[i]);
  for (std::uint32_t i = 0; i < kKeys; ++i) CHECK(keyed.find(keys[i]) == (i % 2 ? i : IdMap::kNone));
}

}  // namespace

int main() {
  Keyed empty;
  CHECK(empty.find(1) == IdMap::kNone);
  empty.map.reserve(1000);
  CHECK(empty.map.size() == 0 && empty.find(0) == IdMap::kNone);

  // Copies and moves at every stage of growth.
  Keyed growing;
  for (std::uint32_t i = 0; i < 3000; ++i) {
    growing.insert(i * 7, i);
    if (i % 3 == 0) growing.erase(i / 3 * 7);
    if (i % 37 == 0) {
      const Keyed copy = growing;
      Keyed source = growing;
      const Keyed moved{std::move(source.map), source.key_of};
      CHECK(source.map.size() == 0 && source.find(i * 7) == IdMap::kNone);  // NOLINT
      for (std::uint32_t k = 0; k <= i; ++k) {
        const auto expected = k <= i / 3 ? IdMap::kNone : k;
        CHECK(growing.find(k * 7) == expected);
        CHECK(copy.find(k * 7) == expected && moved.find(k * 7) == expected);
      }
    }
  }
  growing.map.reserve(10'000);
  CHECK(growing.find(2999 * 7) == 2999 && growing.map.size() == 2000);

  // Dense, strided and random keys against std::unordered_map.
  for (std::uint64_t stride : {1ull, 1ull << 32, 0x9e3779b97f4a7c15ull}) {
    std::mt19937_64 rng(stride);
    Keyed map;
    std::unordered_map<std::uint64_t, std::uint32_t> model;
    for (std::uint32_t step = 0; step < 100'000; ++step) {
      const std::uint64_t key = (rng() % (step < 50'000 ? 500 : 40'000)) * stride;  // includes key 0
      const auto it = model.find(key);
      CHECK(map.find(key) == (it == model.end() ? IdMap::kNone : it->second));
      if (it == model.end()) {
        map.insert(key, step);
        model.emplace(key, step);
      } else {
        map.erase(key);
        model.erase(it);
      }
      CHECK(map.map.size() == model.size());
      if (step % 1000 == 0) {
        for (const auto& [k, v] : model) CHECK(map.find(k) == v);
      }
    }
  }
  tells_apart_ids_with_the_same_hash();
  std::cout << "id map matched std::unordered_map\n";
}
