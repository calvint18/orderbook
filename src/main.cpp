// Reads commands from stdin: orderbook_cli [--journal <file>]
#include <iostream>
#include <optional>
#include <string>

#include "orderbook/journal.hpp"

using namespace orderbook;

int main(int argc, char** argv) try {
  const bool journaled = argc == 3 && std::string(argv[1]) == "--journal";
  if (argc != 1 && !journaled) {
    std::cerr << "usage: orderbook_cli [--journal <file>]\n";
    return 2;
  }

  std::optional<Store> store;
  if (journaled) {
    store.emplace(argv[2], 100'000);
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
