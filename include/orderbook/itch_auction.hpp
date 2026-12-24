#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "orderbook/itch.hpp"

namespace orderbook {

// A 'Q' message: the result of an auction.
struct ItchAuction {
  std::uint16_t locate = 0;
  std::uint64_t time = 0;
  std::uint64_t shares = 0;
  Price price = 0;
  char type = 0;  // O opening, C closing, H after a halt or IPO, and others
};
std::optional<ItchAuction> decode_auction(std::span<const unsigned char> bytes);

// Checks auctions against those that Nasdaq held.
//
// The feed gives an auction's price and size, and lists the orders on the
// visible book that traded in it. It does not show orders sent only for the
// auction, except for their total on each side: the auction's size less the
// visible orders that traded. This class adds those totals to the visible book
// as one market order per side, holds the auction with Nasdaq's price as the
// reference, and requires the same size and the same fill for every visible
// order. The price can differ slightly: unfilled auction-only orders, which the
// feed leaves out, decide between prices that trade equally much. So that is
// counted separately.
//
// After a halt, some fills are listed up to a few milliseconds after the total,
// so each auction is compared a little later. Nasdaq may display an order one
// tick worse than its limit. If one traded at a price that its displayed price
// does not allow, its real limit was at least that, and it is moved there.
class ItchAuctionCheck {
 public:
  struct Stats {
    std::uint64_t auctions = 0;          // with at least one share traded
    std::uint64_t same_fills = 0;        // same size, and the same for each visible order
    std::uint64_t same_price = 0;
    Price largest_price_difference = 0;
    std::uint64_t moved = 0;             // orders displayed at a worse price than their limit
    std::uint64_t shares = 0;
    std::uint64_t with_visible = 0;      // in which visible orders traded
    std::uint64_t with_visible_same = 0;  // ... with the same fills
    std::uint64_t visible_orders = 0;    // that traded
  };
  std::function<void(const std::string&)> on_mismatch;

  void message(std::span<const unsigned char> bytes);
  void finish();  // at the end of the feed
  const std::map<char, Stats>& stats() const { return stats_; }  // by auction type

 private:
  // Visible orders that traded so far, and the book as it was before them.
  struct Pending {
    std::uint64_t time = 0;
    std::optional<ItchAuction> auction;  // once its total is known
    OrderBook book;
    std::map<OrderId, Quantity> filled;
  };
  void check(Pending& pending);

  ItchReplay replay_;
  std::map<std::uint16_t, Pending> pending_;  // by stock
  std::map<char, Stats> stats_;
};

}  // namespace orderbook
