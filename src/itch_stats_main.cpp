// Measures how stocks trade on a real day, to compare the simulated market with:
//   itch_stats <file|-> <symbol...>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>

#include "orderbook/itch.hpp"
#include "orderbook/market_stats.hpp"

using namespace orderbook;

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: itch_stats <file|-> <symbol...>\n";
    return 2;
  }
  std::ifstream file;
  const bool standard = std::string(argv[1]) == "-";
  if (!standard) file.open(argv[1], std::ios::binary);
  std::istream& in = standard ? std::cin : file;
  if (!in) {
    std::cerr << "cannot open " << argv[1] << '\n';
    return 2;
  }

  struct Watched {
    std::string symbol;
    OrderBook book;
    MarketStats stats;
    std::uint64_t second = 0;
  };
  std::map<std::uint16_t, Watched> stocks;
  const std::vector<std::string> wanted(argv + 2, argv + argc);
  constexpr std::uint64_t kOpen = 34'200, kSecond = 1'000'000'000;

  const bool complete = read_itch(in, [&](std::span<const unsigned char> bytes) {
    const auto event = decode_itch(bytes);
    if (!event) return;
    if (event->type == 'R') {
      if (std::find(wanted.begin(), wanted.end(), event->symbol) != wanted.end()) {
        stocks[event->locate].symbol = event->symbol;
      }
      return;
    }
    const auto found = stocks.find(event->locate);
    if (found == stocks.end()) return;
    Watched& w = found->second;
    const std::uint64_t now = event->time / kSecond;
    if (now >= kOpen && now < kOpen + 23'400) {
      // The quote that stood at the end of each second that has passed.
      const auto bid = w.book.best_bid(), ask = w.book.best_ask();
      for (w.second = std::max(w.second, kOpen); w.second < now; ++w.second) {
        if (bid && ask && *bid < *ask) {
          w.stats.second(static_cast<int>(w.second - kOpen), static_cast<double>(*bid) / 100,
                         static_cast<double>(*ask) / 100, w.book.depth(Side::Buy, 1)[0].quantity,
                         w.book.depth(Side::Sell, 1)[0].quantity);
        }
      }
    }
    const int at = static_cast<int>(now) - static_cast<int>(kOpen);
    const auto resting = w.book.find(event->id);
    switch (event->type) {
      case 'A':
      case 'F': {
        NewOrder order;
        order.id = event->id;
        order.side = event->side;
        order.price = event->price;
        order.quantity = event->shares;
        w.book.add(order);
        w.stats.order(at);
        break;
      }
      case 'E':
      case 'C':
        if (resting) w.stats.trade(at, event->time, static_cast<int>(resting->side), event->shares);
        reduce_order(w.book, event->id, event->shares);
        break;
      case 'X': reduce_order(w.book, event->id, event->shares); break;
      case 'D':
        w.book.cancel(event->id);
        w.stats.cancel(at);
        break;
      case 'U':
        if (resting) {
          NewOrder order;
          order.id = event->new_id;
          order.side = resting->side;
          order.price = event->price;
          order.quantity = event->shares;
          w.book.cancel(event->id);
          w.book.add(order);
          w.stats.cancel(at);
          w.stats.order(at);
        }
        break;
      default: break;
    }
  });
  MarketStats::header(std::cout);
  for (const auto& [locate, w] : stocks) w.stats.print(std::cout, w.symbol);
  if (!complete) std::cerr << "the file ends partway through a message\n";
  return complete ? 0 : 1;
}
