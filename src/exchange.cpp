#include "orderbook/exchange.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <iomanip>
#include <limits>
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
    "auction             <symbol>                   collect orders without matching\n"
    "uncross             <symbol> [reference price]  trade them at one price\n"
    "events              <after number> [trader=<n>]\n"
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
    case Status::NotInAuction: return "not accepted during an auction";
    case Status::AuctionOpen: return "an auction is already open";
    case Status::NoAuction: return "no auction is open";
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

std::string describe_trades(const Result& result) {
  std::ostringstream out;
  for (const OrderRef& o : result.triggered) out << "triggered " << o.id << '\n';
  for (const Trade& t : result.trades) {
    out << "trade " << t.quantity << " @ " << t.price << " (maker " << t.maker << ", taker "
        << t.taker << ")\n";
  }
  return out.str();
}

std::string describe(const std::optional<AuctionPrice>& auction) {
  if (!auction) return "no trade";
  return "price=" + std::to_string(auction->price) + " volume=" + std::to_string(auction->volume) +
         " imbalance=" + std::to_string(auction->imbalance);
}

std::string show_price(Price price) {  // market orders wait at these in an auction
  const bool market = price == std::numeric_limits<Price>::max() ||
                      price == std::numeric_limits<Price>::min();
  return market ? "market" : std::to_string(price);
}

std::string describe(const Result& result) {
  if (!result.ok()) return rejection(result.status);
  std::ostringstream out;
  out << describe_trades(result);
  for (const OrderRef& o : result.cancelled) out << "self-trade: cancelled " << o.id << '\n';
  out << outcome(result);
  return out.str();
}

std::string describe_orders(const OrderBook& book, TraderId trader) {
  std::ostringstream out;
  const auto side = [](const NewOrder& o) { return o.side == Side::Buy ? " buy " : " sell "; };
  for (const auto& [o, displayed] : book.resting_orders()) {
    if (trader != 0 && o.trader != trader) continue;
    out << "order " << o.id << side(o) << show_price(o.price) << ' ' << o.quantity << '\n';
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
    out << side << std::setw(10) << show_price(level.price) << std::setw(12) << level.quantity << "  ("
        << level.orders << ")\n";
  };
  const auto asks = book.depth(Side::Sell, 10);
  for (auto it = asks.rbegin(); it != asks.rend(); ++it) row("ask", *it);
  for (const LevelInfo& level : book.depth(Side::Buy, 10)) row("bid", level);
  if (book.in_auction()) out << "auction: " << describe(book.auction_price()) << '\n';
  out << "ok\n";
  return out.str();
}

}  // namespace

