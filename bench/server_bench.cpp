// Time from sending an order to a running orderbook_server to having its reply:
//   server_bench <port> <name> <token> [orders]
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

[[noreturn]] void fail(const char* what) {
  std::cerr << what << '\n';
  std::exit(1);
}

void send_all(int fd, const std::string& data) {
  for (std::size_t at = 0; at < data.size();) {
    const ssize_t n = ::send(fd, data.data() + at, data.size() - at, 0);
    if (n <= 0) fail("send failed");
    at += static_cast<std::size_t>(n);
  }
}

// Reads until `count` replies have arrived, which here are one line each.
void receive(int fd, int count) {
  char buffer[1 << 16];
  while (count > 0) {
    const ssize_t n = ::recv(fd, buffer, sizeof buffer, 0);
    if (n <= 0) fail("connection closed");
    count -= static_cast<int>(std::count(buffer, buffer + n, '\n'));
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 4 && argc != 5) fail("usage: server_bench <port> <name> <token> [orders]");
  const int orders = argc == 5 ? std::atoi(argv[4]) : 20'000;
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<std::uint16_t>(std::atoi(argv[1])));
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const int on = 1;
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
    fail("cannot connect");
  }
  send_all(fd, std::string("login ") + argv[2] + ' ' + argv[3] + '\n');
  receive(fd, 1);

  // An add and a cancel in turn, so that the book stays small.
  const auto command = [](int i) {
    const std::string id = std::to_string(1'000'000 + i / 2);
    return i % 2 == 0 ? "limit BENCH " + id + " buy 100 10\n" : "cancel BENCH " + id + '\n';
  };
  using Clock = std::chrono::steady_clock;
  std::vector<double> times;
  times.reserve(static_cast<std::size_t>(orders));
  for (int i = 0; i < orders; ++i) {
    const std::string line = command(i);
    const auto start = Clock::now();
    send_all(fd, line);
    receive(fd, 1);
    times.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
  }
  std::sort(times.begin(), times.end());
  const auto at = [&](double share) {
    return times[static_cast<std::size_t>(share * static_cast<double>(times.size() - 1))];
  };
  std::cout << "one at a time, microseconds: p50 " << at(0.5) << "  p99 " << at(0.99)
            << "  p99.9 " << at(0.999) << "  max " << times.back() << '\n';

  constexpr int kBatch = 100;
  const auto start = Clock::now();
  for (int i = 0; i < orders; i += kBatch) {
    std::string batch;
    for (int j = 0; j < kBatch; ++j) batch += command(i + j);
    send_all(fd, batch);
    receive(fd, kBatch);
  }
  const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
  std::cout << "in batches of " << kBatch << ": " << static_cast<long>(orders / seconds)
            << " orders per second\n";
  ::close(fd);
}
