#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "orderbook/itch.hpp"

namespace orderbook {

// Checks the matching engine against trades that Nasdaq made.
//
// ITCH shows which resting orders traded, but not the incoming order that hit
// them. All fills of one incoming order share a nanosecond timestamp, so this
// class puts it back together, sends it to an OrderBook, and compares the
// fills. Its side and size are the opposite side and the sum of the fills. Its
// limit is the worst price paid, unless some of it was left over: then the
// feed shows that remainder joining the book, with its real price and size.
// Nasdaq may display a remainder at a worse price than it just traded at, to
// avoid locking another market. Its limit is not shown then, so the fills are
// checked first and the remainder is added as an order of its own.
//
// Only 9:31 to 15:59 is checked, which leaves out the opening and closing
// auctions, and not while a stock is halted. After a halt the feed says that
// trading resumed slightly before it lists the reopening auction's trades, so
// checking waits until Nasdaq's own book is no longer crossed. Hidden orders do not appear in the book, so their trades are not
// part of the comparison. Fills at another price ('C' messages) are applied
// but not checked.
class ItchMatchCheck {
 public:
  struct Stats {
    std::uint64_t incoming = 0;        // incoming orders rebuilt
    std::uint64_t matched = 0;         // ... that filled exactly as at Nasdaq
    std::uint64_t fills = 0;           // fills those orders had at Nasdaq
    std::uint64_t several_fills = 0;   // incoming orders with more than one fill
    std::uint64_t several_prices = 0;  // ... and with more than one price
    std::uint64_t with_remainder = 0;  // ... and whose real limit is known
    std::uint64_t repriced = 0;        // remainder displayed at a worse price
    std::uint64_t halted = 0;          // orders added in a halt or reopening: placed directly
    std::uint64_t halted_fills = 0;    // fills in a halt or reopening: not checked
    std::uint64_t resting = 0;         // orders that should rest without trading
    std::uint64_t resting_traded = 0;  // ... but traded in the engine
    std::uint64_t late = 0;            // out of number order: placed directly, not checked
    std::uint64_t unchecked_fills = 0; // 'C' messages in the checked hours
    std::uint64_t books = 0;           // compared at 15:59
    std::uint64_t books_equal = 0;
  };

  // What was sent to the engine for one stock, for use as a benchmark.
  struct Input {
    enum class Kind : std::uint8_t { Rest, Limit, IOC, Cancel, Modify };
    Kind kind;
    Side side;
    std::uint16_t locate;
    Quantity quantity;
    Price price;
    OrderId id;
  };
  std::function<void(const Input&)> on_input;
  std::function<void(const std::string&)> on_mismatch;

  void message(std::span<const unsigned char> bytes);

  const Stats& stats() const { return stats_; }
  const ItchReplay& replay() const { return replay_; }

 private:
  struct Fill {
    OrderId maker;
    Price price;
    Quantity quantity;
    bool operator==(const Fill&) const = default;
  };
  struct Stock {
    OrderBook engine;
    bool trading = false;
    bool reopening = false;   // resumed, but the auction is still being reported
    bool checked() const { return trading && !reopening; }
    OrderId highest = 0;      // highest order number seen
    std::uint64_t time = 0;   // of the fills below
    Side maker_side = Side::Buy;
    std::vector<Fill> fills;  // of an incoming order that may not be complete
  };

  void finish(Stock& stock, std::uint16_t locate, const ItchEvent* remainder);
  void rest(Stock& stock, const ItchEvent& event, OrderId id, Side side);
  void compare_books();
  void resync(Stock& stock, std::uint16_t locate);
  void record(Input::Kind kind, std::uint16_t locate, OrderId id, Side side = Side::Buy,
              Price price = 0, Quantity quantity = 0) const {
    if (on_input) on_input({kind, side, locate, quantity, price, id});
  }

  ItchReplay replay_;
  std::vector<Stock> stocks_;
  Stats stats_;
  bool compared_ = false;
};

}  // namespace orderbook
