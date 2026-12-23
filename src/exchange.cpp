#include "orderbook/exchange.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace orderbook {

const char* const kCommandHelp =
    "limit|ioc|fok|post  <symbol> <id> <buy|sell> <price> <qty> [options]\n"
    "market              <symbol> <id> <buy|sell> <qty> [options]\n"
    "stop                <symbol> <id> <buy|sell> <stop price> <qty> [options]\n"
    "stoplimit           <symbol> <id> <buy|sell> <stop price> <price> <qty> [options]\n"
    "cancel              <symbol> <id>\n"
    "modify              <symbol> <id> <price> <qty>\n"
    "book                <symbol>\n"
    "options: trader=<n>  self=resting|incoming  display=<qty>\n"
    "prices are integer ticks\n";

namespace {

// Whole-token parse: rejects signs on unsigned types, overflow, trailing junk.
template <class T>
bool parse(std::string_view text, T& value) {
  const char* end = text.data() + text.size();
  const auto [ptr, error] = std::from_chars(text.data(), end, value);
  return error == std::errc{} && ptr == end;
}

bool parse(std::string_view text, Side& side) {
  if (text == "buy") side = Side::Buy;
  else if (text == "sell") side = Side::Sell;
  else return false;
  return true;
}

bool parse_option(std::string_view text, NewOrder& order) {
  const auto equals = text.find('=');
  if (equals == std::string_view::npos) return false;
  const auto name = text.substr(0, equals);
  const auto value = text.substr(equals + 1);
  if (name == "trader") return parse(value, order.trader);
  if (name == "display") return parse(value, order.display);
  if (name != "self") return false;
  if (value == "resting") order.self_trade = SelfTrade::CancelResting;
  else if (value == "incoming") order.self_trade = SelfTrade::CancelIncoming;
  else return false;
  return true;
}

bool valid_symbol(std::string_view text) {
  return !text.empty() && text.size() <= 8 && std::all_of(text.begin(), text.end(), [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-';
  });
}

std::vector<std::string_view> split(std::string_view line) {
  constexpr std::string_view kSpace = " \t\r";
  std::vector<std::string_view> words;
  for (auto start = line.find_first_not_of(kSpace); start != std::string_view::npos;
       start = line.find_first_not_of(kSpace, start)) {
    const auto end = std::min(line.find_first_of(kSpace, start), line.size());
    words.push_back(line.substr(start, end - start));
    start = end;
  }
  return words;
}

const char* describe(Status status) {
  switch (status) {
    case Status::Accepted: return "accepted";
    case Status::InvalidQuantity: return "quantity must be positive";
    case Status::DuplicateId: return "order id already in use";
    case Status::UnknownOrder: return "no such order";
    case Status::WouldCross: return "post-only order would match";
    case Status::InvalidDisplay: return "invalid display size";
    case Status::NotModifiable: return "stop orders can only be cancelled";
    case Status::Unfillable: return "not enough liquidity to fill";
  }
  return "unknown";
}

std::string rejection(Status status) {
  return std::string("rejected: ") + describe(status) + '\n';
}

std::string describe(const Result& result) {
  if (!result.ok()) return rejection(result.status);
  std::ostringstream out;
  for (OrderId id : result.triggered) out << "triggered " << id << '\n';
  for (const Trade& t : result.trades) {
    out << "trade " << t.quantity << " @ " << t.price << " (maker " << t.maker << ", taker "
        << t.taker << ")\n";
  }
  for (OrderId id : result.cancelled) out << "self-trade: cancelled " << id << '\n';
  if (result.self_trade) out << "self-trade: rest of order cancelled\n";
  if (result.waiting) out << "ok waiting\n";
  else out << "ok filled=" << result.filled << " resting=" << result.resting << '\n';
  return out.str();
}

std::string describe(const OrderBook& book) {
  std::ostringstream out;
  const auto row = [&](const char* side, const LevelInfo& level) {
    out << side << std::setw(10) << level.price << std::setw(12) << level.quantity << "  ("
        << level.orders << ")\n";
  };
  const auto asks = book.depth(Side::Sell, 10);
  for (auto it = asks.rbegin(); it != asks.rend(); ++it) row("ask", *it);
  for (const LevelInfo& level : book.depth(Side::Buy, 10)) row("bid", level);
  out << "ok\n";
  return out.str();
}

}  // namespace

std::optional<Command> parse_command(std::string_view line) {
  const auto words = split(line);
  if (words.size() < 2 || !valid_symbol(words[1])) return std::nullopt;
  const std::string_view name = words[0];
  Command command;
  command.symbol = words[1];
  NewOrder& order = command.order;

  if (name == "book") {
    if (words.size() != 2) return std::nullopt;
    return command;
  }
  if (words.size() < 3 || !parse(words[2], order.id)) return std::nullopt;
  if (name == "cancel") {
    command.kind = Command::Kind::Cancel;
    if (words.size() != 3) return std::nullopt;
    return command;
  }
  if (name == "modify") {
    command.kind = Command::Kind::Modify;
    if (words.size() != 5 || !parse(words[3], order.price) || !parse(words[4], order.quantity)) {
      return std::nullopt;
    }
    return command;
  }

  command.kind = Command::Kind::Add;
  if (name == "limit") order.type = OrderType::Limit;
  else if (name == "ioc") order.type = OrderType::IOC;
  else if (name == "fok") order.type = OrderType::FOK;
  else if (name == "post") order.type = OrderType::PostOnly;
  else if (name == "market") order.type = OrderType::Market;
  else if (name == "stop") order.type = OrderType::Stop;
  else if (name == "stoplimit") order.type = OrderType::StopLimit;
  else return std::nullopt;

  std::size_t at = 3;
  const auto next = [&](auto& value) { return at < words.size() && parse(words[at++], value); };
  const bool has_stop = order.type == OrderType::Stop || order.type == OrderType::StopLimit;
  const bool has_price = order.type != OrderType::Market && order.type != OrderType::Stop;
  if (!next(order.side) || (has_stop && !next(order.stop_price)) ||
      (has_price && !next(order.price)) || !next(order.quantity)) {
    return std::nullopt;
  }
  for (; at < words.size(); ++at) {
    if (!parse_option(words[at], order)) return std::nullopt;
  }
  return command;
}

std::string Exchange::execute(const Command& command) {
  // Only adding an order creates a book, so typos in other commands do not.
  auto it = books_.find(command.symbol);
  if (it == books_.end()) {
    if (command.kind != Command::Kind::Add) return "rejected: no such symbol\n";
    it = books_.try_emplace(command.symbol).first;
  }
  OrderBook& book = it->second;
  const NewOrder& order = command.order;
  switch (command.kind) {
    case Command::Kind::Add: return describe(book.add(order));
    case Command::Kind::Modify: return describe(book.modify(order.id, order.price, order.quantity));
    case Command::Kind::Book: return describe(book);
    case Command::Kind::Cancel: break;
  }
  const Status status = book.cancel(order.id);
  return status == Status::Accepted ? "ok cancelled\n" : rejection(status);
}

void Exchange::replay(std::string_view line) {
  const auto command = parse_command(line);
  if (!command) throw std::runtime_error("cannot replay command: " + std::string(line));
  execute(*command);
}

const OrderBook* Exchange::find(const std::string& symbol) const {
  const auto it = books_.find(symbol);
  return it == books_.end() ? nullptr : &it->second;
}

}  // namespace orderbook
