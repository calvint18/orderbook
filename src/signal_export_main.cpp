// Saves the signals of each stock four times a second, for research/train.py:
//   signal_export <day.itch> <output folder>
// Each row is Signals::kCount + 2 floats: the signals, the best bid and the best
// ask. It covers 9:31 to 15:59, and rows without a proper quote are all zero.
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>

#include "orderbook/itch.hpp"
#include "orderbook/signals.hpp"

using namespace orderbook;

int main(int argc, char** argv) {
  if (argc != 3) {
    std::cerr << "usage: signal_export <day.itch> <output folder>\n";
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    std::cerr << "cannot open " << argv[1] << '\n';
    return 1;
  }
  struct Stock {
    std::string symbol;
    FeedBook book;
    Signals signals;
    std::vector<float> rows;
  };
  std::vector<std::unique_ptr<Stock>> stocks(1 << 16);
  std::vector<Stock*> all;
  Stock* spy = nullptr;
  Stock* qqq = nullptr;
  constexpr std::uint64_t kSecond = 1'000'000'000, kStep = kSecond / 4;
  constexpr std::uint64_t kFrom = (9 * 60 + 31) * 60 * kSecond, kTo = (15 * 60 + 59) * 60 * kSecond;
  std::uint64_t next = kFrom;

  const bool complete = read_itch(in, [&](std::span<const unsigned char> bytes) {
    if (bytes.size() < 11) return;
    if (bytes[0] == 'R') {
      const auto event = decode_itch(bytes);
      if (!event) return;
      auto& stock = stocks[event->locate];
      stock = std::make_unique<Stock>();
      stock->symbol = event->symbol;
      all.push_back(stock.get());
      if (event->symbol == "SPY") spy = stock.get();
      if (event->symbol == "QQQ") qqq = stock.get();
      return;
    }
    if (bytes.size() != fast_itch::itch_size(bytes[0])) return;
    const std::uint64_t time = fast_itch::time(bytes.data());
    for (; next < time && next < kTo; next += kStep) {
      const auto market = spy ? spy->signals.moves(next) : Signals::Three{};
      const auto tech = qqq ? qqq->signals.moves(next) : Signals::Three{};
      for (Stock* s : all) {
        const auto values = s->signals.values(next, s->book, market, tech);
        s->rows.insert(s->rows.end(), values.begin(), values.end());
        const bool valid = s->signals.valid();
        s->rows.push_back(valid ? static_cast<float>(s->signals.bid().price) : 0.f);
        s->rows.push_back(valid ? static_cast<float>(s->signals.ask().price) : 0.f);
      }
    }
    Stock* stock = stocks[fast_itch::locate(bytes.data())].get();
    if (!stock) return;
    const auto update = fast_itch::apply(stock->book, bytes.data());
    stock->signals.update(time, stock->book, update);
  });
  std::filesystem::create_directories(argv[2]);
  for (const Stock* s : all) {
    std::ofstream out(std::filesystem::path(argv[2]) / (s->symbol + ".f32"), std::ios::binary);
    out.write(reinterpret_cast<const char*>(s->rows.data()),
              static_cast<std::streamsize>(s->rows.size() * sizeof(float)));
    if (!out) return 1;
  }
  return complete ? 0 : 1;
}
