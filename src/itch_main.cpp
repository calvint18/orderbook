// Replays an ITCH 5.0 file: itch_replay <file | -> [symbol...]
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>

#include "orderbook/itch.hpp"

using namespace orderbook;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: itch_replay <file | -> [symbol...]\n";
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

  ItchReplay replay;
  const auto start = std::chrono::steady_clock::now();
  replay.read(standard_input ? std::cin : file);
  const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;

  const auto& stats = replay.stats();
  std::cout << stats.messages << " messages, " << stats.book_events << " book events, "
            << stats.unknown_orders << " unknown orders, " << stats.malformed << " malformed\n";
  std::cout << "regular-hours executions: " << stats.executions << ", at best price "
            << stats.executions_at_best_price << ", next in priority "
            << stats.executions_in_priority << '\n'
            << "at 15:59: " << stats.symbols_quoted_at_close << " two-sided books, "
            << stats.symbols_crossed_at_close << " crossed\n";
  std::size_t left = 0;
  for (const auto& stock : replay.stocks()) left += stock.book.size();
  std::cout << left << " orders left at the end\n";
  std::cerr << static_cast<double>(stats.messages) / elapsed.count() / 1e6
            << " M messages/s, including reading\n";

  std::cout << std::fixed << std::setprecision(4);
  bool failed = stats.truncated;
  if (stats.truncated) std::cerr << "warning: input is truncated\n";
  for (int i = 2; i < argc; ++i) {
    const auto* stock = replay.find(argv[i]);
    if (!stock) {
      std::cerr << "no such symbol: " << argv[i] << '\n';
      failed = true;
      continue;
    }
    std::cout << stock->symbol << '\n';
    for (Side side : {Side::Sell, Side::Buy}) {
      for (const LevelInfo& level : stock->book.depth(side, 5)) {
        std::cout << (side == Side::Buy ? "  bid " : "  ask ")
                  << static_cast<double>(level.price) / 10'000 << " x " << level.quantity << '\n';
      }
    }
  }
  return failed ? 1 : 0;
}
