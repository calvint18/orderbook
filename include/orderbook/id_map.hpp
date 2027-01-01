#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace orderbook {

// Hash map from 64-bit id to 32-bit slot: open addressing, linear probing, at
// most half full. Unlike std::unordered_map it does not allocate per entry.
// Erasing shifts later entries back, so there are no tombstones to clean up.
//
// The slowest orders spend most of their time waiting for this table to come
// from memory. So an entry is only 8 bytes, half of the id's hash and the slot,
// and more of the table stays in the cache. Different ids can share that half, so
// whoever owns the slots has to say whether one really belongs to the id.
class IdMap {
 public:
  using Key = std::uint64_t;
  using Value = std::uint32_t;
  static constexpr Value kNone = UINT32_MAX;  // not storable; means "absent"

  IdMap() = default;
  IdMap(const IdMap&) = default;
  IdMap& operator=(const IdMap&) = default;
  // The default moves would leave size_ behind without its entries.
  IdMap(IdMap&& other) noexcept
      : entries_(std::exchange(other.entries_, {})), size_(std::exchange(other.size_, 0)) {}
  IdMap& operator=(IdMap&& other) noexcept {
    entries_ = std::exchange(other.entries_, {});
    size_ = std::exchange(other.size_, 0);
    return *this;
  }

  std::size_t size() const { return size_; }

  // `holds(value)` says whether that slot belongs to the key.
  template <class Holds>
  Value find(Key key, Holds holds) const {
    if (size_ == 0) return kNone;
    const std::uint32_t hash = hash_of(key);
    for (std::size_t i = hash & mask();; i = next(i)) {
      const Entry& entry = entries_[i];
      if (entry.value == kNone || (entry.hash == hash && holds(entry.value))) return entry.value;
    }
  }

  // `key` must be absent.
  void insert(Key key, Value value) {
    if ((size_ + 1) * 2 > entries_.size()) rehash(entries_.empty() ? 16 : entries_.size() * 2);
    place({hash_of(key), value});
    ++size_;
  }

  // `key` must be there, with this value.
  void erase(Key key, Value value) {
    std::size_t hole = hash_of(key) & mask();
    while (entries_[hole].value != value) hole = next(hole);
    for (std::size_t i = next(hole); entries_[i].value != kNone; i = next(i)) {
      // Move an entry back only if the hole is on its probe path.
      if (((i - entries_[i].hash) & mask()) >= ((i - hole) & mask())) {
        entries_[hole] = entries_[i];
        hole = i;
      }
    }
    entries_[hole].value = kNone;
    --size_;
  }

  void reserve(std::size_t count) {
    std::size_t capacity = 16;
    while (capacity < count * 2) capacity *= 2;
    if (capacity > entries_.size()) rehash(capacity);
  }

 private:
  struct Entry {
    std::uint32_t hash = 0;  // its low bits are where the search starts
    Value value = kNone;
  };

  std::size_t mask() const { return entries_.size() - 1; }
  std::size_t next(std::size_t i) const { return (i + 1) & mask(); }

  // Ids are usually handed out in sequence, so each run of kRun neighbours
  // is contiguous in memory: 128 bytes, as many processors load cache lines in
  // pairs. The runs themselves are spread by the splitmix64 finalizer, so other
  // patterns do not pile up.
  static constexpr Key kRun = 16;
  static std::uint32_t hash_of(Key id) {
    Key key = id / kRun;
    key = (key ^ (key >> 30)) * 0xbf58476d1ce4e5b9u;
    key = (key ^ (key >> 27)) * 0x94d049bb133111ebu;
    key ^= key >> 31;
    return static_cast<std::uint32_t>(key * kRun + id % kRun);
  }

  void place(Entry entry) {
    std::size_t i = entry.hash & mask();
    while (entries_[i].value != kNone) i = next(i);
    entries_[i] = entry;
  }

  void rehash(std::size_t capacity) {
    const std::vector<Entry> old = std::exchange(entries_, std::vector<Entry>(capacity));
    for (const Entry& e : old) {
      if (e.value != kNone) place(e);
    }
  }

  std::vector<Entry> entries_;  // size is zero or a power of two
  std::size_t size_ = 0;
};

}  // namespace orderbook
