#pragma once

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <new>
#include <vector>

#include "orderbook/order_book.hpp"

namespace orderbook {

// Follows one stock's book from a feed, as a trading firm does. The exchange has
// already matched the orders, so this keeps only what a strategy reads: the
// shares at each price. That makes it several times faster than OrderBook.
//
// - An order is one 16-byte entry in a hash table, so finding it touches one
//   cache line in most cases.
// - Price levels are an array indexed by price, with a bitmap of the levels in
//   use, 64 to a word and three words deep. Finding the next best price takes
//   three steps, however far away it is.
// - Prices off the tick grid or beyond the array go to a small std::map.
class FeedBook {
 public:
  struct Quote {
    Price price = 0;
    TotalQuantity shares = 0;  // 0 if there are no orders on this side
  };
  // What an event did to one price level.
  struct Change {
    bool known = false;  // false if the order was not on the book, or already there
    Side side = Side::Buy;
    Price price = 0;
    std::int64_t shares = 0;  // added, or removed if negative
  };

  // Prices are in ITCH units of 1/10000 dollar, so a tick of 100 is one cent.
  explicit FeedBook(Price tick = 100, std::size_t expected_orders = 1 << 12)
      : tick_(tick), sides_{Levels(true), Levels(false)} {
    std::size_t capacity = 16;
    while (capacity < expected_orders * 2) capacity *= 2;
    resize(capacity);
  }

  Change add(OrderId id, Side side, Price price, Quantity shares) {
    // The sides share a word with the quantity, which ITCH keeps below a million.
    if (id == 0 || shares == 0 || shares > kMaxShares || price < 0 || price > UINT32_MAX) return {};
    if ((size_ + 1) * 2 > capacity()) resize(capacity() * 2);
    Entry& entry = entries_[locate(id)];
    if (entry.id == id) return {};
    entry = {id, static_cast<std::uint32_t>(price),
             shares << 1 | static_cast<std::uint32_t>(side)};
    ++size_;
    change(side, price, shares);
    return {true, side, price, shares};
  }

  // Takes shares off an order, and removes it if none are left.
  Change reduce(OrderId id, Quantity shares) {
    const std::size_t at = locate(id);
    Entry& entry = entries_[at];
    if (entry.id != id || id == 0 || shares > entry.shares()) return {};
    const Change result{true, entry.side(), entry.price, -std::int64_t{shares}};
    if (shares == entry.shares()) erase(at);
    else entry.packed -= shares << 1;
    change(result.side, result.price, result.shares);
    return result;
  }

  Change remove(OrderId id) {
    const std::size_t at = locate(id);
    const Entry entry = entries_[at];
    if (entry.id != id || id == 0) return {};
    erase(at);
    change(entry.side(), entry.price, -std::int64_t{entry.shares()});
    return {true, entry.side(), entry.price, -std::int64_t{entry.shares()}};
  }

  Quote best(Side side) const { return sides_[static_cast<int>(side)].best(tick_); }
  TotalQuantity shares_at(Side side, Price price) const {
    const Levels& levels = sides_[static_cast<int>(side)];
    if (on_grid(price)) return levels.shares[static_cast<std::size_t>(price / tick_)];
    const auto found = levels.other.find(price);
    return found == levels.other.end() ? 0 : found->second;
  }
  std::size_t size() const { return size_; }

  // Loads the memory that an event on this order will need.
  void prefetch(OrderId id) const { __builtin_prefetch(&entries_[home(id)], 1); }

 private:
  static constexpr Quantity kMaxShares = UINT32_MAX >> 1;
  static constexpr std::size_t kLevels = 64 * 64 * 64;  // up to $2,621 in cents

  struct Entry {
    OrderId id = 0;  // 0 means empty
    std::uint32_t price = 0;
    std::uint32_t packed = 0;
    Side side() const { return static_cast<Side>(packed & 1); }
    Quantity shares() const { return packed >> 1; }
  };

  struct Free {
    void operator()(void* p) const { std::free(p); }
  };
  template <class T>
  using Zeroed = std::unique_ptr<T[], Free>;
  // calloc leaves untouched pages unallocated, so an unused price costs nothing.
  template <class T>
  static Zeroed<T> zeroed(std::size_t count) {
    auto* p = static_cast<T*>(std::calloc(count, sizeof(T)));
    if (!p) throw std::bad_alloc();
    return Zeroed<T>(p);
  }

