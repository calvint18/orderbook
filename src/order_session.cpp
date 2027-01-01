#include "orderbook/order_session.hpp"

namespace orderbook {
namespace {

constexpr std::uint64_t kHeartbeat = 1'000'000'000, kTimeout = 15'000'000'000;
constexpr std::int64_t kTakeFee = 30, kMakeRebate = 20;  // 1/10000 dollar a share

// Sizes without the optional fields at the end.
std::size_t reply_size(char type) {
  switch (type) {
    case 'S': return 10;
    case 'A': return 62;
    case 'U': return 66;
    case 'C': return 18;
    case 'E': return 34;
    case 'J': return 29;
    case 'Q': return 13;
    default: return 0;
  }
}

}  // namespace

void OrderSession::packet(char type, std::span<const unsigned char> payload, std::uint64_t now) {
  soup::packet(output, type, payload);
  sent_ = now;
}

void OrderSession::connected(std::uint64_t now) {
  lost();
  failed_ = false;
  heard_ = now;
  Bytes login;
  soup::text(login, user_, 6);
  soup::text(login, password_, 10);
  soup::text(login, session_, 10);  // blank the first time: the current one
  soup::number(login, sequence_);
  packet('L', login, now);
  state_ = State::LoggingIn;
}

void OrderSession::lost() {
  state_ = State::Down;
  path_.pause();
  output.clear();
  reader_.clear();
}

void OrderSession::send(const OrderMessage& order, std::uint64_t now) {
  if (state_ != State::Ready) return;  // cannot happen while FastPath is paused
  packet('U', {order.bytes.data(), order.size}, now);
}

void OrderSession::cancel(std::uint32_t reference, std::uint64_t now) {
  OrderMessage m;
  m.cancel(reference);
  packet('U', {m.bytes.data(), m.size}, now);
}

void OrderSession::cancel_all(std::uint64_t now) {
  path_.pause();
  if (state_ != State::Ready) return;  // a login does the same
  for (const std::uint32_t reference : path_.open_references()) cancel(reference, now);
}

bool OrderSession::tick(std::uint64_t now) {
  if (state_ == State::Down) return true;
  if (failed_ || now > heard_ + kTimeout) return false;
  if (now >= sent_ + kHeartbeat) packet('R', {}, now);
  return true;
}

void OrderSession::receive(std::span<const unsigned char> bytes, std::uint64_t now) {
  heard_ = now;
  reader_.add(bytes);
  char type = 0;
  std::span<const unsigned char> payload;
  while (!failed_ && reader_.next(type, payload)) {
    if (type == 'A' && state_ == State::LoggingIn && payload.size() == soup::kAcceptedSize) {
      const std::string session = soup::trimmed(payload.first(10));
      std::uint64_t next = 0;
      if (!soup::read_number(payload.subspan(10), next) || next != sequence_ ||
          (!session_.empty() && session != session_)) {
        // A new day, or lost messages: a person has to look at this.
        path_.risk().stop();
        refused_ = failed_ = true;
        return;
      }
      session_ = session;
      state_ = State::CatchingUp;
      const unsigned char query = 'Q';
      packet('U', {&query, 1}, now);
    } else if (type == 'J') {
      refused_ = failed_ = true;
    } else if (type == 'Z') {
      ended_ = failed_ = true;
      path_.pause();  // old market data may still be on its way
    } else if (type == 'S' && state_ >= State::CatchingUp) {
      ++sequence_;
      reply(payload, now);
    } else if (type != 'H' && type != '+') {
      failed_ = true;
    }
  }
  if (reader_.broken()) failed_ = true;
}

void OrderSession::reply(std::span<const unsigned char> m, std::uint64_t now) {
  const std::size_t size = m.empty() ? 0 : reply_size(static_cast<char>(m[0]));
  if (size == 0 || m.size() < size) {
    // Something about our orders that we cannot read.
    path_.risk().stop();
    return;
  }
  const auto u32 = [&](std::size_t at) { return fast_itch::load<std::uint32_t>(&m[at]); };
  switch (m[0]) {
    case 'A':
      path_.accepted(u32(9), fast_itch::load<std::uint64_t>(&m[36]));
      break;
    case 'U':
      path_.closed(u32(9));
      path_.accepted(u32(13), fast_itch::load<std::uint64_t>(&m[40]));
      break;
    case 'E':
      path_.filled(u32(9), static_cast<Price>(fast_itch::load<std::uint64_t>(&m[17])), u32(13),
                   std::int64_t{u32(13)} * (m[25] == 'A' ? -kMakeRebate : kTakeFee));
      break;
    case 'C':
    case 'J':
      path_.closed(u32(9));
      break;
    case 'Q': {
      if (state_ != State::CatchingUp) break;
      const std::uint32_t next = u32(9);
      for (const std::uint32_t reference : path_.open_references()) {
        if (reference >= next) {
          path_.closed(reference);  // it never arrived
          continue;
        }
        cancel(reference, now);
      }
      state_ = State::Clearing;
      break;
    }
    default: break;
  }
  cleared();
}

void OrderSession::cleared() {
  if (state_ != State::Clearing || path_.open_orders() != 0) return;
  state_ = State::Ready;
  path_.resume();
}

}  // namespace orderbook
