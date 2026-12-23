#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>

#include "check.hpp"
#include "orderbook/exchange.hpp"
#include "orderbook/journal.hpp"

using namespace orderbook;
namespace fs = std::filesystem;

namespace {

const fs::path kDir = fs::temp_directory_path() / ("orderbook_test_" + std::to_string(getpid()));
const std::string kPath = (kDir / "journal").string();

std::string slurp() {
  std::ostringstream out;
  out << std::ifstream(kPath, std::ios::binary).rdbuf();
  return out.str();
}
void overwrite(const std::string& content) {
  std::ofstream(kPath, std::ios::binary | std::ios::trunc) << content;
}
std::vector<std::string> load() {
  std::vector<std::string> records;
  Journal journal(kPath, [&](std::string_view r) { records.emplace_back(r); });
  return records;
}
bool load_fails() {
  try {
    load();
    return false;
  } catch (const std::runtime_error&) {
    return true;
  }
}

std::string random_command(std::mt19937& rng) {
  const auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
  const std::string where = std::string(pick(0, 1) ? " ABC " : " XYZ ") + std::to_string(pick(1, 200));
  const std::string side = pick(0, 1) ? " buy " : " sell ";
  const auto number = [&](int lo, int hi) { return std::to_string(pick(lo, hi)); };
  switch (pick(0, 6)) {
    case 0: return "cancel" + where;
    case 1: return "modify" + where + ' ' + number(90, 110) + ' ' + number(1, 50);
    case 2: return "market" + where + side + number(1, 50);
    case 3: return "stop" + where + side + number(90, 110) + ' ' + number(1, 50);
    default:
      return "limit" + where + side + number(90, 110) + ' ' + number(1, 50) + " trader=" +
             number(0, 3) + " display=" + number(0, 9);
  }
}

// A restored exchange must also behave the same from then on, which covers
// state that is not directly visible, such as queue order and waiting stops.
void restored_exchange_is_equivalent() {
  std::mt19937 rng(5);
  Exchange original;
  {
    Journal journal(kPath, [](std::string_view) { CHECK(false); });
    for (int i = 0; i < 5000; ++i) {
      const std::string line = random_command(rng);
      journal.append(line);
      original.execute(*parse_command(line));
      if (i % 100 == 0) journal.sync();
    }
    journal.sync();
  }
  Exchange restored;
  Journal journal(kPath, [&](std::string_view r) { restored.execute(*parse_command(r)); });
  CHECK(journal.records() == 5000);
  for (int i = 0; i < 5000; ++i) {
    const Command command = *parse_command(random_command(rng));
    CHECK(original.execute(command) == restored.execute(command));
  }
}

void survives_a_cut_at_any_byte() {
  const std::vector<std::string> records{"first", "second record", "", "fourth"};
  std::vector<std::size_t> ends{0};
  overwrite("");
  {
    Journal journal(kPath, [](std::string_view) {});
    for (const auto& r : records) {
      journal.append(r);
      journal.sync();
      ends.push_back(slurp().size());
    }
  }
  const std::string full = slurp();
  for (std::size_t cut = 0; cut <= full.size(); ++cut) {
    overwrite(full.substr(0, cut));
    std::size_t whole = 0;
    while (whole < records.size() && ends[whole + 1] <= cut) ++whole;
    CHECK(load() == std::vector<std::string>(records.begin(), records.begin() + static_cast<std::ptrdiff_t>(whole)));
    {  // and the file is usable again
      Journal journal(kPath, [](std::string_view) {});
      journal.append("after");
      journal.sync();
    }
    CHECK(load().size() == whole + 1 && load().back() == "after");
  }

  // Any changed byte before the last record is corruption, never ignored.
  for (std::size_t i = 0; i < ends[3]; ++i) {
    std::string bad = full;
    bad[i] = static_cast<char>(bad[i] ^ 1);
    overwrite(bad);
    CHECK(load_fails());
    CHECK(slurp() == bad);  // and the evidence is left alone
  }
  overwrite(full.substr(ends[1]));  // first record missing
  CHECK(load_fails());
}

void refuses_misuse() {
  overwrite("");
  Journal journal(kPath, [](std::string_view) {});
  CHECK(load_fails());  // already locked
  bool threw = false;
  try {
    journal.append("two\nlines");
  } catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(threw);
}

void parser_rejects_bad_commands() {
  for (const char* line :
       {"", "limit", "limit A", "limit A 1 buy 100", "limit A 1 buy 100 5 6", "limit A 1 up 100 5",
        "limit A 1 buy 100 -5", "limit A 1 buy 100 5x", "limit A 1 buy 1e3 5", "limit A/B 1 buy 1 1",
        "limit TOOLONGNAME 1 buy 1 1", "limit A 1 buy 1 1 color=red", "limit A 1 buy 1 1 self=",
        "limit A 1 buy 1 4294967296", "market A 1 buy", "stop A 1 buy 5", "cancel A", "cancel A 1 2",
        "modify A 1 5", "book", "book A B", "LIMIT A 1 buy 1 1"}) {
    CHECK(!parse_command(line));
  }
  const auto c = parse_command("  stoplimit A.B 7 sell -5 -6 9 trader=3 self=incoming display=2\r");
  CHECK(c && c->symbol == "A.B" && c->order.id == 7 && c->order.side == Side::Sell);
  CHECK(c->order.stop_price == -5 && c->order.price == -6 && c->order.quantity == 9);
  CHECK(c->order.trader == 3 && c->order.self_trade == SelfTrade::CancelIncoming && c->order.display == 2);
}

}  // namespace

int main() {
  fs::create_directory(kDir);
  restored_exchange_is_equivalent();
  survives_a_cut_at_any_byte();
  refuses_misuse();
  parser_rejects_bad_commands();
  fs::remove_all(kDir);
  std::cout << "journal tests passed\n";
}
