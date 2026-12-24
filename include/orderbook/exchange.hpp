#pragma once

#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "orderbook/order_book.hpp"

namespace orderbook {

struct Command {
  enum class Kind { Add, Cancel, Modify, Book, Orders };
  Kind kind = Kind::Book;
  std::string symbol;
  // Cancel uses only id and trader; Modify also price and quantity. For both, a
  // trader other than 0 must own the order. Orders uses only trader.
  NewOrder order;
  bool changes_state() const { return kind != Kind::Book && kind != Kind::Orders; }
};

// The grammar, for help output.
extern const char* const kCommandHelp;

std::optional<Command> parse_command(std::string_view line);

// Tells a trader about an order other than the one just sent.
struct Notice {
  TraderId trader;
  std::string text;
};

// One order book per symbol, driven by text commands. Replies are fully
// determined by the commands so far, so replaying them restores the state.
class Exchange {
 public:
  // The reply is zero or more detail lines followed by exactly one line that
  // starts with "ok" or "rejected:".
  std::string execute(const Command& command);

  // The same, but the reply covers only the command's own order and names no
  // other orders. What happened to those is added to `notices`.
  std::string execute(const Command& command, std::vector<Notice>& notices);

  // Runs a journaled command. Throws std::runtime_error if it is not valid.
  void replay(std::string_view line);

  const OrderBook* find(const std::string& symbol) const;

  // A snapshot of every book. load() throws std::runtime_error if it is invalid.
  void save(std::ostream& out) const;
  static Exchange load(std::istream& in);

 private:
  std::string run(const Command& command, std::vector<Notice>* notices);
  std::map<std::string, OrderBook> books_;
};

}  // namespace orderbook
