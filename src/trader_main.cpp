// Trades on an exchange that speaks Nasdaq's formats:
//   trader <host> <port> <user> <fill_models.txt>
//
// Market data arrives on UDP port <port> + 1. Orders go to TCP port <port>, and
// requests for lost data to UDP port <port> + 2. The password is in the
// environment variable ORDER_PASSWORD. Ctrl-C cancels every order and leaves.
//
// This was only ever used with practice_exchange. A real exchange asks for a
// membership or a broker, a private line, and a test of the program before the
// first order.
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>

#include "orderbook/fast_path.hpp"
#include "orderbook/itch.hpp"
#include "orderbook/mold.hpp"
#include "orderbook/order_session.hpp"
#include "sockets.hpp"

using namespace orderbook;

namespace {

constexpr std::uint64_t kMs = 1'000'000;
constexpr std::size_t kMostRequests = 64;  // at a time
volatile std::sig_atomic_t stop_asked = 0;

int run(int argc, char** argv) {
  const char* password = std::getenv("ORDER_PASSWORD");
  if (argc < 5 || !password) {
    std::cerr << "usage: ORDER_PASSWORD=... trader <host> <port> <user> <fill_models.txt>\n";
    return 2;
  }
  std::ifstream model_file(argv[4]);
  if (!model_file) throw std::runtime_error("cannot open the models");
  const int port = std::atoi(argv[2]);
  const sockaddr_in orders_to = address(argv[1], port), requests_to = address(argv[1], port + 2);

  FastPath path({}, read_fill_models(model_file));
  OrderSession session(path, argv[3], password);
  mold::Receiver feed;
  // The answers to requests come back to the same socket.
  const Socket data = bound(SOCK_DGRAM, "0.0.0.0", port + 1);
  Socket line;
  bool connecting = false;
  std::uint64_t logins = 0, requests = 0, sent = 0;
  std::uint64_t next_try = 0, next_request = 0, asked_from = 0, stopping = 0;
  std::uint64_t good_until = 0;  // when the market data was last complete; 0 before the first packet
  std::signal(SIGINT, [](int) { stop_asked = 1; });
  std::signal(SIGTERM, [](int) { stop_asked = 1; });

  const auto handle = [&](std::span<const unsigned char> m, bool latest) {
    if (m.empty()) return;
    if (m[0] == 'R') {
      if (const auto event = decode_itch(m)) path.listen(event->locate, event->symbol);
    }
    if (m.size() != fast_itch::itch_size(m[0])) return;
    path.set_late(!latest);
    for (const OrderMessage& order : path.message(m.data())) {
      session.send(order, now_ns());
      ++sent;
    }
  };
  const auto hang_up = [&](std::uint64_t now) {
    line.close();
    session.lost();
    connecting = false;
    next_try = now + 100 * kMs;
  };

  const char* problem = nullptr;
  while (!(session.ended() && feed.ended())) {
    const std::uint64_t now = now_ns();
    if (session.refused()) {
      problem = "the exchange refused the login";
      break;
    }
    if (!line.open() && !session.ended() && now >= next_try) {
      line = Socket(socket(AF_INET, SOCK_STREAM, 0));
      line.no_delay();
      connect(line.fd(), reinterpret_cast<const sockaddr*>(&orders_to), sizeof orders_to);
      connecting = true;
    }
    const auto line_events = static_cast<short>(POLLIN | (connecting || !session.output.empty() ? POLLOUT : 0));
    pollfd polls[] = {{data.fd(), POLLIN, 0}, {line.fd(), line_events, 0}};
    poll(polls, 2, 10);

    if (line.open() && polls[1].revents) {
      if (connecting) {
        int error = 0;
        socklen_t size = sizeof error;
        getsockopt(line.fd(), SOL_SOCKET, SO_ERROR, &error, &size);
        if (error) {
          hang_up(now);
        } else {
          connecting = false;
          session.connected(now);
          ++logins;
        }
      } else if (polls[1].revents & (POLLIN | POLLHUP | POLLERR)) {
        if (!receive_some(line, [&](std::span<const unsigned char> b) { session.receive(b, now); })) hang_up(now);
      }
    }
    if (polls[0].revents) {
      receive_packets(data, [&](std::span<const unsigned char> b, const sockaddr_in&) { feed.receive(b, handle); });
      if (!feed.behind() || good_until == 0) good_until = now;
    }
    // After the end of the day the connection stays open until all market data is
    // here: the exchange takes its closing as a sign that nothing is missing.
    if (line.open() && !connecting && !session.ended() && (!send_some(line, session.output) || !session.tick(now))) {
      hang_up(now);
    }

    if (feed.behind() && now >= next_request) {
      for (const Bytes& request : feed.requests(kMostRequests)) {
        sendto(data.fd(), request.data(), request.size(), 0, reinterpret_cast<const sockaddr*>(&requests_to), sizeof requests_to);
        ++requests;
      }
      // Time for the answers to arrive, before it asks again for what is still missing.
      const bool progress = feed.next() != asked_from;
      asked_from = feed.next();
      next_request = now + (progress ? 1 : 20) * kMs;
    }
    // Silence is as bad as missing messages: there is a heartbeat every second.
    if (!stopping && (stop_asked || (good_until && now > good_until + 5000 * kMs))) {
      if (!stop_asked) problem = "lost the market data";
      stopping = now;
      session.cancel_all(now);
    }
    if (stopping && ((path.open_orders() == 0 && session.output.empty()) || now > stopping + 3000 * kMs)) break;
  }
  const RiskGate& risk = path.risk();
  std::cout << "traded " << path.traded() << " position " << risk.position(0) << " profit " << risk.profit()
            << " open " << path.open_orders() << '\n';
  std::cerr << "trader: sent " << sent << " orders, logged in " << logins << " times, asked for lost data " << requests
            << " times\n";
  if (path.open_orders()) std::cerr << "WARNING: orders may still be open at the exchange\n";
  if (problem) throw std::runtime_error(problem);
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
