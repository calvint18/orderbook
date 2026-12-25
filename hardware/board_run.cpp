// Sends a day to a board over a serial port, and compares every answer with a
// software model:
//   board_run <port> <day.itch> <symbol> [messages] [seed]
//
// The port is /dev/ttyUSB0 or the like for a real ULX3S, or the one that
// board_sim prints.
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <stdexcept>

#include "reference.hpp"

using namespace hardware;

namespace {

using Bytes = std::vector<unsigned char>;

unsigned char crc(const unsigned char* at, std::size_t size) {
  unsigned value = 0;
  for (; size > 0; --size, ++at) {
    value ^= *at;
    for (int i = 0; i < 8; ++i) value = (value & 0x80 ? value << 1 ^ 7 : value << 1) & 0xff;
  }
  return static_cast<unsigned char>(value);
}

template <class T>
void put(Bytes& out, T value, int bytes = sizeof(T)) {
  for (int i = bytes - 1; i >= 0; --i) out.push_back(static_cast<unsigned char>(value >> (8 * i)));
}

struct Answer {
  char kind;
  bool stopped, lost;
  Quote quote;
};
struct Sent {
  Order order;
  std::uint32_t shares, cycles;
};

class Board {
 public:
  explicit Board(const char* name) : fd_(open(name, O_RDWR | O_NOCTTY)) {
    termios settings{};
    if (fd_ < 0 || tcgetattr(fd_, &settings) != 0) throw std::runtime_error("cannot open the port");
    cfmakeraw(&settings);
    settings.c_cflag |= CLOCAL | CREAD;
#ifdef B1000000
    cfsetspeed(&settings, B1000000);
#else
    throw std::runtime_error("this system has no 1,000,000 baud");
#endif
    if (tcsetattr(fd_, TCSANOW, &settings) != 0) throw std::runtime_error("cannot set the port up");
    tcflush(fd_, TCIOFLUSH);
  }
  ~Board() { close(fd_); }

