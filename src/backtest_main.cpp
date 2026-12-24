// Replays a real ITCH 5.0 day for a simple market maker:
//   itch_backtest <file | -> <latency in microseconds> <symbol...>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>

#include "orderbook/backtest.hpp"

using namespace orderbook;

int main(int argc, char** argv) {
  char* end = nullptr;
  const auto latency = argc > 2 ? std::strtoul(argv[2], &end, 10) : 0;
  if (argc < 4 || end == argv[2] || *end != '\0') {
    std::cerr << "usage: itch_backtest <file | -> <latency in microseconds> <symbol...>\n";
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

  struct Pair {
    std::string symbol;
    QuoteBacktest queued;
    QuoteBacktest first;
  };
  QuoteBacktest::Settings settings;
  settings.latency = latency * 1000;
  QuoteBacktest::Settings shortcut = settings;
  shortcut.first_in_queue = true;
  const std::set<std::string> symbols(argv + 3, argv + argc);
  std::map<std::uint16_t, Pair> tests;
  ItchReplay replay;
  const bool complete = read_itch(
      standard_input ? std::cin : file, [&](std::span<const unsigned char> bytes) {
        const auto event = decode_itch(bytes);
        if (!event || event->type == 0) return;
        if (event->type == 'R' && symbols.contains(event->symbol)) {
          tests.try_emplace(event->locate, event->symbol, QuoteBacktest(settings),
                            QuoteBacktest(shortcut));
        }
        const auto test = tests.find(event->locate);
        if (test == tests.end()) return;
        const bool trades = event->type != 'R' && event->type != 'H';
        if (trades && event->locate < replay.stocks().size()) {
          const OrderBook& book = replay.stocks()[event->locate].book;
          test->second.queued.before(*event, book);
          test->second.first.before(*event, book);
        }
        replay.apply(*event);
        if (trades) {
          const OrderBook& book = replay.stocks()[event->locate].book;
          test->second.queued.after(*event, book);
          test->second.first.after(*event, book);
        }
      });

  std::cout << std::fixed << std::setprecision(2)
            << "symbol  method            fills    shares  edge c/sh  drift c/sh    profit $\n";
  for (auto& [locate, test] : tests) {
    for (QuoteBacktest* run : {&test.queued, &test.first}) {
      run->finish();
      const auto& s = run->stats();
      const auto cents = [&](std::int64_t money) {
        return s.shares ? static_cast<double>(money) / 200 / static_cast<double>(s.shares) : 0.0;
      };
      std::cout << std::left << std::setw(8) << test.symbol << std::setw(14)
                << (run == &test.queued ? "real queue" : "always first") << std::right
                << std::setw(9) << s.fills << std::setw(10) << s.shares << std::setw(11)
                << cents(s.edge) << std::setw(12) << cents(s.drift) << std::setw(12)
                << static_cast<double>(s.profit) / 20'000 << '\n';
    }
  }
  if (!complete) std::cerr << "warning: input is truncated\n";
  return complete ? 0 : 1;
}
