// Market data over a network that loses packets: everything must arrive, in order
// and once, and without one round trip for each loss.
#include "orderbook/mold.hpp"

#include <random>

#include "check.hpp"

using namespace orderbook;

namespace {

Bytes numbered(std::uint32_t n) {  // as long as an 'A' message of ITCH
  Bytes m(36);
  for (int i = 0; i < 4; ++i) m[static_cast<std::size_t>(i)] = static_cast<unsigned char>(n >> (8 * i));
  return m;
}
std::uint32_t number(std::span<const unsigned char> m) {
  return m[0] | m[1] << 8 | m[2] << 16 | static_cast<std::uint32_t>(m[3]) << 24;
}

struct Line {
  mold::Sender sender{"TEST"};
  mold::Receiver receiver;
  std::uint32_t added = 0, arrived = 0;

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
    const auto requests = receiver.requests(most);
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

void leaves_out_what_it_just_asked_for() {
  Line line;
  line.deliver(line.packet(1));
  const Bytes lost = line.packet(1);
  line.deliver(line.packet(1));
  CHECK(line.receiver.requests(64).size() == 1);
  const std::uint64_t asked = line.receiver.known();
  CHECK(asked == 4 && line.receiver.requests(64, asked).empty());
  line.packet(2);
  line.deliver(line.packet(1));
  const auto requests = line.receiver.requests(64, asked);  // only the new gap
  CHECK(requests.size() == 1 && fast_itch::load<std::uint64_t>(&requests[0][10]) == 4);
  CHECK(fast_itch::load<std::uint16_t>(&requests[0][18]) == 2);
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
        for (const Bytes& request : line.receiver.requests(1 + random() % 8)) under_way.push_back(line.sender.answer(request));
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
  leaves_out_what_it_just_asked_for();
  survives_a_bad_line();
  std::cout << "mold tests passed\n";
}
