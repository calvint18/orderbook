#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "orderbook/order_book.hpp"

namespace orderbook {

struct Command {
  enum class Kind { Add, Cancel, Modify, Book };
  Kind kind = Kind::Book;
  std::string symbol;
  NewOrder order;  // Cancel uses only id; Modify uses id, price and quantity
  bool changes_state() const { return kind != Kind::Book; }
};

// The grammar, for help output.
extern const char* const kCommandHelp;

std::optional<Command> parse_command(std::string_view line);

// One order book per symbol, driven by text commands. Replies are fully
// determined by the commands so far, so replaying them restores the state.
class Exchange {
 public:
  // The reply is zero or more detail lines followed by exactly one line that
  // starts with "ok" or "rejected:".
  std::string execute(const Command& command);

  // Runs a journaled command. Throws std::runtime_error if it is not valid.
  void replay(std::string_view line);

  const OrderBook* find(const std::string& symbol) const;

 private:
  std::map<std::string, OrderBook> books_;
};

}  // namespace orderbook
