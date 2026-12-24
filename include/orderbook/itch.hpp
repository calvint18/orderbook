#pragma once

#include <cstdint>
#include <istream>
#include <span>
#include <string>
#include <vector>

#include "orderbook/order_book.hpp"

namespace orderbook {

// Rebuilds one book per stock from a Nasdaq TotalView-ITCH 5.0 feed. The feed
// reports what the exchange already matched, so nothing is matched here.
// Prices are in ITCH units of 1/10000 dollar.
class ItchReplay {
 public:
  struct Stats {
    std::uint64_t messages = 0;
    std::uint64_t book_events = 0;     // messages that change a book
    std::uint64_t unknown_orders = 0;  // refer to an order that is not on the book
    std::uint64_t malformed = 0;       // too short, or with impossible values
    // Executions during regular hours at the order's own price, and how many of
    // them hit the order that price-time priority says is next. Nasdaq decided
    // these, so they test the rebuilt books against an independent source.
    std::uint64_t executions = 0;
    std::uint64_t executions_in_priority = 0;
    std::uint64_t executions_at_best_price = 0;
    std::uint64_t symbols_crossed_at_close = 0;  // bid at or above ask at 15:59
    std::uint64_t symbols_quoted_at_close = 0;   // with both a bid and an ask
    bool truncated = false;            // input ended partway through a message
  };

  struct Stock {
    std::string symbol;
    OrderBook book;
  };

  // Handles one message, without its length prefix.
  void message(std::span<const unsigned char> bytes);

  // Reads messages that each follow a two-byte big-endian length, the format
  // of Nasdaq's daily files. A zero length ends the session.
  void read(std::istream& in);

  const Stats& stats() const { return stats_; }
  const Stock* find(const std::string& symbol) const;
  const std::vector<Stock>& stocks() const { return stocks_; }  // by stock locate code

 private:
  Stock& stock(std::uint16_t locate);
  void add(OrderBook& book, OrderId id, Side side, Quantity shares, Price price);
  void reduce(OrderBook& book, OrderId id, Quantity shares);

  void check_execution(const OrderBook& book, OrderId id);
  void check_quotes();

  bool quotes_checked_ = false;
  Stats stats_;
  std::vector<Stock> stocks_;
};

}  // namespace orderbook