  // Sends a frame and waits until the board is done with it. `damage` flips a bit.
  Answer send(char kind, const Bytes& payload, std::vector<Sent>* orders = nullptr, bool damage = false) {
    Bytes frame{0xA5, static_cast<unsigned char>(kind)};
    put(frame, static_cast<std::uint16_t>(payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());
    frame.push_back(crc(frame.data() + 1, frame.size() - 1));
    if (damage) frame[4 + payload.size() / 2] ^= 0x10;
    send_raw(frame);
    for (;;) {
      unsigned char a[18];
      read_all(a, sizeof a);
      if (a[0] != 0x5A || crc(a + 1, 16) != a[17]) throw std::runtime_error("a damaged answer");
      using fast_itch::load;
      if (a[1] == 'O') {
        if (!orders) throw std::runtime_error("an order that nobody asked for");
        orders->push_back({{a[2] != 0, load<std::uint16_t>(a + 3)}, load<std::uint16_t>(a + 5), load<std::uint16_t>(a + 7)});
        continue;
      }
      return {static_cast<char>(a[1]), (a[2] & 1) != 0, (a[2] & 2) != 0,
              {load<std::uint16_t>(a + 3), load<std::uint16_t>(a + 5), load<std::uint32_t>(a + 7), load<std::uint32_t>(a + 11)}};
    }
  }
  void send_raw(const Bytes& bytes) {
    for (std::size_t at = 0; at < bytes.size();) {
      const ssize_t n = write(fd_, bytes.data() + at, bytes.size() - at);
      if (n <= 0) throw std::runtime_error("cannot write to the port");
      at += static_cast<std::size_t>(n);
    }
  }

 private:
  void read_all(unsigned char* to, std::size_t size) {
    while (size > 0) {
      pollfd wait{fd_, POLLIN, 0};
      if (poll(&wait, 1, 5'000) <= 0) throw std::runtime_error("the board does not answer");
      const ssize_t n = read(fd_, to, size);
      if (n <= 0) throw std::runtime_error("cannot read from the port");
      to += n;
      size -= static_cast<std::size_t>(n);
    }
  }
  int fd_;
};

void check(bool good, const char* what, std::uint64_t messages) {
  if (!good) throw std::runtime_error(std::string(what) + " after " + std::to_string(messages) + " messages");
}

Bytes settings(const Day& day) {
  // 249 bits, with the first setting highest. Seven zeros come before them.
  std::vector<bool> bits(7);
  const auto add = [&](std::uint64_t value, int size) {
    for (int i = size - 1; i >= 0; --i) bits.push_back(value >> i & 1);
  };
  add(day.locate, 16);
  add(day.base, 32);
  add(kThreshold, 9);
  add(kShares, 16);
  add(kMaxPosition, 32);
  add(kPause, 48);
  add(kFrom, 48);
  add(kTo, 48);
  Bytes out(32);
  for (std::size_t i = 0; i < bits.size(); ++i) out[i / 8] = static_cast<unsigned char>(out[i / 8] << 1 | bits[i]);
  return out;
}

void run(Board& board, const Day& day, std::size_t limit, unsigned seed) {
  std::mt19937 random(seed);
  Reference reference(day.base);
  check(board.send('C', settings(day)).kind == 'C', "the settings were refused", 0);
  std::uint64_t sequence = 1, quotes = 0, orders = 0, damaged = 0;
  std::vector<std::uint32_t> cycles;
  const std::size_t end = std::min(limit, day.size());
  for (std::size_t i = 0; i < end;) {
    // Half of the packets have one message, and give the times.
    std::deque<Message> batch;
    std::vector<Order> wanted;
    Quote quote;
    bool changed = false;
    std::size_t bytes = 20;
    for (std::size_t left = random() % 2 ? 1 : 1 + random() % 40; left > 0 && i < end; --left, ++i) {
      const Message m = day.message(i);
      if ((bytes += 2 + m.size()) > 1'400) break;
      batch.push_back(m);
      if (m.size() != fast_itch::itch_size(m[0]) || fast_itch::locate(m.data()) != day.locate) continue;
      quote = reference.message(m.data());
      changed = true;
      ++quotes;
      if (const auto order = reference.decide(quote, fast_itch::time(m.data()))) wanted.push_back(*order);
    }
    const Bytes payload = packet(batch, sequence);
    sequence += batch.size();
    if (random() % 500 == 0) {  // it must notice, and do nothing
      check(board.send('P', payload, nullptr, true).kind == '?', "a damaged frame was accepted", i);
      ++damaged;
    }
    std::vector<Sent> sent;
    const Answer a = board.send('P', payload, &sent);
    check(a.kind == 'P' && !a.stopped && !a.lost, "the board stopped", i);
    if (changed) {
      check(a.quote.bid_shares == quote.bid_shares && a.quote.ask_shares == quote.ask_shares &&
            (!quote.bid_shares || a.quote.bid == quote.bid) && (!quote.ask_shares || a.quote.ask == quote.ask),
            "the quote is wrong", i);
    }
    check(sent.size() == wanted.size(), "the number of orders is wrong", i);
    for (std::size_t k = 0; k < sent.size(); ++k) {
      check(sent[k].order == wanted[k] && sent[k].shares == kShares, "an order is wrong", i);
      ++orders;
      if (batch.size() == 1) cycles.push_back(sent[k].cycles);
      // Part of it trades, and the rest is cancelled.
      const std::uint32_t filled = random() % (kShares + 1);
      for (const bool fill : {true, false}) {
        const std::uint32_t shares = fill ? filled : kShares - filled;
        Bytes report{static_cast<unsigned char>((fill ? 2 : 0) | (wanted[k].sell ? 1 : 0))};
        put(report, static_cast<std::uint16_t>(shares));
        check(board.send('R', report).kind == 'R', "a report was refused", i);
        reference.open[wanted[k].sell] -= shares;
        if (fill) reference.position += wanted[k].sell ? -std::int64_t{shares} : std::int64_t{shares};
      }
    }
  }
  std::printf("the board agrees: %zu messages, %llu quotes, %llu orders; %llu damaged frames refused\n", end,
              static_cast<unsigned long long>(quotes), static_cast<unsigned long long>(orders),
              static_cast<unsigned long long>(damaged));
  if (!cycles.empty()) {
    std::sort(cycles.begin(), cycles.end());
    std::printf("cycles from the packet's last byte to the order: p50 %u, max %u (%zu orders)\n",
                cycles[cycles.size() / 2], cycles.back(), cycles.size());
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 4) {
    std::puts("usage: board_run <port> <day.itch> <symbol> [messages] [seed]");
    return 2;
  }
  try {
    const Day day = load_day(argv[2], argv[3]);
    const std::size_t limit = argc > 4 ? std::strtoull(argv[4], nullptr, 10) : SIZE_MAX;
    const unsigned seed = argc > 5 ? static_cast<unsigned>(std::atoi(argv[5])) : 1;
    Board board(argv[1]);
    // A short run first, so that the settings have something to clear.
    run(board, day, std::min<std::size_t>(limit, 2'000), seed + 1);
    run(board, day, limit, seed);
    check(board.send('S', {}).stopped, "it did not stop", limit);
    std::puts("stops when told to");
  } catch (const std::exception& e) {
    std::printf("FAILED: %s\n", e.what());
    return 1;
  }
}
