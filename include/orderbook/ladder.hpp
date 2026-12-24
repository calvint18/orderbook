#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace orderbook {

// The price levels of one side, sorted by price, with an integer for each.
//
// Most activity is at the best price, so a sorted array with that end at the
// back is fast. But real books have thousands of levels, and new ones often
// appear far from the best price, where an array has to move everything in
// between. So the array is cut into blocks of up to kBlock levels: an insertion
// moves entries of one block, and sometimes the short list of blocks.
class Ladder {
 public:
  using Price = std::int64_t;
  using Value = std::uint32_t;
  struct Ref {
    Price price;
    Value value;
  };

  explicit Ladder(bool highest_is_best) : flip_(highest_is_best ? 0 : -1) {}

  bool empty() const { return list_.empty(); }

  Ref best() const {
    const Block& block = blocks_[list_.back().block];
    return ref(block.entries[block.size - 1]);
  }

  void pop_best() {
    Block& block = blocks_[list_.back().block];
    if (--block.size == 0) {
      free_.push_back(list_.back().block);
      list_.pop_back();
    } else {
      list_.back().last = block.entries[block.size - 1].key;
    }
  }

  // Returns the value at this price. If there is no such level yet, adds one
  // with the value that `make` returns.
  template <class Make>
  Value find_or_add(Price price, Make make) {
    const Price key = price ^ flip_;
    if (list_.empty()) list_.push_back({key, new_block()});
    std::size_t at = block_for(key);
    if (at == list_.size()) --at;  // better than every level: goes into the last block
    Entry* place = find(at, key);
    Block* block = &blocks_[list_[at].block];
    if (place != block->entries.data() + block->size && place->key == key) return place->value;

    const Value value = make();
    if (block->size == kBlock) {
      split(at);
      if (key > list_[at].last) ++at;
      block = &blocks_[list_[at].block];
      place = find(at, key);
    }
    Entry* const end = block->entries.data() + block->size;
    std::move_backward(place, end, end + 1);
    *place = {key, value};
    ++block->size;
    list_[at].last = block->entries[block->size - 1].key;
    return value;
  }

  void erase(Price price) {  // must exist
    const Price key = price ^ flip_;
    const std::size_t at = block_for(key);
    Block& block = blocks_[list_[at].block];
    Entry* const place = find(at, key);
    std::move(place + 1, block.entries.data() + block.size, place);
    if (--block.size == 0) {
      free_.push_back(list_[at].block);
      list_.erase(list_.begin() + static_cast<std::ptrdiff_t>(at));
    } else {
      list_[at].last = block.entries[block.size - 1].key;
    }
  }

  // Calls `visit` for each level, best first, until it returns false.
  template <class Visit>
  void each(Visit visit) const {
    for (std::size_t i = list_.size(); i-- > 0;) {
      const Block& block = blocks_[list_[i].block];
      for (std::size_t j = block.size; j-- > 0;) {
        if (!visit(ref(block.entries[j]))) return;
      }
    }
  }

 private:
  static constexpr std::size_t kBlock = 64;

  // Keys are prices, or their complements where the lowest price is best, so
  // that a better price always has a higher key.
  struct Entry {
    Price key;
    Value value;
  };
  struct Block {
    std::size_t size = 0;
    std::array<Entry, kBlock> entries;
  };
  struct Item {
    Price last;  // highest key in the block
    std::uint32_t block;
  };

  Ref ref(const Entry& entry) const { return {entry.key ^ flip_, entry.value}; }

  // First block whose highest key is at least `key`.
  std::size_t block_for(Price key) const {
    const std::size_t size = list_.size();
    if (size < 2 || key > list_[size - 2].last) return key > list_.back().last ? size : size - 1;
    return static_cast<std::size_t>(
        std::partition_point(list_.begin(), list_.end(),
                             [&](const Item& item) { return item.last < key; }) -
        list_.begin());
  }

  // First entry in that block whose key is at least `key`, or its end.
  Entry* find(std::size_t at, Price key) {
    Block& block = blocks_[list_[at].block];
    Entry* const begin = block.entries.data();
    return std::partition_point(begin, begin + block.size,
                                [&](const Entry& entry) { return entry.key < key; });
  }

  std::uint32_t new_block() {
    if (free_.empty()) {
      blocks_.emplace_back();
      return static_cast<std::uint32_t>(blocks_.size() - 1);
    }
    const std::uint32_t block = free_.back();
    free_.pop_back();
    return block;
  }

  // Moves the upper half of a full block to a new one after it.
  void split(std::size_t at) {
    const std::uint32_t added = new_block();  // may move blocks_
    Block& from = blocks_[list_[at].block];
    Block& to = blocks_[added];
    std::copy(from.entries.begin() + kBlock / 2, from.entries.end(), to.entries.begin());
    to.size = kBlock / 2;
    from.size = kBlock / 2;
    list_.insert(list_.begin() + static_cast<std::ptrdiff_t>(at) + 1, {list_[at].last, added});
    list_[at].last = from.entries[from.size - 1].key;
  }

  Price flip_;
  std::vector<Item> list_;  // from worst to best
  std::vector<Block> blocks_;
  std::vector<std::uint32_t> free_;
};

}  // namespace orderbook
