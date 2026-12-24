// Checks the matching engine against a real ITCH 5.0 day:
//   itch_match <file | -> [--record <file> <symbol...>]
// --record saves what the named stocks sent to the engine, for orderbook_bench.
#include <fstream>
#include <iostream>
#include <set>

#include "orderbook/itch_match.hpp"

using namespace orderbook;

int main(int argc, char** argv) {
  const bool recording = argc >= 5 && std::string(argv[2]) == "--record";
  if (argc != 2 && !recording) {
    std::cerr << "usage: itch_match <file | -> [--record <file> <symbol...>]\n";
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

  ItchMatchCheck check;
  int shown = 0;
  check.on_mismatch = [&](const std::string& what) {
    if (shown++ < 20) std::cout << "mismatch: " << what << '\n';
  };
  std::ofstream output;
  if (recording) {
    output.open(argv[3], std::ios::binary);
    const std::set<std::string> symbols(argv + 4, argv + argc);
    check.on_input = [&, symbols](const ItchMatchCheck::Input& input) {
      if (!symbols.contains(check.replay().stocks()[input.locate].symbol)) return;
      output.write(reinterpret_cast<const char*>(&input), sizeof input);
    };
  }
  const bool complete =
      read_itch(standard_input ? std::cin : file,
                [&](std::span<const unsigned char> bytes) { check.message(bytes); });

  const auto& s = check.stats();
  std::cout << check.replay().stats().messages << " messages\n"
            << "incoming orders: " << s.incoming << ", filled exactly as at Nasdaq: " << s.matched
            << " (" << s.incoming - s.matched << " differ)\n"
            << "  fills " << s.fills << "; orders with several fills " << s.several_fills
            << ", with several prices " << s.several_prices << ", with a known limit "
            << s.with_remainder << '\n'
            << "  remainders displayed at a worse price: " << s.repriced << '\n'
            << "resting orders: " << s.resting << ", wrongly traded: " << s.resting_traded << '\n'
            << "not checked: " << s.late << " late orders, " << s.halted << " orders and "
            << s.halted_fills << " fills in halts and reopenings, " << s.unchecked_fills
            << " fills at another price\n"
            << "books equal at 15:59: " << s.books_equal << " of " << s.books << '\n';
  if (!complete) std::cerr << "warning: input is truncated\n";
  if (recording && !output.flush()) {
    std::cerr << "cannot write " << argv[3] << '\n';
    return 1;
  }
  return complete && s.incoming == s.matched && s.resting_traded == 0 ? 0 : 1;
}