std::optional<Command> parse_command(std::string_view line) {
  const auto words = split(line);
  if (words.size() < 2) return std::nullopt;
  const std::string_view name = words[0];
  Command command;
  if (name == "events") {
    command.kind = Command::Kind::Events;
    if (words.size() > 3 || !parse(words[1], command.after) ||
        (words.size() == 3 &&
         !(words[2].starts_with("trader=") && parse_option(words[2], command.order)))) {
      return std::nullopt;
    }
    return command;
  }
  if (!valid_symbol(words[1])) return std::nullopt;
  command.symbol = words[1];
  NewOrder& order = command.order;

  if (name == "book") {
    if (words.size() != 2) return std::nullopt;
    return command;
  }
  if (name == "auction") {
    command.kind = Command::Kind::OpenAuction;
    if (words.size() != 2) return std::nullopt;
    return command;
  }
  if (name == "uncross") {
    command.kind = Command::Kind::CloseAuction;
    if (words.size() > 3 || (words.size() == 3 && !parse(words[2], command.reference.emplace()))) {
      return std::nullopt;
    }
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

std::string Exchange::execute(const Command& command, std::vector<Event>& events) {
  return run(command, &events);
}

std::uint64_t Exchange::last_event(TraderId trader) const {
  const auto log = events_.find(trader);
  return log == events_.end() ? 0 : log->second.last;
}

std::string Exchange::list_events(TraderId trader, std::uint64_t after) const {
  const auto found = events_.find(trader);
  if (found == events_.end() || after >= found->second.last) return "ok\n";
  const auto& [last, recent] = found->second;
  const std::uint64_t first = last - recent.size() + 1;
  if (after + 1 < first) {
    return "rejected: events before " + std::to_string(first) + " are no longer kept\n";
  }
  std::string out;
  for (std::size_t i = after + 1 - first; i < recent.size(); ++i) {
    out += "* " + std::to_string(first + i) + ' ' + recent[i] + '\n';
  }
  return out + "ok\n";
}

void Exchange::record(const std::string& symbol, const Result& result,
                      std::vector<Event>* events, const char* cancel_reason) {
  const auto add = [&](TraderId trader, const char* what, OrderId id, const std::string& detail) {
    if (trader == 0) return;
    EventLog& log = events_[trader];
    log.recent.push_back(std::string(what) + ' ' + symbol + ' ' + std::to_string(id) + detail);
    ++log.last;
    if (log.recent.size() > kEventsKept) log.recent.pop_front();
    if (events) {
      events->push_back({trader, "* " + std::to_string(log.last) + ' ' + log.recent.back() + '\n'});
    }
  };
  for (const OrderRef& o : result.triggered) add(o.trader, "triggered", o.id, "");
  for (const Trade& t : result.trades) {
    if (t.maker_trader == 0 && t.taker_trader == 0) continue;
    const std::string detail = ' ' + std::to_string(t.quantity) + " @ " + std::to_string(t.price);
    add(t.maker_trader, "fill", t.maker, detail);
    add(t.taker_trader, "fill", t.taker, detail);
  }
  for (const OrderRef& o : result.cancelled) {
    add(o.trader, "cancelled", o.id, std::string(" (") + cancel_reason + ')');
  }
}

std::string Exchange::run(const Command& command, std::vector<Event>* events) {
  if (command.kind == Command::Kind::Events) {
    return list_events(command.order.trader, command.after);
  }
  // Only an order or an auction creates a book, so typos elsewhere do not.
  auto it = books_.find(command.symbol);
  if (it == books_.end()) {
    if (command.kind != Command::Kind::Add && command.kind != Command::Kind::OpenAuction) {
      return "rejected: no such symbol\n";
    }
    it = books_.try_emplace(command.symbol).first;
  }
  OrderBook& book = it->second;
  const NewOrder& order = command.order;
  if (command.kind == Command::Kind::Book) return describe(book);
  if (command.kind == Command::Kind::Orders) return describe_orders(book, order.trader);

  if (command.kind == Command::Kind::OpenAuction) {
    const Status status = book.open_auction();
    return status == Status::Accepted ? "ok auction open\n" : rejection(status);
  }
  if (command.kind == Command::Kind::CloseAuction) {
    const auto [price, result] = book.close_auction(command.reference);
    if (!result.ok()) return rejection(result.status);
    record(command.symbol, result, events, "auction ended");
    std::string reply = events ? "" : describe_trades(result);
    if (!events) {
      for (const OrderRef& o : result.cancelled) {
        reply += "cancelled " + std::to_string(o.id) + '\n';
      }
    }
    return reply + "ok " + describe(price) + '\n';
  }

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
  record(command.symbol, result, events);
  if (!events) return describe(result);
  return result.ok() ? outcome(result) : rejection(result.status);
}

// One line per book, followed by its resting orders and its waiting stops, then
// one line per trader, followed by that trader's events:
//   book <symbol> <last trade or -> <in auction> <resting> <waiting>
//   <id> <side> <type> <price> <quantity> <trader> <self> <stop> <display> <displayed>
//   events <trader> <last number> <count>
//   <text>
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
        << book.in_auction() << ' ' << resting.size() << ' ' << waiting.size() << '\n';
    for (const auto& [order, displayed] : resting) write(order, displayed);
    for (const NewOrder& order : waiting) write(order, 0);
  }
  for (const auto& [trader, log] : events_) {
    out << "events " << trader << ' ' << log.last << ' ' << log.recent.size() << '\n';
    for (const std::string& text : log.recent) out << text << '\n';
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
    if (word == "events") {
      TraderId trader = 0;
      std::uint64_t last = 0;
      std::size_t count = 0;
      in >> trader >> last >> count >> std::ws;
      check((!in.fail() || in.eof()) && trader != 0 && count <= last && count <= kEventsKept);
      EventLog& log = exchange.events_[trader];
      log.last = last;
      for (std::size_t i = 0; i < count; ++i) {
        check(static_cast<bool>(std::getline(in, log.recent.emplace_back())));
      }
      continue;
    }
    std::size_t resting_count = 0, waiting_count = 0;
    bool in_auction = false;
    in >> symbol >> last_text >> in_auction >> resting_count >> waiting_count;
    check(!in.fail() && word == "book" && valid_symbol(symbol));
    std::optional<Price> last;
    if (last_text != "-") check(parse(last_text, last.emplace()));
    std::vector<SavedOrder> resting;
    std::vector<NewOrder> waiting;
    for (std::size_t i = 0; i < resting_count; ++i) resting.push_back(read());
    for (std::size_t i = 0; i < waiting_count; ++i) waiting.push_back(read().order);
    try {
      check(exchange.books_.emplace(symbol, OrderBook::load(resting, waiting, last, in_auction)).second);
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
