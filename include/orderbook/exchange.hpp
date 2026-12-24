#pragma once

#include <deque>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "orderbook/order_book.hpp"

namespace orderbook {

struct Command {
  enum class Kind { Add, Cancel, Modify, Book, Orders, Events, OpenAuction, CloseAuction };
  Kind kind = Kind::Book;
  std::string symbol;
  // Cancel uses only id and trader; Modify also price and quantity. For both, a
  // trader other than 0 must own the order. Orders uses only trader.
  NewOrder order;
  std::optional<Price> reference;  // CloseAuction only
  std::uint64_t after = 0;  // Events: list those with a higher number
  bool runs_auction() const { return kind == Kind::OpenAuction || kind == Kind::CloseAuction; }
  bool changes_state() const {
    return kind != Kind::Book && kind != Kind::Orders && kind != Kind::Events;
  }
};

// The grammar, for help output.
extern const char* const kCommandHelp;

std::optional<Command> parse_command(std::string_view line);

// Something that happened to a trader's order: a fill, a triggered stop, or a
// cancellation by self-trade prevention. Each trader's events are numbered from
// 1, so a client that was away can ask for what it missed.
struct Event {
  TraderId trader;
  std::string text;  // "* <number> <what> <symbol> <order id> ...\n"
};
inline constexpr std::size_t kEventsKept = 10'000;  // per trader

// One order book per symbol, driven by text commands. Replies are fully
// determined by the commands so far, so replaying them restores the state.
class Exchange {
 public:
  // The reply is zero or more detail lines followed by exactly one line that
  // starts with "ok" or "rejected:".
  std::string execute(const Command& command);

  // The same, but the reply gives only the outcome and names no orders. All
  // fills, including the command's own, are in `events`.
  std::string execute(const Command& command, std::vector<Event>& events);

  std::uint64_t last_event(TraderId trader) const;

  // Runs a journaled command. Throws std::runtime_error if it is not valid.
  void replay(std::string_view line);

  const OrderBook* find(const std::string& symbol) const;

  // A snapshot of every book. load() throws std::runtime_error if it is invalid.
  void save(std::ostream& out) const;
  static Exchange load(std::istream& in);

 private:
  struct EventLog {
    std::uint64_t last = 0;
    std::deque<std::string> recent;
  };

  std::string run(const Command& command, std::vector<Event>* events);
  void record(const std::string& symbol, const Result& result, std::vector<Event>* events,
              const char* cancel_reason = "self-trade");
  std::string list_events(TraderId trader, std::uint64_t after) const;

  std::map<TraderId, EventLog> events_;
  std::map<std::string, OrderBook> books_;
};

}  // namespace orderbook
