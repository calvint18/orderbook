// Copies the messages of a few stocks to a smaller ITCH file:
//   itch_filter <file | -> <output> <symbol...>
#include <fstream>
#include <iostream>
#include <set>

#include "orderbook/itch.hpp"

using namespace orderbook;

int main(int argc, char** argv) {
  if (argc < 4) {
    std::cerr << "usage: itch_filter <file | -> <output> <symbol...>\n";
    return 2;
  }
  std::ios::sync_with_stdio(false);
  const bool standard_input = std::string(argv[1]) == "-";
  std::ifstream file;
  if (!standard_input) file.open(argv[1], std::ios::binary);
  std::ofstream out(argv[2], std::ios::binary);
  if (!file || !out) {
    std::cerr << "cannot open " << (file ? argv[2] : argv[1]) << '\n';
    return 1;
  }
  const std::set<std::string> symbols(argv + 3, argv + argc);
  std::vector<bool> wanted(1 << 16);
  const bool complete = read_itch(
      standard_input ? std::cin : file, [&](std::span<const unsigned char> bytes) {
        if (bytes.size() < 11) return;
        const std::size_t locate = static_cast<std::size_t>(bytes[1] << 8 | bytes[2]);
        if (bytes[0] == 'R') {
          const auto event = decode_itch(bytes);
          wanted[locate] = event && symbols.contains(event->symbol);
        }
        if (!wanted[locate]) return;
        out.put(static_cast<char>(bytes.size() >> 8)).put(static_cast<char>(bytes.size()));
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
      });
  if (!complete) std::cerr << "warning: input is truncated\n";
  if (!out.flush()) {
    std::cerr << "cannot write " << argv[2] << '\n';
    return 1;
  }
  return complete ? 0 : 1;
}
