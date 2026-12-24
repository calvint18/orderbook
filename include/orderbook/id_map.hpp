#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

namespace orderbook {

// Hash map from 64-bit id to 32-bit slot: open addressing, linear probing, at
// most half full. Unlike std::unordered_map it does not allocate per entry.
//
// It grows without long pauses: a full table is kept beside its replacement,
// and each insert moves a few entries across until the old one is empty.
class IdMap {
 public:
  using Key = std::uint64_t;
  using Value = std::uint32_t;
  static constexpr Value kNone = UINT32_MAX;  // not storable; means "absent"

  std::size_t size() const { return table_.size() + old_.size(); }

  Value find(Key key) const {
    const Value value = table_.find(key);
    return value == kNone && old_.size() != 0 ? old_.find(key) : value;
  }

  // `key` must be absent.
  void insert(Key key, Value value) {
    if (old_.size() != 0) {
      migrate(kStep);
    } else if (table_.full()) {
      grow(table_.capacity() == 0 ? 16 : table_.capacity() * 2);
    }
    table_.insert(key, value);
  }

  void erase(Key key) {
    if (!table_.erase(key) && old_.size() != 0) old_.erase(key);
  }

  void reserve(std::size_t count) {
    std::size_t capacity = 16;
    while (capacity < count * 2) capacity *= 2;
    migrate(old_.capacity());
    if (capacity <= table_.capacity()) return;
    grow(capacity);
    migrate(old_.capacity());
  }

 private:
  class Table {
   public:
    Table() = default;
    explicit Table(std::size_t capacity)
        : entries_(static_cast<Entry*>(std::calloc(capacity, sizeof(Entry)))),
          capacity_(capacity) {
      if (!entries_) throw std::bad_alloc();
    }
    Table(const Table& other) {
      if (other.capacity_ == 0) return;
      *this = Table(other.capacity_);
      std::memcpy(entries_.get(), other.entries_.get(), capacity_ * sizeof(Entry));
      size_ = other.size_;
    }
    Table(Table&& other) noexcept
        : entries_(std::move(other.entries_)),
          capacity_(std::exchange(other.capacity_, 0)),
          size_(std::exchange(other.size_, 0)) {}
    Table& operator=(Table other) noexcept {
      std::swap(entries_, other.entries_);
      std::swap(capacity_, other.capacity_);
      std::swap(size_, other.size_);
      return *this;
    }

    std::size_t size() const { return size_; }
    std::size_t capacity() const { return capacity_; }
    bool full() const { return (size_ + 1) * 2 > capacity_; }

    Value find(Key key) const {
      return size_ == 0 ? kNone : entries_[locate(key)].stored - 1;  // 0 - 1 is kNone
    }

    void insert(Key key, Value value) {
      entries_[locate(key)] = {key, value + 1};
      ++size_;
    }

    bool erase(Key key) {
      if (size_ == 0) return false;
      const std::size_t i = locate(key);
      if (entries_[i].stored == 0) return false;
      erase_at(i);
      return true;
    }

    // Moves whatever is at position `i` to `target`, until nothing is.
    void drain(std::size_t i, Table& target) {
      while (entries_[i].stored != 0) {
        target.insert(entries_[i].key, entries_[i].stored - 1);
        erase_at(i);
      }
    }

   private:
    struct Entry {
      Key key;
      Value stored;  // value + 1, so that zeroed memory is an empty table
    };
    struct Free {
      void operator()(Entry* p) const { std::free(p); }
    };

    std::size_t mask() const { return capacity_ - 1; }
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
      while (entries_[i].stored != 0 && entries_[i].key != key) i = next(i);
      return i;
    }

    // Shifts later entries back, so there are no tombstones to clean up.
    void erase_at(std::size_t hole) {
      for (std::size_t i = next(hole); entries_[i].stored != 0; i = next(i)) {
        // Move an entry back only if the hole is on its probe path.
        if (((i - home(entries_[i].key)) & mask()) >= ((i - hole) & mask())) {
          entries_[hole] = entries_[i];
          hole = i;
        }
      }
      entries_[hole].stored = 0;
      --size_;
    }

    std::unique_ptr<Entry[], Free> entries_;
    std::size_t capacity_ = 0;  // zero or a power of two
    std::size_t size_ = 0;
  };

  // Growing doubles a table of C positions that holds C/2 entries, so the new
  // one is full after C/2 more inserts. Moving more than 2 positions per insert
  // therefore always finishes in time.
  static constexpr std::size_t kStep = 8;

  void grow(std::size_t capacity) {
    old_ = std::exchange(table_, Table(capacity));
    position_ = 0;
  }

  void migrate(std::size_t positions) {
    for (; positions > 0 && old_.size() != 0; --positions) old_.drain(position_++, table_);
    if (old_.size() == 0 && old_.capacity() != 0) old_ = Table();
  }

  Table table_;
  Table old_;  // only while growing
  std::size_t position_ = 0;  // everything in old_ before this has been moved
};

}  // namespace orderbook
