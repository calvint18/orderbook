// Arbitrage between pairs of similar securities on a real ITCH 5.0 day, for an
// order that takes longer and longer to arrive. Pairs that share a security are
// independent of each other, so they may all take the same shares:
//   pair_arbitrage <file | -> <edge in basis points> <A/B> [C/D ...]
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "orderbook/feed_book.hpp"
#include "orderbook/itch.hpp"
#include "orderbook/pair_arbitrage.hpp"

using namespace orderbook;

namespace {

constexpr std::array<std::uint64_t, 7> kLatencies = {
    0, 10'000, 100'000, 1'000'000, 10'000'000, 100'000'000, 500'000'000};
constexpr std::uint64_t kMinute = 60'000'000'000;
constexpr std::uint64_t kFrom = (9 * 60 + 35) * kMinute, kTo = (15 * 60 + 55) * kMinute;

struct Pair {
  std::string names[2];
  std::vector<PairArbitrage> runs;
};
struct Stock {
  FeedBook book;
  PairArbitrage::Quote quote;
  std::vector<std::pair<std::size_t, int>> pairs;  // which pair, and which side of it
};

}  // namespace

int main(int argc, char** argv) {
  char* end = nullptr;
  const double basis_points = argc > 2 ? std::strtod(argv[2], &end) : 0;
  if (argc < 4 || end == argv[2] || *end != '\0' ||
      !std::isfinite(basis_points)) {
    std::cerr << "usage: pair_arbitrage <file | -> <edge in basis points> <A/B> [C/D ...]\n";
    return 2;
  }
  std::vector<Pair> pairs;
  for (int i = 3; i < argc; ++i) {
    const std::string both = argv[i];
    const auto slash = both.find('/');
    if (slash == std::string::npos || both.substr(0, slash) == both.substr(slash + 1)) {
      std::cerr << "not a pair: " << both << '\n';
      return 2;
    }
    Pair pair{{both.substr(0, slash), both.substr(slash + 1)}, {}};
    for (const std::uint64_t latency : kLatencies) {
      PairArbitrage::Settings settings;
      settings.latency = latency;
      settings.edge = basis_points * 1e-4;
      pair.runs.emplace_back(settings);
    }
    pairs.push_back(std::move(pair));
  }
  std::ios::sync_with_stdio(false);
  std::ifstream file;
  const bool standard_input = std::string(argv[1]) == "-";
  if (!standard_input) file.open(argv[1], std::ios::binary);
  if (!standard_input && !file) {
    std::cerr << "cannot open " << argv[1] << '\n';
    return 1;
  }

  std::map<std::uint16_t, Stock> stocks;
  const bool complete = read_itch(standard_input ? std::cin : file, [&](std::span<const unsigned char> bytes) {
    const auto event = decode_itch(bytes);
    if (!event || event->type == 0 || event->type == 'H') return;
    if (event->type == 'R') {
      for (std::size_t p = 0; p < pairs.size(); ++p) {
        for (const int side : {0, 1}) {
          if (pairs[p].names[side] == event->symbol) stocks[event->locate].pairs.emplace_back(p, side);
        }
      }
      return;
    }
    const auto found = stocks.find(event->locate);
    if (found == stocks.end()) return;
    Stock& stock = found->second;
    switch (event->type) {
      case 'A':
      case 'F': stock.book.add(event->id, event->side, event->price, event->shares); break;
      case 'E':
      case 'C':
      case 'X': stock.book.reduce(event->id, event->shares); break;
      case 'D': stock.book.remove(event->id); break;
      case 'U': {
        const auto old = stock.book.remove(event->id);
        if (old.known) stock.book.add(event->new_id, old.side, event->price, event->shares);
        break;
      }
    }
    const auto bid = stock.book.best(Side::Buy), ask = stock.book.best(Side::Sell);
    const PairArbitrage::Quote now{bid.price, ask.price, bid.shares, ask.shares};
    const auto& was = stock.quote;
    if (now.bid == was.bid && now.ask == was.ask && now.bid_shares == was.bid_shares &&
        now.ask_shares == was.ask_shares) {
      return;
    }
    stock.quote = now;
    if (event->time < kFrom || event->time >= kTo) return;
    for (const auto& [p, side] : stock.pairs) {
      for (PairArbitrage& run : pairs[p].runs) run.quote(side, event->time, now);
    }
  });

  for (std::size_t p = 0; p < pairs.size(); ++p) {
    for (const int side : {0, 1}) {
      const bool listed = std::ranges::any_of(stocks, [&](const auto& stock) {
        return std::ranges::count(stock.second.pairs, std::pair{p, side}) > 0;
      });
      if (!listed) std::cerr << "warning: " << pairs[p].names[side] << " is not in this file\n";
    }
  }
  std::cout << std::fixed << std::setprecision(2)
            << "pair           latency us   trades   left     volume $   seen $    got $   fees $  profit $\n";
  const auto print = [](const std::string& name, std::size_t i, const PairArbitrage::Stats& s) {
    std::cout << std::left << std::setw(13) << name << std::right << std::setw(12)
              << kLatencies[i] / 1000 << std::setw(9) << s.trades << std::setw(7) << s.left << std::setw(13)
              << std::setprecision(0) << s.volume << std::setprecision(2) << std::setw(9) << s.seen
              << std::setw(9) << s.got << std::setw(9) << s.fees << std::setw(10) << s.profit << '\n';
  };
  std::array<PairArbitrage::Stats, kLatencies.size()> all;
  for (Pair& pair : pairs) {
    for (std::size_t i = 0; i < kLatencies.size(); ++i) {
      pair.runs[i].finish();
      const auto& s = pair.runs[i].stats();
      print(pair.names[0] + "/" + pair.names[1], i, s);
      all[i].trades += s.trades;
      all[i].left += s.left;
      all[i].volume += s.volume;
      all[i].seen += s.seen;
      all[i].got += s.got;
      all[i].fees += s.fees;
      all[i].profit += s.profit;
    }
  }
  for (std::size_t i = 0; i < kLatencies.size(); ++i) print("all", i, all[i]);
  if (!complete) std::cerr << "warning: input is truncated\n";
  return complete ? 0 : 1;
}
