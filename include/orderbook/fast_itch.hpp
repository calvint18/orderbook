#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

#include "orderbook/feed_book.hpp"

namespace orderbook {

// Reads fields straight out of a message, without checking its length: use it
// for messages whose length matches itch_size(). decode_itch() is the careful one.
namespace fast_itch {

template <class T>
T load(const unsigned char* bytes) {
  T value;
  std::memcpy(&value, bytes, sizeof(T));
  if constexpr (std::endian::native == std::endian::little) {
    if constexpr (sizeof(T) == 2) value = __builtin_bswap16(value);
    if constexpr (sizeof(T) == 4) value = __builtin_bswap32(value);
    if constexpr (sizeof(T) == 8) value = __builtin_bswap64(value);
  }
  return value;
}

inline std::uint16_t locate(const unsigned char* m) { return load<std::uint16_t>(m + 1); }
// Nanoseconds since midnight, six bytes that start at 5.
inline std::uint64_t time(const unsigned char* m) {
  return load<std::uint64_t>(m + 3) & 0xFFFFFFFFFFFF;
}
inline OrderId id(const unsigned char* m) { return load<std::uint64_t>(m + 11); }

// Size of a message that changes a book, or 0 for any other type.
inline std::size_t itch_size(unsigned char type) {
  switch (type) {
    case 'A': return 36;
    case 'F': return 40;
    case 'E': return 31;
    case 'C': return 36;
    case 'X': return 23;
    case 'D': return 19;
    case 'U': return 35;
    default: return 0;
  }
}

// What a message did: `removed` for the order that it names, `added` for a new one.
struct Update {
  FeedBook::Change removed;
  FeedBook::Change added;
  bool trade = false;
};

inline Update apply(FeedBook& book, const unsigned char* m) {
  Update update;
  switch (m[0]) {
    case 'A':
    case 'F':
      update.added = book.add(id(m), m[19] == 'B' ? Side::Buy : Side::Sell,
                              load<std::uint32_t>(m + 32), load<std::uint32_t>(m + 20));
      break;
    case 'E':
    case 'C':
      update.trade = true;
      update.removed = book.reduce(id(m), load<std::uint32_t>(m + 19));
      break;
    case 'X': update.removed = book.reduce(id(m), load<std::uint32_t>(m + 19)); break;
    case 'D': update.removed = book.remove(id(m)); break;
    case 'U':
      update.removed = book.remove(id(m));
      if (update.removed.known) {
        update.added = book.add(load<std::uint64_t>(m + 19), update.removed.side,
                                load<std::uint32_t>(m + 31), load<std::uint32_t>(m + 27));
      }
      break;
    default: break;
  }
  return update;
}

}  // namespace fast_itch
}  // namespace orderbook
