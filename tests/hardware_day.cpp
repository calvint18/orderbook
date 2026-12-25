// Writes a made-up ITCH day that visits the corners of the hardware design:
//   hardware_day <output> [messages] [first second of the day]
// Prices go in and out of its window, orders crowd its small table, whole price
// levels empty, and other messages and another stock are mixed in.
#include <cstdlib>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<unsigned char>;

void put(Bytes& m, std::size_t at, std::uint64_t value, int bytes) {
  for (int i = bytes; i-- > 0; value >>= 8) m[at + static_cast<std::size_t>(i)] = static_cast<unsigned char>(value);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  std::ofstream out(argv[1], std::ios::binary);
  std::mt19937_64 random(5);
  const auto pick = [&](std::uint64_t n) { return random() % n; };
  const int messages = argc > 2 ? std::atoi(argv[2]) : 400'000;
  // Trading starts at 9:31.
  std::uint64_t time = (argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 570 * 60 + 55) * 1'000'000'000;
  const auto message = [&](char type, std::size_t size, unsigned locate) {
    Bytes m(size, ' ');
    m[0] = static_cast<unsigned char>(type);
    put(m, 1, locate, 2);
    put(m, 3, 0, 2);
    put(m, 5, time, 6);
    return m;
  };
  const auto write = [&](const Bytes& m) {
    out.put(static_cast<char>(m.size() >> 8)).put(static_cast<char>(m.size()));
    out.write(reinterpret_cast<const char*>(m.data()), static_cast<std::streamsize>(m.size()));
  };
  for (const unsigned locate : {1u, 2u}) {
    Bytes m = message('R', 39, locate);
    const std::string name = locate == 1 ? "TEST    " : "OTHER   ";
    std::copy(name.begin(), name.end(), m.begin() + 11);
    write(m);
  }
  Bytes trade = message('P', 44, 1);  // sets the window: $79.52 to $120.47
  put(trade, 32, 100'0000, 4);
  write(trade);

  struct Order { bool sell; std::uint32_t shares; unsigned locate; };
  std::map<std::uint64_t, Order> orders;
  std::uint64_t next = 0;
  std::uint32_t center = 10'000;
  const auto price = [&](bool sell) {
    const auto kind = pick(50);
    if (kind == 0) return static_cast<std::uint32_t>(100 * (1 + pick(40'000)));  // anywhere
    if (kind == 1) return static_cast<std::uint32_t>(100 * (7'952 + pick(2)));   // the edges
    if (kind == 2) return static_cast<std::uint32_t>(100 * (7'952 + 4'095 + pick(2)));
    const auto away = static_cast<std::uint32_t>(pick(pick(10) ? 4 : 300));
    return 100 * (sell ? center + 1 + away : center - away);
  };
  for (int i = 0; i < messages; ++i) {
    // Bursts, and pauses in between.
    time += pick(30) ? 100 + pick(300) : pick(5'000'000);
    if (pick(200) == 0) center = center + static_cast<std::uint32_t>(pick(5)) - 2;
    const bool full = orders.size() >= (i / 20'000 % 2 ? 130 : 12);
    const auto kind = pick(20);
    if (kind == 0) {
      const auto size = 12 + pick(39);
      write(message('I', size, 1));  // types and sizes that it must skip
      continue;
    }
    if (orders.empty() || (kind < 9 && !full)) {
      const bool sell = pick(2);
      const auto shares = static_cast<std::uint32_t>(1 + (pick(100) ? pick(500) : pick(999'999)));
      const unsigned locate = pick(5) ? 1 : 2;
      const bool plain = pick(2);
      Bytes m = message(plain ? 'A' : 'F', plain ? 36 : 40, locate);
      next += 1 + pick(40);
      put(m, 11, next, 8);
      m[19] = sell ? 'S' : 'B';
      put(m, 20, shares, 4);
      put(m, 32, price(sell), 4);
      orders[next] = {sell, shares, locate};
      write(m);
      continue;
    }
    auto found = orders.lower_bound(pick(next + 1));
    if (found == orders.end()) found = orders.begin();
    auto& [id, order] = *found;
    if (kind < 14) {
      Bytes m = message('D', 19, order.locate);
      put(m, 11, id, 8);
      write(m);
      orders.erase(found);
    } else if (kind < 17) {
      Bytes m = message('U', 35, order.locate);
      put(m, 11, id, 8);
      next += 1 + pick(40);
      put(m, 19, next, 8);
      const auto shares = static_cast<std::uint32_t>(1 + pick(500));
      put(m, 27, shares, 4);
      put(m, 31, price(order.sell), 4);
      orders[next] = {order.sell, shares, order.locate};
      orders.erase(found);
      write(m);
    } else {
      const char type = "ECX"[kind - 17];
      Bytes m = message(type, type == 'E' ? 31 : type == 'C' ? 36 : 23, order.locate);
      const auto shares = static_cast<std::uint32_t>(pick(3) ? 1 + pick(order.shares) : order.shares);
      put(m, 11, id, 8);
      put(m, 19, shares, 4);
      if ((order.shares -= shares) == 0) orders.erase(found);
      write(m);
    }
  }
  return out.flush() ? 0 : 1;
}
