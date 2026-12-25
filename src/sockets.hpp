#pragma once

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>

#include "orderbook/soup.hpp"

namespace orderbook {

// A socket that never blocks and closes itself.
class Socket {
 public:
  Socket() = default;
  explicit Socket(int fd) : fd_(fd) {
    if (fd_ >= 0) fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
  }
  Socket(Socket&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  Socket& operator=(Socket&& other) noexcept {
    std::swap(fd_, other.fd_);
    return *this;
  }
  ~Socket() {
    if (fd_ >= 0) ::close(fd_);
  }
  void close() { *this = Socket(); }
  int fd() const { return fd_; }
  bool open() const { return fd_ >= 0; }

  void no_delay() const {
    const int on = 1;
    setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
  }

 private:
  int fd_ = -1;
};

inline sockaddr_in address(const std::string& host, int port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(static_cast<std::uint16_t>(port));
  if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) throw std::runtime_error("not an IPv4 address: " + host);
  return a;
}

// Bound to a port of this computer. `type` is SOCK_STREAM or SOCK_DGRAM.
inline Socket bound(int type, const std::string& host, int port) {
  Socket s(socket(AF_INET, type, 0));
  const int on = 1, size = 4 << 20;
  if (type == SOCK_STREAM) setsockopt(s.fd(), SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
  else setsockopt(s.fd(), SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
  const sockaddr_in a = address(host, port);
  if (bind(s.fd(), reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 ||
      (type == SOCK_STREAM && listen(s.fd(), 1) != 0)) {
    throw std::runtime_error("cannot use port " + std::to_string(port));
  }
  return s;
}

// Sends what it can and removes that. Returns false if the connection is broken.
inline bool send_some(const Socket& s, Bytes& data) {
  while (!data.empty()) {
    const ssize_t n = send(s.fd(), data.data(), data.size(), MSG_NOSIGNAL);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    data.erase(data.begin(), data.begin() + n);
  }
  return true;
}

// Calls handle(bytes) with what has arrived. Returns false if the connection is broken.
template <class Handle>
bool receive_some(const Socket& s, Handle&& handle) {
  unsigned char buffer[1 << 16];
  const ssize_t n = recv(s.fd(), buffer, sizeof buffer, 0);
  if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
  if (n == 0) return false;
  handle(std::span<const unsigned char>(buffer, static_cast<std::size_t>(n)));
  return true;
}

// The same for every waiting UDP packet: handle(bytes, from).
template <class Handle>
void receive_packets(const Socket& s, Handle&& handle) {
  unsigned char buffer[1 << 16];
  sockaddr_in from{};
  for (;;) {
    socklen_t size = sizeof from;
    const ssize_t n = recvfrom(s.fd(), buffer, sizeof buffer, 0, reinterpret_cast<sockaddr*>(&from), &size);
    if (n < 0) return;
    handle(std::span<const unsigned char>(buffer, static_cast<std::size_t>(n)), from);
  }
}

inline std::uint64_t now_ns() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count());
}

}  // namespace orderbook