  struct Levels {
    explicit Levels(bool highest)
        : highest_is_best(highest), shares(zeroed<TotalQuantity>(kLevels)),
          used(zeroed<std::uint64_t>(kLevels / 64)) {}

    bool highest_is_best;
    Zeroed<TotalQuantity> shares;
    Zeroed<std::uint64_t> used;    // one bit for each level
    std::uint64_t groups[64] = {};  // one bit for each word of `used`
    std::uint64_t top = 0;          // one bit for each word of `groups`
    std::size_t at = 0;             // best level, if top is not 0
    std::map<Price, TotalQuantity> other;

    static std::size_t end_bit(std::uint64_t word, bool highest) {
      return static_cast<std::size_t>(highest ? 63 - std::countl_zero(word)
                                              : std::countr_zero(word));
    }
    void find_best() {
      if (!top) return;
      const std::size_t a = end_bit(top, highest_is_best);
      const std::size_t b = a << 6 | end_bit(groups[a], highest_is_best);
      at = b << 6 | end_bit(used[b], highest_is_best);
    }
    Quote best(Price tick) const {
      Quote quote;
      if (top) quote = {static_cast<Price>(at) * tick, shares[at]};
      if (other.empty()) [[likely]] return quote;
      const auto& [price, quantity] = highest_is_best ? *other.rbegin() : *other.begin();
      if (!top || (highest_is_best ? price > quote.price : price < quote.price)) {
        quote = {price, quantity};
      }
      return quote;
    }
  };

  bool on_grid(Price price) const {
    return price % tick_ == 0 && price / tick_ < static_cast<Price>(kLevels);
  }

  void change(Side side, Price price, std::int64_t shares) {
    Levels& levels = sides_[static_cast<int>(side)];
    if (!on_grid(price)) [[unlikely]] {
      const auto place = levels.other.try_emplace(price, 0).first;
      place->second += static_cast<TotalQuantity>(shares);
      if (place->second == 0) levels.other.erase(place);
      return;
    }
    const auto i = static_cast<std::size_t>(price / tick_);
    const TotalQuantity before = levels.shares[i];
    const TotalQuantity after = before + static_cast<TotalQuantity>(shares);
    levels.shares[i] = after;
    if (before == 0) {
      const bool empty = levels.top == 0;
      levels.used[i >> 6] |= std::uint64_t{1} << (i & 63);
      levels.groups[i >> 12] |= std::uint64_t{1} << (i >> 6 & 63);
      levels.top |= std::uint64_t{1} << (i >> 12);
      if (empty || (levels.highest_is_best ? i > levels.at : i < levels.at)) levels.at = i;
    } else if (after == 0) {
      if ((levels.used[i >> 6] &= ~(std::uint64_t{1} << (i & 63))) == 0 &&
          (levels.groups[i >> 12] &= ~(std::uint64_t{1} << (i >> 6 & 63))) == 0) {
        levels.top &= ~(std::uint64_t{1} << (i >> 12));
      }
      if (i == levels.at) levels.find_best();
    }
  }

  std::size_t capacity() const { return entries_.size(); }
  std::size_t home(OrderId id) const {
    return static_cast<std::size_t>(id * 0x9e3779b97f4a7c15u >> shift_);
  }
  // Index of this order, or of the empty entry where it would go.
  std::size_t locate(OrderId id) const {
    std::size_t i = home(id);
    while (entries_[i].id != 0 && entries_[i].id != id) i = (i + 1) & (capacity() - 1);
    return i;
  }
  void erase(std::size_t hole) {
    const std::size_t mask = capacity() - 1;
    for (std::size_t i = (hole + 1) & mask; entries_[i].id != 0; i = (i + 1) & mask) {
      if (((i - home(entries_[i].id)) & mask) >= ((i - hole) & mask)) {
        entries_[hole] = entries_[i];
        hole = i;
      }
    }
    entries_[hole].id = 0;
    --size_;
  }
  void resize(std::size_t capacity) {
    std::vector<Entry> old = std::exchange(entries_, std::vector<Entry>(capacity));
    shift_ = 64 - std::countr_zero(capacity);
    for (const Entry& e : old) {
      if (e.id != 0) entries_[locate(e.id)] = e;
    }
  }

  Price tick_;
  Levels sides_[2];
  std::vector<Entry> entries_;  // at most half full
  std::size_t size_ = 0;
  int shift_ = 0;
};

}  // namespace orderbook
