// Reads commands from stdin: orderbook_cli [--journal <file> [--snapshot-every <commands>]]
#include <charconv>
#include <iostream>
#include <optional>
#include <string>

#include "orderbook/journal.hpp"

using namespace orderbook;

int main(int argc, char** argv) try {
  std::string journal;
  std::uint64_t snapshot_every = 100'000;
  bool valid = argc % 2 == 1;
  for (int i = 1; valid && i < argc; i += 2) {
    const std::string name = argv[i];
    const std::string value = argv[i + 1];
    if (name == "--journal") {
      journal = value;
    } else if (name == "--snapshot-every") {
      const char* end = value.data() + value.size();
      const auto [ptr, error] = std::from_chars(value.data(), end, snapshot_every);
      valid = error == std::errc{} && ptr == end && snapshot_every > 0;
    } else {
      valid = false;
    }
  }
  if (!valid) {
    std::cerr << "usage: orderbook_cli [--journal <file> [--snapshot-every <commands>]]\n";
    return 2;
  }

  std::optional<Store> store;
  if (!journal.empty()) {
    store.emplace(journal, snapshot_every);
    std::cerr << "replayed " << store->replayed() << " commands\n";
  }
  Exchange unsaved;
  Exchange& exchange = store ? store->exchange() : unsaved;

  std::string line;
  while (std::getline(std::cin, line)) {
    const auto start = line.find_first_not_of(" \t\r");
    if (start == std::string::npos || line[start] == '#') continue;
    if (line == "quit") break;
    if (line == "help") {
      std::cout << kCommandHelp << std::flush;
      continue;
    }
    const auto command = parse_command(line);
    if (!command) {
      std::cout << "error: bad command (try help)" << std::endl;
      continue;
    }
    if (store && command->changes_state()) store->log(line);
    const std::string reply = exchange.execute(*command);
    if (store) store->sync();  // on disk before anyone hears about it
    std::cout << reply << std::flush;
  }
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
