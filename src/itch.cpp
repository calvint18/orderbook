#include "orderbook/itch.hpp"

namespace orderbook {
namespace {

template <class T>
T big_endian(std::span<const unsigned char> bytes, std::size_t offset) {
  T value = 0;
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    value = static_cast<T>(static_cast<std::uint64_t>(value) << 8 | bytes[offset + i]);
  }
  return value;
}

std::string symbol_at(std::span<const unsigned char> bytes, std::size_t offset) {
  std::string symbol(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                     bytes.begin() + static_cast<std::ptrdiff_t>(offset + 8));
  symbol.erase(symbol.find_last_not_of(' ') + 1);
  return symbol;
}

// Size of each message type used here, or 0 for one that does not affect books.
std::size_t message_size(unsigned char type) {
  switch (type) {
    case 'R': return 39;  // stock directory
    case 'A': return 36;  // add
    case 'F': return 40;  // add, with market participant
    case 'E': return 31;  // executed
    case 'C': return 36;  // executed at another price
    case 'X': return 23;  // partial cancel
    case 'D': return 19;  // delete
    case 'U': return 35;  // replace
    default: return 0;
  }
}

}  // namespace

ItchReplay::Stock& ItchReplay::stock(std::uint16_t locate) {
  if (locate >= stocks_.size()) stocks_.resize(locate + std::size_t{1});
  return stocks_[locate];
}

const ItchReplay::Stock* ItchReplay::find(const std::string& symbol) const {
  for (const Stock& s : stocks_) {
    if (s.symbol == symbol) return &s;
  }
  return nullptr;
}

void ItchReplay::add(OrderBook& book, OrderId id, Side side, Quantity shares, Price price) {
  NewOrder order;
  order.id = id;
  order.side = side;
  order.price = price;
  order.quantity = shares;
  if (book.restore(order) != Status::Accepted) ++stats_.malformed;
}

void ItchReplay::reduce(OrderBook& book, OrderId id, Quantity shares) {
  const auto order = book.find(id);
  if (!order) {
    ++stats_.unknown_orders;
  } else if (shares > order->quantity) {
    ++stats_.malformed;
  } else if (shares == order->quantity) {
    book.cancel(id);
  } else {
    book.modify(id, order->price, order->quantity - shares);
  }
}

void ItchReplay::message(std::span<const unsigned char> bytes) {
  ++stats_.messages;
  if (bytes.empty()) {
    ++stats_.malformed;
    return;
  }
  const unsigned char type = bytes[0];
  const std::size_t size = message_size(type);
  if (size == 0) return;
  if (bytes.size() < size) {
    ++stats_.malformed;
    return;
  }

  // Common header: type 1, stock locate 2, tracking 2, timestamp 6.
  Stock& target = stock(big_endian<std::uint16_t>(bytes, 1));
  if (type == 'R') {
    target.symbol = symbol_at(bytes, 11);
    return;
  }

  ++stats_.book_events;
  OrderBook& book = target.book;
  const auto id = big_endian<std::uint64_t>(bytes, 11);
  switch (type) {
    case 'A':
    case 'F':
      if (bytes[19] != 'B' && bytes[19] != 'S') {
        ++stats_.malformed;
        break;
      }
      add(book, id, bytes[19] == 'B' ? Side::Buy : Side::Sell,
          big_endian<std::uint32_t>(bytes, 20), big_endian<std::uint32_t>(bytes, 32));
      break;
    case 'E':
    case 'C':
    case 'X':
      reduce(book, id, big_endian<std::uint32_t>(bytes, 19));
      break;
    case 'D':
      if (book.cancel(id) != Status::Accepted) ++stats_.unknown_orders;
      break;
    case 'U': {
      const auto old = book.find(id);
      if (!old) {
        ++stats_.unknown_orders;
        break;
      }
      book.cancel(id);
      add(book, big_endian<std::uint64_t>(bytes, 19), old->side,
          big_endian<std::uint32_t>(bytes, 27), big_endian<std::uint32_t>(bytes, 31));
      break;
    }
  }
}

void ItchReplay::read(std::istream& in) {
  std::vector<unsigned char> buffer;
  unsigned char prefix[2];
  while (in.read(reinterpret_cast<char*>(prefix), 2)) {
    const auto length = big_endian<std::uint16_t>(prefix, 0);
    if (length == 0) return;
    buffer.resize(length);
    if (!in.read(reinterpret_cast<char*>(buffer.data()), length)) {
      stats_.truncated = true;
      return;
    }
    message(buffer);
  }
  if (in.gcount() != 0) stats_.truncated = true;
}

}  // namespace orderbook
