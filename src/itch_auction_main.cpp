// Checks auctions against those in a real ITCH 5.0 day: itch_auction <file | ->
#include <fstream>
#include <iostream>

#include "orderbook/itch_auction.hpp"

using namespace orderbook;

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: itch_auction <file | ->\n";
    return 2;
  }
  std::ios::sync_with_stdio(false);
  std::ifstream file;
  const bool standard_input = std::string(argv[1]) == "-";
  if (!standard_input) {
    file.open(argv[1], std::ios::binary);
    if (!file) {
      std::cerr << "cannot open " << argv[1] << '\n';
      return 1;
    }
  }
  ItchAuctionCheck check;
  int shown = 0;
  check.on_mismatch = [&](const std::string& what) {
    if (shown++ < 20) std::cout << "mismatch: " << what << '\n';
  };
  const bool complete =
      read_itch(standard_input ? std::cin : file,
                [&](std::span<const unsigned char> bytes) { check.message(bytes); });
  check.finish();
  bool same = true;
  for (const auto& [type, s] : check.stats()) {
    same = same && s.same_fills == s.auctions;
    std::cout << "type " << type << ": " << s.auctions << " auctions of " << s.shares
              << " shares, same fills in " << s.same_fills << '\n'
              << "  visible orders traded in " << s.with_visible << " (" << s.visible_orders
              << " orders), same fills in " << s.with_visible_same << '\n'
              << "  same price in " << s.same_price << ", largest difference $"
              << static_cast<double>(s.largest_price_difference) / 10'000 << '\n'
              << "  orders with a better limit than displayed: " << s.moved << '\n';
    if (s.withheld > 0) {
      std::cout << "  without " << s.withheld
                << " sell orders withheld while short sales were restricted: same fills in "
                << s.same_without_withheld << '\n';
    }
  }
  if (!complete) std::cerr << "warning: input is truncated\n";
  return complete && same ? 0 : 1;
}
