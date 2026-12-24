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
    "cancel              <symbol> <id> [trader=<n>]\n"
    "modify              <symbol> <id> <price> <qty> [trader=<n>]\n"
    "orders              <symbol> [trader=<n>]\n"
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

std::string outcome(const Result& result) {
  const std::string note = result.self_trade ? "self-trade: rest of order cancelled\n" : "";
  if (result.waiting) return note + "ok waiting\n";
  return note + "ok filled=" + std::to_string(result.filled) +
         " resting=" + std::to_string(result.resting) + '\n';
}

std::string describe(const Result& result) {
  if (!result.ok()) return rejection(result.status);
  std::ostringstream out;
  for (const OrderRef& o : result.triggered) out << "triggered " << o.id << '\n';
  for (const Trade& t : result.trades) {
    out << "trade " << t.quantity << " @ " << t.price << " (maker " << t.maker << ", taker "
        << t.taker << ")\n";
  }
  for (const OrderRef& o : result.cancelled) out << "self-trade: cancelled " << o.id << '\n';
  out << outcome(result);
  return out.str();
}

// The view of the trader who sent order `id`.
std::string describe_own(const std::string& symbol, OrderId id, const Result& result,
                         std::vector<Notice>& notices) {
  if (!result.ok()) return rejection(result.status);
  std::ostringstream out;
  const auto notify = [&](TraderId trader, const char* what, OrderId order,
                          const std::string& detail) {
    if (trader == 0) return;
    notices.push_back({trader, std::string("* ") + what + ' ' + symbol + ' ' +
                                   std::to_string(order) + detail + '\n'});
  };
  for (const OrderRef& o : result.triggered) notify(o.trader, "triggered", o.id, "");
  for (const Trade& t : result.trades) {
    const std::string detail = std::to_string(t.quantity) + " @ " + std::to_string(t.price);
    if (t.maker == id || t.taker == id) out << "trade " << detail << '\n';
    if (t.maker != id) notify(t.maker_trader, "fill", t.maker, ' ' + detail);
    if (t.taker != id) notify(t.taker_trader, "fill", t.taker, ' ' + detail);
  }
  for (const OrderRef& o : result.cancelled) {
    notify(o.trader, "cancelled", o.id, " (self-trade)");
  }
  out << outcome(result);
  return out.str();
}

