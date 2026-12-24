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

// Size of each message type used here, or 0 for one that is ignored.
std::size_t message_size(unsigned char type) {
  switch (type) {
    case 'R': return 39;  // stock directory
    case 'H': return 25;  // trading state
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

constexpr std::uint64_t kMinute = 60'000'000'000;
constexpr std::uint64_t kCheckFrom = (9 * 60 + 31) * kMinute;
constexpr std::uint64_t kCheckTo = (15 * 60 + 59) * kMinute;

}  // namespace

bool ItchEvent::regular_hours() const { return time >= kCheckFrom && time < kCheckTo; }

std::optional<ItchEvent> decode_itch(std::span<const unsigned char> bytes) {
  if (bytes.empty()) return std::nullopt;
  ItchEvent event;
  const std::size_t size = message_size(bytes[0]);
  if (size == 0) return event;
  if (bytes.size() < size) return std::nullopt;

  // Common header: type 1, stock locate 2, tracking 2, timestamp 6.
  event.type = static_cast<char>(bytes[0]);
  event.locate = big_endian<std::uint16_t>(bytes, 1);
  for (std::size_t i = 5; i < 11; ++i) event.time = event.time << 8 | bytes[i];
  if (event.type == 'R') {
    event.symbol = symbol_at(bytes, 11);
    return event;
  }
  if (event.type == 'H') {
    event.state = static_cast<char>(bytes[19]);
    return event;
  }
  event.id = big_endian<std::uint64_t>(bytes, 11);
  switch (event.type) {
    case 'A':
    case 'F':
      if (bytes[19] != 'B' && bytes[19] != 'S') return std::nullopt;
      event.side = bytes[19] == 'B' ? Side::Buy : Side::Sell;
      event.shares = big_endian<std::uint32_t>(bytes, 20);
      event.price = big_endian<std::uint32_t>(bytes, 32);
      break;
    case 'E':
    case 'C':
    case 'X':
      event.shares = big_endian<std::uint32_t>(bytes, 19);
      break;
    case 'U':
      event.new_id = big_endian<std::uint64_t>(bytes, 19);
      event.shares = big_endian<std::uint32_t>(bytes, 27);
      event.price = big_endian<std::uint32_t>(bytes, 31);
      break;
  }
  return event;
}

bool read_itch(std::istream& in,
               const std::function<void(std::span<const unsigned char>)>& message) {
  std::vector<unsigned char> buffer;
  unsigned char prefix[2];
  while (in.read(reinterpret_cast<char*>(prefix), 2)) {
    const auto length = big_endian<std::uint16_t>(prefix, 0);
    if (length == 0) return true;
    buffer.resize(length);
    if (!in.read(reinterpret_cast<char*>(buffer.data()), length)) return false;
    message(buffer);
  }
  return in.gcount() == 0;
}

Status reduce_order(OrderBook& book, OrderId id, Quantity shares) {
  const auto order = book.find(id);
  if (!order) return Status::UnknownOrder;
  if (shares > order->quantity) return Status::InvalidQuantity;
  if (shares == order->quantity) return book.cancel(id);
  return book.modify(id, order->price, order->quantity - shares).status;
}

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

void ItchReplay::count(Status status) {
  if (status == Status::UnknownOrder) ++stats_.unknown_orders;
  else if (status != Status::Accepted) ++stats_.malformed;
}

void ItchReplay::check_execution(const OrderBook& book, OrderId id) {
  const auto order = book.find(id);
  if (!order) return;  // counted as unknown by the caller
  ++stats_.executions;
  const auto best = order->side == Side::Buy ? book.best_bid() : book.best_ask();
  if (order->price == best) ++stats_.executions_at_best_price;
  if (id == book.front(order->side)) ++stats_.executions_in_priority;
}

void ItchReplay::check_quotes() {
  quotes_checked_ = true;
  for (const Stock& s : stocks_) {
    const auto bid = s.book.best_bid();
    const auto ask = s.book.best_ask();
    if (!bid || !ask) continue;
    ++stats_.symbols_quoted_at_close;
    if (*bid >= *ask) ++stats_.symbols_crossed_at_close;
  }
}

void ItchReplay::message(std::span<const unsigned char> bytes) {
  if (const auto event = decode_itch(bytes)) {
    apply(*event);
  } else {
    ++stats_.messages;
    ++stats_.malformed;
  }
}

void ItchReplay::apply(const ItchEvent& event) {
  ++stats_.messages;
  if (event.type == 0 || event.type == 'H') return;
  Stock& target = stock(event.locate);
  if (event.type == 'R') {
    target.symbol = event.symbol;
    return;
  }
  if (event.time >= kCheckTo && !quotes_checked_) check_quotes();

  ++stats_.book_events;
  OrderBook& book = target.book;
  NewOrder order;
  order.id = event.id;
  order.side = event.side;
  order.price = event.price;
  order.quantity = event.shares;
  switch (event.type) {
    case 'A':
    case 'F':
      count(book.restore(order));
      break;
    case 'E':
      if (event.regular_hours()) check_execution(book, event.id);
      [[fallthrough]];
    case 'C':
    case 'X':
      count(reduce_order(book, event.id, event.shares));
      break;
    case 'D':
      count(book.cancel(event.id));
      break;
    case 'U': {
      const auto old = book.find(event.id);
      if (!old) {
        ++stats_.unknown_orders;
        break;
      }
      book.cancel(event.id);
      order.id = event.new_id;
      order.side = old->side;
      count(book.restore(order));
      break;
    }
  }
}

void ItchReplay::read(std::istream& in) {
  if (!read_itch(in, [this](std::span<const unsigned char> bytes) { message(bytes); })) {
    stats_.truncated = true;
  }
}

}  // namespace orderbook
