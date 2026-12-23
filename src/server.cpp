// Serves the exchange over TCP on localhost:
//   orderbook_server --port <n> [--journal <file>]
//
// One thread and one poll loop. Each round reads from every ready client, runs
// the commands, syncs the journal once, and only then sends the replies.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstring>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "orderbook/exchange.hpp"
#include "orderbook/journal.hpp"

using namespace orderbook;

namespace {

constexpr std::size_t kMaxClients = 256;
constexpr std::size_t kMaxLine = 256;
constexpr std::size_t kMaxUnsent = 1 << 20;  // stop reading from a client that lags this far

volatile std::sig_atomic_t stopping = 0;

[[noreturn]] void fail(const char* what) {
  throw std::runtime_error(std::string(what) + ": " + std::strerror(errno));
}

struct Client {
  int fd;
  std::string in;
  std::string out;
  bool closing = false;  // no more input; close once `out` is sent
  bool broken = false;
};

class Server {
 public:
  Server(std::uint16_t port, const std::string& journal_path) {
    if (!journal_path.empty()) {
      journal_.emplace(journal_path, [&](std::string_view line) { exchange_.replay(line); });
      std::cout << "restored " << journal_->records() << " commands\n";
    }
    listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listener_ < 0) fail("socket");
    const int on = 1;
    ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) fail("bind");
    if (::listen(listener_, 64) != 0) fail("listen");
    ::fcntl(listener_, F_SETFL, O_NONBLOCK);
    socklen_t size = sizeof address;
    ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size);
    std::cout << "listening on 127.0.0.1:" << ntohs(address.sin_port) << std::endl;
  }

  void run() {
    std::vector<pollfd> polls;
    while (!stopping) {
      polls.clear();
      for (const Client& c : clients_) {
        short events = 0;
        if (!c.closing && c.out.size() < kMaxUnsent) events |= POLLIN;
        if (!c.out.empty()) events |= POLLOUT;
        polls.push_back({c.fd, events, 0});
      }
      if (clients_.size() < kMaxClients) polls.push_back({listener_, POLLIN, 0});
      // The timeout covers a signal that arrives just before poll().
      if (::poll(polls.data(), polls.size(), 500) < 0) {
        if (errno == EINTR) continue;
        fail("poll");
      }

      const std::size_t polled = clients_.size();
      for (std::size_t i = 0; i < polled; ++i) {
        if (polls[i].revents & POLLIN) receive(clients_[i]);
        else if (polls[i].revents & (POLLERR | POLLHUP | POLLNVAL)) clients_[i].broken = true;
      }
      if (polls.size() > polled && (polls[polled].revents & POLLIN)) accept_clients();
      if (journal_) journal_->sync();
      for (Client& c : clients_) transmit(c);

      std::erase_if(clients_, [](const Client& c) {
        const bool done = c.broken || (c.closing && c.out.empty());
        if (done) ::close(c.fd);
        return done;
      });
    }
  }

 private:
  void accept_clients() {
    while (clients_.size() < kMaxClients) {
      const int fd = ::accept(listener_, nullptr, nullptr);
      if (fd < 0) return;
      ::fcntl(fd, F_SETFL, O_NONBLOCK);
      const int on = 1;
      ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
      clients_.push_back({.fd = fd, .in = {}, .out = {}});
    }
  }

  void receive(Client& client) {
    std::array<char, 1 << 16> buffer;
    const ssize_t n = ::recv(client.fd, buffer.data(), buffer.size(), 0);
    if (n < 0) {
      client.broken = errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR;
      return;
    }
    if (n == 0) {  // the client may still be reading replies
      client.closing = true;
      return;
    }
    client.in.append(buffer.data(), static_cast<std::size_t>(n));

    std::size_t at = 0;
    for (auto end = client.in.find('\n'); end != std::string::npos; end = client.in.find('\n', at)) {
      if (end - at > kMaxLine) break;
      handle(client, std::string_view(client.in).substr(at, end - at));
      at = end + 1;
    }
    client.in.erase(0, at);
    if (client.in.size() > kMaxLine) {
      client.out += "error: line too long\n";
      client.in.clear();
      client.closing = true;
    }
  }

  void handle(Client& client, std::string_view line) {
    const auto command = parse_command(line);
    if (!command) {
      client.out += "error: bad command\n";
      return;
    }
    if (journal_ && command->changes_state()) journal_->append(line);
    client.out += exchange_.execute(*command);
  }

  static void transmit(Client& client) {
    if (client.broken || client.out.empty()) return;
    const ssize_t n = ::send(client.fd, client.out.data(), client.out.size(), 0);
    if (n >= 0) client.out.erase(0, static_cast<std::size_t>(n));
    else client.broken = errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR;
  }

  Exchange exchange_;
  std::optional<Journal> journal_;
  std::vector<Client> clients_;
  int listener_ = -1;
};

}  // namespace

int main(int argc, char** argv) try {
  std::optional<std::uint16_t> port;
  std::string journal;
  bool valid = argc % 2 == 1;
  for (int i = 1; valid && i < argc; i += 2) {
    const std::string name = argv[i];
    const std::string value = argv[i + 1];
    if (name == "--port") {
      std::uint16_t number{};
      const char* end = value.data() + value.size();
      const auto [ptr, error] = std::from_chars(value.data(), end, number);
      valid = error == std::errc{} && ptr == end;
      port = number;
    } else if (name == "--journal") {
      journal = value;
    } else {
      valid = false;
    }
  }
  if (!valid || !port) {
    std::cerr << "usage: orderbook_server --port <n> [--journal <file>]   (port 0 picks one)\n";
    return 2;
  }
  std::signal(SIGPIPE, SIG_IGN);
  std::signal(SIGINT, [](int) { stopping = 1; });
  std::signal(SIGTERM, [](int) { stopping = 1; });
  Server(*port, journal).run();
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
