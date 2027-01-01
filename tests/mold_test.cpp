// Market data over a network that loses packets: everything must arrive, in order
// and once, and without one round trip for each loss.
#include "orderbook/mold.hpp"

#include <random>

#include "check.hpp"

using namespace orderbook;

namespace {

constexpr std::uint64_t kSecond = 1'000'000'000;

Bytes numbered(std::uint32_t n) {  // as long as an 'A' message of ITCH
  Bytes m(36);
  for (int i = 0; i < 4; ++i) m[static_cast<std::size_t>(i)] = static_cast<unsigned char>(n >> (8 * i));
  return m;
}
std::uint32_t number(std::span<const unsigned char> m) {
  return std::uint32_t{m[0]} | std::uint32_t{m[1]} << 8 | std::uint32_t{m[2]} << 16 | std::uint32_t{m[3]} << 24;
}

struct Line {
  mold::Sender sender{"TEST"};
  mold::Receiver receiver;
  std::uint32_t added = 0, arrived = 0;
  std::uint64_t now = 0;

  // The next packet, with this many messages.
  Bytes packet(int messages) {
    for (int i = 0; i < messages; ++i) sender.add(numbered(added++));
    return sender.next();
  }
  void deliver(const Bytes& packet) {
    receiver.receive(packet, [&](std::span<const unsigned char> m, bool) {
      CHECK(number(m) == arrived);
      ++arrived;
    });
  }
  // One round trip: every request is answered. Returns how many there were.
  std::size_t ask(std::size_t most = 64) {
    const auto requests = receiver.requests(most, now += kSecond);  // long after the last one
    CHECK(requests.size() <= most);
    for (const Bytes& request : requests) deliver(sender.answer(request));
    return requests.size();
  }
};

void repairs_every_gap_in_one_round_trip() {
  Line line;
  for (int i = 0; i < 40; ++i) {
    const Bytes packet = line.packet(1 + i % 3);
    if (i % 4 != 1) line.deliver(packet);  // loses 10 of them
  }
  CHECK(line.receiver.behind());
  CHECK(line.ask() == 10);
  CHECK(!line.receiver.behind() && line.arrived == line.added);
  CHECK(line.ask() == 0);
}

// As after starting late: an answer is one packet, so a long gap needs several.
void repairs_a_long_gap_in_one_round_trip() {
  Line line;
  for (int i = 0; i < 100; ++i) line.packet(10);
  line.deliver(line.packet(1));
  CHECK(line.arrived == 0);
  line.ask();
  CHECK(!line.receiver.behind() && line.arrived == 1001);
}

void notices_a_lost_last_packet() {
  Line line;
  line.deliver(line.packet(2));
  line.packet(3);
  CHECK(!line.receiver.behind());
  line.deliver(line.sender.heartbeat());
  CHECK(line.receiver.behind() && line.ask() == 1 && line.arrived == 5);
}

void asks_for_the_oldest_first() {
  Line line;
  for (int i = 0; i < 20; ++i) {
    const Bytes packet = line.packet(1);
    if (i % 2) line.deliver(packet);  // loses 0, 2, 4...
  }
  CHECK(line.ask(3) == 3 && line.arrived == 6);
  CHECK(line.ask(0) == 0);
}

std::uint64_t first(const Bytes& request) { return fast_itch::load<std::uint64_t>(&request[10]); }
std::uint16_t count(const Bytes& request) { return fast_itch::load<std::uint16_t>(&request[18]); }

// Once for each gap, as long as the answer may still be on its way.
void asks_again_only_after_a_while() {
  Line line;
  line.deliver(line.packet(1));
  line.packet(1);  // lost: number 2
  line.deliver(line.packet(1));
  auto requests = line.receiver.requests(64, kSecond);
  CHECK(requests.size() == 1 && first(requests[0]) == 2 && count(requests[0]) == 1);
  CHECK(line.receiver.requests(64, kSecond + 1).empty());
  line.packet(2);  // lost: numbers 4 and 5
  line.deliver(line.packet(1));
  requests = line.receiver.requests(64, kSecond + 2);  // only the new gap
  CHECK(requests.size() == 1 && first(requests[0]) == 4 && count(requests[0]) == 2);
  CHECK(line.receiver.requests(64, kSecond + 19'999'999).empty());
  CHECK(line.receiver.requests(64, kSecond + 20'000'000).size() == 2);
  line.deliver(line.sender.answer(mold::header("TEST", 2, 1)));
  CHECK(line.receiver.requests(64, kSecond + 20'000'001).empty());
  line.deliver(line.sender.answer(requests[0]));  // now it has everything up to 6
  line.deliver(line.packet(5));
  line.packet(1);  // lost: number 12, when all before it have arrived
  line.deliver(line.packet(1));
  requests = line.receiver.requests(64, kSecond + 20'000'002);
  CHECK(requests.size() == 1 && first(requests[0]) == 12);
}

// With more to ask for than fits in one go, it continues where it stopped.
void skips_nothing_when_there_is_too_much() {
  for (const int messages : {1, 100}) {  // many short gaps, and a few long ones
    Line line;
    for (int i = 0; i < 20; ++i) {
      const int size = i % 2 ? 1 : messages;
      const Bytes packet = line.packet(size);
      while (!line.sender.next().empty()) {}
      if (i % 2) line.deliver(packet);
    }
    std::uint64_t now = kSecond;
    for (int rounds = 0; line.receiver.behind(); ++rounds) {
      CHECK(rounds < 20);
      const auto requests = line.receiver.requests(3, now++);
      CHECK(!requests.empty() && requests.size() <= 3);
      for (const Bytes& request : requests) line.deliver(line.sender.answer(request));
    }
    CHECK(line.arrived == line.added);
  }
}

// Two answers can cover the same messages.
void copes_with_overlapping_packets() {
  Line line;
  for (int i = 0; i < 12; ++i) line.packet(1);
  const auto some = [&](std::uint64_t from, std::uint16_t n) { return line.sender.answer(mold::header("TEST", from, n)); };
  line.deliver(some(3, 6));  // 3 to 8
  line.deliver(some(4, 1));
  line.deliver(some(11, 2));
  const auto requests = line.receiver.requests(64, kSecond);
  CHECK(requests.size() == 2);
  CHECK(first(requests[0]) == 1 && count(requests[0]) == 2);
  CHECK(first(requests[1]) == 9 && count(requests[1]) == 2);
}

// Packets and answers get lost, swapped and repeated.
void survives_a_bad_line() {
  for (unsigned seed = 0; seed < 200; ++seed) {
    std::mt19937 random(seed);
    Line line;
    std::vector<Bytes> under_way;
    const auto shake = [&] {
      std::shuffle(under_way.begin(), under_way.end(), random);
      for (const Bytes& packet : under_way) {
        if (random() % 4 == 0) continue;
        line.deliver(packet);
        if (random() % 4 == 0) line.deliver(packet);
      }
      under_way.clear();
    };
    for (int i = 0; i < 100; ++i) {
      under_way.push_back(line.packet(1 + static_cast<int>(random() % 30)));
      if (random() % 5 == 0) {
        for (const Bytes& request : line.receiver.requests(1 + random() % 8, line.now += random() % 30'000'000)) under_way.push_back(line.sender.answer(request));
        shake();
      }
    }
    shake();
    line.deliver(line.sender.end());
    int rounds = 0;
    while (!line.receiver.ended()) {
      CHECK(++rounds < 100);
      line.ask();
    }
    CHECK(line.arrived == line.added);
  }
}

}  // namespace

int main() {
  repairs_every_gap_in_one_round_trip();
  repairs_a_long_gap_in_one_round_trip();
  notices_a_lost_last_packet();
  asks_for_the_oldest_first();
  asks_again_only_after_a_while();
  skips_nothing_when_there_is_too_much();
  copes_with_overlapping_packets();
  survives_a_bad_line();
  std::cout << "mold tests passed\n";
}
