// Reads one command per line from stdin and prints what happened.
#include <charconv>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "orderbook/order_book.hpp"

using namespace orderbook;

namespace {

constexpr const char* kHelp =
    "limit|ioc|fok|post  <id> <buy|sell> <price> <qty>\n"
    "market              <id> <buy|sell> <qty>\n"
    "cancel              <id>\n"
    "modify              <id> <price> <qty>\n"
    "book | help | quit      (prices are integer ticks)\n";

const char* describe(Status status) {
  switch (status) {
    case Status::Accepted: return "accepted";
    case Status::InvalidQuantity: return "quantity must be positive";
    case Status::DuplicateId: return "order id already on the book";
    case Status::UnknownOrder: return "no such order";
    case Status::WouldCross: return "post-only order would match";
    case Status::InvalidDisplay: return "invalid display size";
    case Status::NotModifiable: return "stop orders can only be cancelled";
    case Status::Unfillable: return "not enough liquidity to fill";
  }
  return "unknown";
}

// Whole-token parse: rejects signs on unsigned types, overflow, trailing junk.
template <class T>
bool parse(const std::string& text, T& value) {
  const char* end = text.data() + text.size();
  const auto [ptr, error] = std::from_chars(text.data(), end, value);
  return error == std::errc{} && ptr == end;
}

bool parse(const std::string& text, Side& side) {
  if (text == "buy") side = Side::Buy;
  else if (text == "sell") side = Side::Sell;
  else return false;
  return true;
}

void print(const Result& result) {
  if (!result.ok()) {
    std::cout << "rejected: " << describe(result.status) << '\n';
    return;
  }
  for (const Trade& t : result.trades) {
    std::cout << "trade " << t.quantity << " @ " << t.price << " (maker " << t.maker
              << ", taker " << t.taker << ")\n";
  }
  std::cout << "ok filled=" << result.filled << " resting=" << result.resting << '\n';
}

void print_book(const OrderBook& book) {
  const auto asks = book.depth(Side::Sell, 10);
  const auto bids = book.depth(Side::Buy, 10);
  const auto row = [](const char* side, const LevelInfo& level) {
    std::cout << side << std::setw(10) << level.price << std::setw(12) << level.quantity
              << "  (" << level.orders << ")\n";
  };
  for (auto it = asks.rbegin(); it != asks.rend(); ++it) row("ask", *it);
  std::cout << "---\n";
  for (const LevelInfo& level : bids) row("bid", level);
}

// Returns false if the line is not a valid command.
bool run(OrderBook& book, const std::vector<std::string>& args) {
  const std::string& command = args[0];
  OrderId id{};
  Side side{};
  Price price{};
  Quantity quantity{};

  if (command == "book" && args.size() == 1) {
    print_book(book);
    return true;
  }
  if (command == "help" && args.size() == 1) {
    std::cout << kHelp;
    return true;
  }
  if (args.size() < 2 || !parse(args[1], id)) return false;
  if (command == "cancel" && args.size() == 2) {
    const Status status = book.cancel(id);
    if (status == Status::Accepted) std::cout << "ok cancelled\n";
    else std::cout << "rejected: " << describe(status) << '\n';
    return true;
  }
  if (command == "modify" && args.size() == 4) {
    if (!parse(args[2], price) || !parse(args[3], quantity)) return false;
    print(book.modify(id, price, quantity));
    return true;
  }
  if (command == "market" && args.size() == 4) {
    if (!parse(args[2], side) || !parse(args[3], quantity)) return false;
    print(book.add(id, side, OrderType::Market, 0, quantity));
    return true;
  }

  OrderType type;
  if (command == "limit") type = OrderType::Limit;
  else if (command == "ioc") type = OrderType::IOC;
  else if (command == "fok") type = OrderType::FOK;
  else if (command == "post") type = OrderType::PostOnly;
  else return false;
  if (args.size() != 5 || !parse(args[2], side) || !parse(args[3], price) ||
      !parse(args[4], quantity)) {
    return false;
  }
  print(book.add(id, side, type, price, quantity));
  return true;
}

}  // namespace

int main() {
  OrderBook book;
  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream stream(line);
    std::vector<std::string> args;
    for (std::string word; stream >> word;) args.push_back(word);
    if (args.empty() || args[0][0] == '#') continue;
    if (args[0] == "quit") break;
    if (!run(book, args)) std::cout << "error: bad command (try help)\n";
    std::cout.flush();
  }
}
