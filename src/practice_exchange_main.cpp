// A practice exchange on this computer, for `trader`:
//   practice_exchange <symbol> <user> <port> <seconds> [lose] [cut] [seed]
//
// Orders come in over TCP on <port>. Market data goes out over UDP to <port> + 1,
// and requests for lost packets come in on <port> + 2. To make life hard it loses
// one in [lose] data packets and answers, and breaks the order connection every [cut]
// milliseconds or so. The password is in the environment variable
// ORDER_PASSWORD. It only listens on this computer: this is not a secure server.
#include <cstdlib>
#include <iostream>

#include "orderbook/exchange_sim.hpp"
#include "orderbook/mold.hpp"
#include "sockets.hpp"

using namespace orderbook;

namespace {

constexpr std::uint64_t kMs = 1'000'000, kMinute = 60'000 * kMs;
constexpr char kHost[] = "127.0.0.1";

int run(int argc, char** argv) {
  const char* password = std::getenv("ORDER_PASSWORD");
  if (argc < 5 || !password) {
    std::cerr << "usage: ORDER_PASSWORD=... practice_exchange <symbol> <user> <port> <seconds> [lose] [cut] [seed]\n";
    return 2;
  }
  const int port = std::atoi(argv[3]);
  const auto option = [&](int i) { return argc > i ? std::strtoull(argv[i], nullptr, 10) : 0; };
  const std::uint64_t seconds = option(4), lose = option(5), cut = option(6);
  std::mt19937_64 random(option(7) + 1);

  ExchangeSim exchange(argv[1], argv[2], password, static_cast<unsigned>(option(7)));
  mold::Sender feed("PRACTICE");
  exchange.publish = [&](std::span<const unsigned char> m) { feed.add(m); };
  const Socket listener = bound(SOCK_STREAM, kHost, port), requests = bound(SOCK_DGRAM, kHost, port + 2);
  const sockaddr_in to = address(kHost, port + 1);
  Socket client;
  std::uint64_t lost = 0, cuts = 0, answered = 0;
  const auto send_feed = [&](const Bytes& packet) {
    if (lose && random() % lose == 0) ++lost;
    else sendto(requests.fd(), packet.data(), packet.size(), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
  };
  const auto drop_client = [&] {
    client.close();
    exchange.disconnected();
  };

  const std::uint64_t start = now_ns();
  const std::uint64_t open = 571 * kMinute;  // 9:31, and from there in real time
  std::uint64_t next_step = start, next_heartbeat = start, next_cut = start + cut * kMs, closing = 0;
  std::uint64_t last_change = start;  // of the order connection: made, used or broken
  exchange.open(open);
  for (;;) {
    pollfd polls[] = {{listener.fd(), POLLIN, 0}, {requests.fd(), POLLIN, 0}, {client.fd(), POLLIN, 0}};
    poll(polls, 3, 1);
    const std::uint64_t now = now_ns();
    if (!closing && now >= start + seconds * 1000 * kMs) closing = now;
    // At the end it is 15:59, when the trader must take its orders away.
    const std::uint64_t time = closing ? 959 * kMinute + (now - closing) : open + (now - start);

    if (polls[0].revents) {
      Socket next(accept(listener.fd(), nullptr, nullptr));
      if (next.open()) {
        client = std::move(next);
        client.no_delay();
        exchange.connected();
        last_change = now;
      }
    } else if (client.open() && polls[2].revents) {
      last_change = now;
      if (!receive_some(client, [&](std::span<const unsigned char> b) { exchange.receive(b, time); })) drop_client();
    }
    receive_packets(requests, [&](std::span<const unsigned char> b, const sockaddr_in& from) {
      const Bytes answer = feed.answer(b);
      if (answer.empty()) return;
      if (lose && random() % lose == 0) return;  // answers can get lost as well
      ++answered;
      sendto(requests.fd(), answer.data(), answer.size(), 0, reinterpret_cast<const sockaddr*>(&from), sizeof from);
    });
    for (; next_step <= now; next_step += kMs / 5) exchange.step(time);
    if (now >= next_heartbeat) {
      exchange.heartbeat();
      send_feed(feed.heartbeat());
      next_heartbeat = now + 200 * kMs;
    }
    for (Bytes packet; !(packet = feed.next()).empty();) send_feed(packet);
    if (client.open() && (!send_some(client, exchange.output) || exchange.failed())) drop_client();
    if (cut && !closing && client.open() && now >= next_cut) {
      drop_client();
      last_change = now;
      ++cuts;
      next_cut = now + random() % (2 * cut) * kMs + kMs;
    }
    const std::uint64_t waited = closing ? now - closing : 0;
    // A trader that was cut off has to come back and find out what became of its orders.
    const bool settled = now > last_change + (client.open() ? 1000 : 2000) * kMs;
    if (waited > 500 * kMs && ((exchange.open_orders() == 0 && settled) || waited > 5000 * kMs)) break;
  }

  // The day is over. Keep answering requests until the trader has everything.
  soup::packet(exchange.output, 'Z');
  bool alive = client.open();
  for (const std::uint64_t end = now_ns(); now_ns() < end + 5000 * kMs && alive;) {
    alive = send_some(client, exchange.output) && receive_some(client, [](std::span<const unsigned char>) {});
    const Bytes last = feed.end();
    sendto(requests.fd(), last.data(), last.size(), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    receive_packets(requests, [&](std::span<const unsigned char> b, const sockaddr_in& from) {
      const Bytes answer = feed.answer(b);
      sendto(requests.fd(), answer.data(), answer.size(), 0, reinterpret_cast<const sockaddr*>(&from), sizeof from);
    });
    pollfd wait{requests.fd(), POLLIN, 0};
    poll(&wait, 1, 5);
  }
  const auto bid = exchange.book().best_bid(), ask = exchange.book().best_ask();
  const std::int64_t value = bid && ask ? exchange.position() * ((*bid + *ask) / 2) : 0;
  std::cout << "traded " << exchange.traded() << " position " << exchange.position() << " profit "
            << exchange.cash() + value << " open " << exchange.open_orders() << '\n';
  std::cerr << "exchange: lost " << lost << " data packets, answered " << answered << " requests, broke the connection "
            << cuts << " times\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
