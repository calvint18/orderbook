// Reads commands from stdin: orderbook_cli [--journal <file>]
#include <iostream>
#include <optional>
#include <string>

#include "orderbook/exchange.hpp"
#include "orderbook/journal.hpp"

using namespace orderbook;

int main(int argc, char** argv) try {
  const bool journaled = argc == 3 && std::string(argv[1]) == "--journal";
  if (argc != 1 && !journaled) {
    std::cerr << "usage: orderbook_cli [--journal <file>]\n";
    return 2;
  }

  Exchange exchange;
  std::optional<Journal> journal;
  if (journaled) {
    journal.emplace(argv[2], [&](std::string_view line) {
      const auto command = parse_command(line);
      if (!command) throw std::runtime_error("journal: unreadable command: " + std::string(line));
      exchange.execute(*command);
    });
    std::cerr << "restored " << journal->records() << " commands\n";
  }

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
    if (journal && command->changes_state()) journal->append(line);
    const std::string reply = exchange.execute(*command);
    if (journal) journal->sync();  // on disk before anyone hears about it
    std::cout << reply << std::flush;
  }
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