std::string describe_orders(const OrderBook& book, TraderId trader) {
  std::ostringstream out;
  const auto side = [](const NewOrder& o) { return o.side == Side::Buy ? " buy " : " sell "; };
  for (const auto& [o, displayed] : book.resting_orders()) {
    if (trader != 0 && o.trader != trader) continue;
    out << "order " << o.id << side(o) << o.price << ' ' << o.quantity << '\n';
  }
  for (const NewOrder& o : book.waiting_orders()) {
    if (trader != 0 && o.trader != trader) continue;
    out << "stop " << o.id << side(o) << o.stop_price << ' ' << o.quantity << '\n';
  }
  out << "ok\n";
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
  // cancel, modify and orders take trader= as an optional last word.
  const auto parse_trader = [&](std::size_t at) {
    return words.size() == at ||
           (words.size() == at + 1 && words[at].starts_with("trader=") &&
            parse_option(words[at], order));
  };
  if (name == "orders") {
    command.kind = Command::Kind::Orders;
    if (!parse_trader(2)) return std::nullopt;
    return command;
  }
  if (words.size() < 3 || !parse(words[2], order.id)) return std::nullopt;
  if (name == "cancel") {
    command.kind = Command::Kind::Cancel;
    if (!parse_trader(3)) return std::nullopt;
    return command;
  }
  if (name == "modify") {
    command.kind = Command::Kind::Modify;
    if (words.size() < 5 || !parse(words[3], order.price) ||
        !parse(words[4], order.quantity) || !parse_trader(5)) {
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

std::string Exchange::execute(const Command& command) { return run(command, nullptr); }

std::string Exchange::execute(const Command& command, std::vector<Notice>& notices) {
  return run(command, &notices);
}

std::string Exchange::run(const Command& command, std::vector<Notice>* notices) {
  // Only adding an order creates a book, so typos in other commands do not.
  auto it = books_.find(command.symbol);
  if (it == books_.end()) {
    if (command.kind != Command::Kind::Add) return "rejected: no such symbol\n";
    it = books_.try_emplace(command.symbol).first;
  }
  OrderBook& book = it->second;
  const NewOrder& order = command.order;
  if (command.kind == Command::Kind::Book) return describe(book);
  if (command.kind == Command::Kind::Orders) return describe_orders(book, order.trader);

  // Someone else's order looks exactly like one that does not exist.
  const bool existing = command.kind != Command::Kind::Add;
  if (existing && order.trader != 0 && book.owner(order.id) != order.trader) {
    return rejection(Status::UnknownOrder);
  }
  if (command.kind == Command::Kind::Cancel) {
    const Status status = book.cancel(order.id);
    return status == Status::Accepted ? "ok cancelled\n" : rejection(status);
  }
  const Result result = existing ? book.modify(order.id, order.price, order.quantity)
                                 : book.add(order);
  return notices ? describe_own(command.symbol, order.id, result, *notices) : describe(result);
}

// One line per book, followed by its resting orders and its waiting stops:
//   book <symbol> <last trade or -> <resting> <waiting>
//   <id> <side> <type> <price> <quantity> <trader> <self> <stop> <display> <displayed>
void Exchange::save(std::ostream& out) const {
  const auto write = [&](const NewOrder& o, Quantity displayed) {
    out << o.id << ' ' << static_cast<int>(o.side) << ' ' << static_cast<int>(o.type) << ' '
        << o.price << ' ' << o.quantity << ' ' << o.trader << ' ' << static_cast<int>(o.self_trade)
        << ' ' << o.stop_price << ' ' << o.display << ' ' << displayed << '\n';
  };
  for (const auto& [symbol, book] : books_) {
    const auto resting = book.resting_orders();
    const auto waiting = book.waiting_orders();
    const auto last = book.last_trade();
    out << "book " << symbol << ' ' << (last ? std::to_string(*last) : "-") << ' '
        << resting.size() << ' ' << waiting.size() << '\n';
    for (const auto& [order, displayed] : resting) write(order, displayed);
    for (const NewOrder& order : waiting) write(order, 0);
  }
}

Exchange Exchange::load(std::istream& in) {
  const auto check = [](bool valid) {
    if (!valid) throw std::runtime_error("invalid snapshot");
  };
  const auto read = [&] {
    SavedOrder saved;
    NewOrder& o = saved.order;
    int side = 0, type = 0, self = 0;
    in >> o.id >> side >> type >> o.price >> o.quantity >> o.trader >> self >> o.stop_price >>
        o.display >> saved.displayed;
    check(!in.fail() && (side == 0 || side == 1) && (self == 0 || self == 1) && type >= 0 &&
          type <= static_cast<int>(OrderType::StopLimit));
    o.side = static_cast<Side>(side);
    o.type = static_cast<OrderType>(type);
    o.self_trade = static_cast<SelfTrade>(self);
    return saved;
  };
  Exchange exchange;
  std::string word, symbol, last_text;
  while (in >> word) {
    std::size_t resting_count = 0, waiting_count = 0;
    in >> symbol >> last_text >> resting_count >> waiting_count;
    check(!in.fail() && word == "book" && valid_symbol(symbol));
    std::optional<Price> last;
    if (last_text != "-") check(parse(last_text, last.emplace()));
    std::vector<SavedOrder> resting;
    std::vector<NewOrder> waiting;
    for (std::size_t i = 0; i < resting_count; ++i) resting.push_back(read());
    for (std::size_t i = 0; i < waiting_count; ++i) waiting.push_back(read().order);
    try {
      check(exchange.books_.emplace(symbol, OrderBook::load(resting, waiting, last)).second);
    } catch (const std::invalid_argument&) {
      check(false);
    }
  }
  return exchange;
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
