#include <unistd.h>

#include <cctype>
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
  Journal journal(kPath);
  journal.load([&](std::string_view r) { records.emplace_back(r); });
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
    Journal journal(kPath);
    journal.load([](std::string_view) { CHECK(false); });
    for (int i = 0; i < 5000; ++i) {
      const std::string line = random_command(rng);
      journal.append(line);
      original.execute(*parse_command(line));
      if (i % 100 == 0) journal.sync();
    }
    journal.sync();
  }
  Exchange restored;
  Journal journal(kPath);
  journal.load([&](std::string_view r) { restored.replay(r); });
  CHECK(journal.next_sequence() == 5000);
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
    Journal journal(kPath);
    journal.load([](std::string_view) {});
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
      Journal journal(kPath);
    journal.load([](std::string_view) {});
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
  Journal journal(kPath);
    journal.load([](std::string_view) {});
  CHECK(load_fails());  // already locked
  bool threw = false;
  try {
    journal.append("two\nlines");
  } catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(threw);
}

void copy_over(const std::string& from, const std::string& to) {
  fs::copy_file(from, to, fs::copy_options::overwrite_existing);
}

void snapshots_restore_everything() {
  const std::string snapshot = kPath + ".snapshot";
  fs::remove(kPath);
  std::mt19937 rng(9);
  Exchange original;
  const auto run = [&](Store& store, int count) {
    for (int i = 0; i < count; ++i) {
      const std::string line = random_command(rng);
      const Command command = *parse_command(line);
      store.log(line);
      CHECK(store.exchange().execute(command) == original.execute(command));
      store.sync();
    }
  };
  for (int restart = 0; restart < 30; ++restart) {
    Store store(kPath, 70);
    CHECK(store.replayed() < 70);
    run(store, 101);
  }

  // A crash after the snapshot is renewed but before the journal is cleared.
  const std::string old_journal = kPath + ".old";
  {
    Store store(kPath, 1'000'000);
    run(store, 50);
    copy_over(kPath, old_journal);
    store.snapshot();
  }
  CHECK(fs::file_size(kPath) == 0);
  copy_over(old_journal, kPath);
  {
    Store store(kPath, 1'000'000);
    CHECK(store.replayed() == 0);
    run(store, 50);
  }
  {
    Store store(kPath, 1'000'000);
    CHECK(store.replayed() == 50);
    run(store, 50);
  }

  const auto fails = [] {
    try {
      Store store(kPath, 70);
      return false;
    } catch (const std::runtime_error&) {
      return true;
    }
  };
  // A damaged or missing snapshot must never pass for an empty exchange.
  copy_over(snapshot, old_journal);
  // Changing one digit leaves a readable file with a wrong number in it.
  for (std::streamoff at = 0; at < 400; ++at) {
    copy_over(old_journal, snapshot);
    std::fstream file(snapshot, std::ios::in | std::ios::out | std::ios::binary);
    file.seekg(at);
    const int byte = file.get();
    if (!std::isdigit(byte)) continue;
    file.seekp(at);
    file.put(byte == '1' ? '2' : '1');
    file.close();
    CHECK(fails());
  }
  fs::remove(snapshot);
  CHECK(fails());
  copy_over(old_journal, snapshot);
  CHECK(!fails());
}

void traders_see_only_their_own() {
  Exchange exchange;
  std::vector<Notice> notices;
  const auto send = [&](const std::string& line) {
    notices.clear();
    return exchange.execute(*parse_command(line), notices);
  };
  send("limit A 1 sell 100 5 trader=1");
  send("stop A 2 buy 100 1 trader=2");
  send("limit A 3 sell 101 5 trader=1");
  CHECK(send("cancel A 1 trader=2") == "rejected: no such order\n");
  CHECK(send("cancel A 2 trader=1") == "rejected: no such order\n");
  CHECK(send("modify A 1 100 1 trader=2") == "rejected: no such order\n");

  CHECK(send("market A 4 buy 5 trader=3") == "trade 5 @ 100\nok filled=5 resting=0\n");
  std::string all;
  for (const Notice& n : notices) all += std::to_string(n.trader) + ' ' + n.text;
  CHECK(all ==
        "2 * triggered A 2\n1 * fill A 1 5 @ 100\n1 * fill A 3 1 @ 101\n2 * fill A 2 1 @ 101\n");

  CHECK(send("orders A trader=1") == "order 3 sell 101 4\nok\n");
  CHECK(send("orders A trader=2") == "ok\n");
  CHECK(send("limit A 5 buy 101 4 trader=1") == "ok filled=0 resting=4\n");
  CHECK(notices.size() == 1 && notices[0].text == "* cancelled A 3 (self-trade)\n");
  CHECK(send("modify A 5 101 3 trader=1") == "ok filled=0 resting=3\n");
  CHECK(send("cancel A 5 trader=1") == "ok cancelled\n");
}

void parser_rejects_bad_commands() {
  for (const char* line :
       {"", "limit", "limit A", "limit A 1 buy 100", "limit A 1 buy 100 5 6", "limit A 1 up 100 5",
        "limit A 1 buy 100 -5", "limit A 1 buy 100 5x", "limit A 1 buy 1e3 5", "limit A/B 1 buy 1 1",
        "limit TOOLONGNAME 1 buy 1 1", "limit A 1 buy 1 1 color=red", "limit A 1 buy 1 1 self=",
        "limit A 1 buy 1 4294967296", "market A 1 buy", "stop A 1 buy 5", "cancel A", "cancel A 1 2",
        "modify A 1 5", "book", "book A B", "cancel A 1 self=resting", "orders A display=1", "LIMIT A 1 buy 1 1"}) {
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
  snapshots_restore_everything();
  traders_see_only_their_own();
  parser_rejects_bad_commands();
  fs::remove_all(kDir);
  std::cout << "journal tests passed\n";
}
