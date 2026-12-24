// Serves the exchange over TCP on localhost:
//   orderbook_server --port <n> --accounts <file> [--journal <file>]
//                    [--snapshot-every <commands>]
//
// Each line of the accounts file is "<name> <trader number> <token>", with
// "operator" at the end for someone who may also run auctions. A client
// sends "login <name> <token>" first and then acts only for that trader. It is
// told about fills and other events in numbered lines that start with "* ", and
// "events <number>" lists those after that number.
//
// One thread and one poll loop. Each round reads from every ready client, runs
// the commands, syncs the journal once, and only then sends the replies.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "orderbook/journal.hpp"

using namespace orderbook;

namespace {

constexpr std::size_t kMaxClients = 256;
constexpr std::size_t kMaxLine = 256;
constexpr std::size_t kMaxUnsent = 1 << 20;   // stop reading from a client that lags this far
constexpr std::size_t kMaxEvents = 1 << 23;  // and disconnect it at this point
constexpr std::size_t kMinToken = 16;
constexpr std::chrono::seconds kLoginTime{5};

volatile std::sig_atomic_t stopping = 0;

[[noreturn]] void fail(const char* what) {
  throw std::runtime_error(std::string(what) + ": " + std::strerror(errno));
}

template <class T>
bool parse_number(const std::string& text, T& value) {
  const char* end = text.data() + text.size();
  const auto [ptr, error] = std::from_chars(text.data(), end, value);
  return error == std::errc{} && ptr == end;
}

struct Account {
  TraderId trader;
  std::string token;
  bool is_operator = false;  // may run auctions
};

std::map<std::string, Account> read_accounts(const std::string& path) {
  struct stat info{};
  if (::stat(path.c_str(), &info) != 0) fail(path.c_str());
  if (info.st_mode & 077) throw std::runtime_error(path + " must be private: chmod 600");
  std::ifstream in(path);
  std::map<std::string, Account> accounts;
  std::set<TraderId> traders;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream words(line);
    std::string name, role;
    Account account{};
    const bool complete = static_cast<bool>(words >> name >> account.trader >> account.token);
    account.is_operator = static_cast<bool>(words >> role);
    std::string extra;
    if (!complete || words >> extra ||
        (account.is_operator && role != "operator") ||
        account.trader == 0 || account.token.size() < kMinToken ||
        !traders.insert(account.trader).second || !accounts.emplace(name, account).second) {
      throw std::runtime_error(path + ": each line needs a unique name, a unique trader number " +
                               "above 0, and a token of at least 16 characters");
    }
  }
  return accounts;
}

// Takes the same time wherever the first difference is.
bool same_token(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  unsigned char difference = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    difference = static_cast<unsigned char>(difference | (a[i] ^ b[i]));
  }
  return difference == 0;
}

struct Client {
  int fd;
  TraderId trader = 0;  // 0 until logged in
  bool is_operator = false;
  std::string in;
  std::string out;
  std::chrono::steady_clock::time_point connected{};
  bool closing = false;  // no more input; close once `out` is sent
  bool broken = false;
};

class Server {
 public:
  Server(std::uint16_t port, const std::string& accounts, const std::string& journal,
         std::uint64_t snapshot_every)
      : accounts_(read_accounts(accounts)) {
    if (!journal.empty()) {
      store_.emplace(journal, snapshot_every);
      std::cout << "replayed " << store_->replayed() << " commands\n";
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
      if (store_) store_->sync();
      for (Client& c : clients_) transmit(c);

      const auto now = std::chrono::steady_clock::now();
      std::erase_if(clients_, [&](const Client& c) {
        const bool never_logged_in = c.trader == 0 && now - c.connected > kLoginTime;
        const bool done = c.broken || (c.closing && c.out.empty()) || never_logged_in;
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
      clients_.push_back({.fd = fd, .trader = 0, .is_operator = false, .in = {}, .out = {}, .connected = std::chrono::steady_clock::now()});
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
    if (client.closing) return;
    if (client.trader == 0) {
      log_in(client, line);
      return;
    }
    // The server decides who a command is for, so a client may not say.
    std::string signed_line(line);
    if (!line.empty() && line.back() == '\r') signed_line.pop_back();
    const bool impersonates = line.find("trader=") != std::string_view::npos;
    const bool about_symbol =
        line.starts_with("book") || line.starts_with("auction") || line.starts_with("uncross");
    if (!about_symbol) signed_line += " trader=" + std::to_string(client.trader);
    const auto command = impersonates ? std::nullopt : parse_command(signed_line);
    if (command && command->runs_auction() && !client.is_operator) {
      client.out += "rejected: only an operator can run auctions\n";
      return;
    }
    if (!command) {
      client.out += "error: bad command\n";
      return;
    }
    if (store_ && command->changes_state()) store_->log(signed_line);
    events_.clear();
    client.out += (store_ ? store_->exchange() : unsaved_).execute(*command, events_);
    for (const Event& event : events_) {
      for (Client& other : clients_) {
        if (other.trader != event.trader || other.closing || other.broken) continue;
        other.out += event.text;
        if (other.out.size() > kMaxEvents) other.broken = true;
      }
    }
  }

  void log_in(Client& client, std::string_view line) {
    std::istringstream words{std::string(line)};
    std::string command, name, token, extra;
    words >> command >> name >> token;
    const auto account = accounts_.find(name);
    if (command == "login" && !(words >> extra) && account != accounts_.end() &&
        same_token(token, account->second.token)) {
      client.trader = account->second.trader;
      client.is_operator = account->second.is_operator;
      client.out += "ok logged in, last event " +
                    std::to_string((store_ ? store_->exchange() : unsaved_).last_event(client.trader)) +
                    '\n';
    } else {
      client.out += "error: login failed\n";
      client.closing = true;
    }
  }

  static void transmit(Client& client) {
    if (client.broken || client.out.empty()) return;
    const ssize_t n = ::send(client.fd, client.out.data(), client.out.size(), 0);
    if (n >= 0) client.out.erase(0, static_cast<std::size_t>(n));
    else client.broken = errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR;
  }

  std::map<std::string, Account> accounts_;
  std::optional<Store> store_;
  Exchange unsaved_;  // used when there is no store_
  std::vector<Client> clients_;
  std::vector<Event> events_;
  int listener_ = -1;
};

}  // namespace

int main(int argc, char** argv) try {
  std::optional<std::uint16_t> port;
  std::string accounts;
  std::string journal;
  std::uint64_t snapshot_every = 100'000;
  bool valid = argc % 2 == 1;
  for (int i = 1; valid && i < argc; i += 2) {
    const std::string name = argv[i];
    const std::string value = argv[i + 1];
    if (name == "--port") {
      valid = parse_number(value, port.emplace());
    } else if (name == "--snapshot-every") {
      valid = parse_number(value, snapshot_every) && snapshot_every > 0;
    } else if (name == "--accounts") {
      accounts = value;
    } else if (name == "--journal") {
      journal = value;
    } else {
      valid = false;
    }
  }
  if (!valid || !port || accounts.empty()) {
    std::cerr << "usage: orderbook_server --port <n> --accounts <file> [--journal <file>]\n"
                 "                        [--snapshot-every <commands>]\n"
                 "port 0 picks a free one\n";
    return 2;
  }
  std::signal(SIGPIPE, SIG_IGN);
  std::signal(SIGINT, [](int) { stopping = 1; });
  std::signal(SIGTERM, [](int) { stopping = 1; });
  Server(*port, accounts, journal, snapshot_every).run();
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
