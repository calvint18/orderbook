#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace orderbook {

// Hash map from 64-bit id to 32-bit slot: open addressing, linear probing, at
// most half full. Unlike std::unordered_map it does not allocate per entry.
// Erasing shifts later entries back, so there are no tombstones to clean up.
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

  Value find(Key key) const {
    if (size_ == 0) return kNone;
    return entries_[locate(key)].value;
  }

  // `key` must be absent.
  void insert(Key key, Value value) {
    if ((size_ + 1) * 2 > entries_.size()) rehash(entries_.empty() ? 16 : entries_.size() * 2);
    entries_[locate(key)] = {key, value};
    ++size_;
  }

  void erase(Key key) {
    if (size_ == 0) return;
    std::size_t hole = locate(key);
    if (entries_[hole].value == kNone) return;
    for (std::size_t i = next(hole); entries_[i].value != kNone; i = next(i)) {
      // Move an entry back only if the hole is on its probe path.
      if (((i - home(entries_[i].key)) & mask()) >= ((i - hole) & mask())) {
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
    Key key = 0;
    Value value = kNone;
  };

  std::size_t mask() const { return entries_.size() - 1; }
  std::size_t next(std::size_t i) const { return (i + 1) & mask(); }

  // Ids are usually handed out in sequence, so each run of kRun neighbours
  // is contiguous in memory. The runs themselves are spread by the splitmix64
  // finalizer, so other patterns do not pile up.
  static constexpr Key kRun = 8;
  std::size_t home(Key id) const {
    Key key = id / kRun;
    key = (key ^ (key >> 30)) * 0xbf58476d1ce4e5b9u;
    key = (key ^ (key >> 27)) * 0x94d049bb133111ebu;
    key ^= key >> 31;
    return static_cast<std::size_t>(key * kRun + id % kRun) & mask();
  }

  // Index of the key, or of the empty entry where it would go.
  std::size_t locate(Key key) const {
    std::size_t i = home(key);
    while (entries_[i].value != kNone && entries_[i].key != key) i = next(i);
    return i;
  }

  void rehash(std::size_t capacity) {
    std::vector<Entry> old = std::exchange(entries_, std::vector<Entry>(capacity));
    for (const Entry& e : old) {
      if (e.value != kNone) entries_[locate(e.key)] = e;
    }
  }

  std::vector<Entry> entries_;  // size is zero or a power of two
  std::size_t size_ = 0;
};

}  // namespace orderbook
