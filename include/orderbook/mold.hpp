#pragma once

#include <algorithm>
#include <map>
#include <vector>

#include "orderbook/soup.hpp"

namespace orderbook {

// MoldUDP64, which carries Nasdaq's market data over UDP. Each packet holds a
// session name, the number of its first message, how many messages follow, and
// the messages. UDP can lose or swap packets. A receiver that misses some asks a
// second server for them, with a packet that has the same first 20 bytes.
namespace mold {

constexpr std::size_t kHeader = 20, kMaxPacket = 1'400;
constexpr std::uint16_t kEnd = 0xffff;  // in place of the number of messages: the day is over

inline Bytes header(std::string_view session, std::uint64_t sequence, std::uint16_t count) {
  Bytes out;
  soup::text(out, session, 10);
  append_number(out, sequence);
  append_number(out, count);
  return out;
}

class Sender {
 public:
  explicit Sender(std::string session) : session_(std::move(session)) {}

  void add(std::span<const unsigned char> message) { log_.emplace_back(message.begin(), message.end()); }

  // The next packet to send, or an empty one if everything was sent.
  Bytes next() {
    if (sent_ == log_.size()) return {};
    std::uint16_t count = 0;
    const Bytes packet = from(sent_, 0xfffe, count);
    sent_ += count;
    return packet;
  }
  // To be sent once a second when there is no news, so that receivers notice a
  // lost last packet.
  Bytes heartbeat() const { return header(session_, sent_ + 1, 0); }
  Bytes end() const { return header(session_, sent_ + 1, kEnd); }

  // Answers a request. As much as fits: the receiver asks again for the rest.
  Bytes answer(std::span<const unsigned char> request) const {
    if (request.size() != kHeader || soup::trimmed(request.first(10)) != session_) return {};
    const auto sequence = fast_itch::load<std::uint64_t>(&request[10]);
    const auto wanted = fast_itch::load<std::uint16_t>(&request[18]);
    if (sequence == 0 || sequence > sent_ || wanted == 0 || wanted == kEnd) return {};
    std::uint16_t count = 0;
    return from(sequence - 1, wanted, count);
  }

 private:
  Bytes from(std::size_t first, std::uint16_t wanted, std::uint16_t& count) const {
    Bytes body;
    for (std::size_t i = first; i < log_.size() && count < wanted; ++i, ++count) {
      if (count > 0 && kHeader + body.size() + 2 + log_[i].size() > kMaxPacket) break;
      append_number(body, static_cast<std::uint16_t>(log_[i].size()));
      body.insert(body.end(), log_[i].begin(), log_[i].end());
    }
    Bytes packet = header(session_, first + 1, count);
    packet.insert(packet.end(), body.begin(), body.end());
    return packet;
  }

  std::string session_;
  std::vector<Bytes> log_;
  std::size_t sent_ = 0;
};

class Receiver {
 public:
  // Calls handle(message, latest) for each message, in order and once. `latest` is
  // false while newer packets are already known: do not trade on such old news.
  template <class Handle>
  void receive(std::span<const unsigned char> packet, Handle&& handle) {
    if (packet.size() < kHeader) return;
    const std::string session = soup::trimmed(packet.first(10));
    if (session_.empty()) session_ = session;
    if (session != session_) return;
    const auto sequence = fast_itch::load<std::uint64_t>(&packet[10]);
    const auto count = fast_itch::load<std::uint16_t>(&packet[18]);
    if (count == kEnd) end_ = sequence;
    const std::uint64_t after = sequence + (count == kEnd ? 0 : count);
    known_ = std::max(known_, after);
    if (after <= next_) return;
    if (sequence > next_) {
      // Keep it until the missing ones arrive.
      if (count != 0 && count != kEnd && held_.size() < kMaxHeld) {
        held_.try_emplace(sequence, packet.begin(), packet.end());
      }
      return;
    }
    open(packet, sequence, count, handle);
    while (!held_.empty() && held_.begin()->first <= next_) {
      const auto held = held_.extract(held_.begin());
      open(held.mapped(), held.key(), fast_itch::load<std::uint16_t>(&held.mapped()[18]), handle);
    }
  }

  bool behind() const { return known_ > next_; }
  // Asks for the missing messages, oldest first: one request for each gap, and
  // more for a long one, as each answer is a single packet. Waiting for one answer
  // at a time is not enough: if packets get lost faster than answers come back,
  // the receiver never catches up. Each call goes on where the last one stopped,
  // and after kRepeat ns it starts again, as requests and answers get lost too.
  std::vector<Bytes> requests(std::size_t most, std::uint64_t now) {
    if (now >= repeat_at_) {
      asked_ = 0;
      repeat_at_ = now + kRepeat;
    }
    std::vector<Bytes> out;
    std::uint64_t from = std::max(next_, asked_);
    const auto ask = [&](std::uint64_t until) {
      for (; from < until && out.size() < most; from = std::min(from + kPerRequest, until)) {
        out.push_back(header(session_, from, static_cast<std::uint16_t>(std::min(until - from, kPerRequest))));
      }
    };
    for (const auto& [sequence, packet] : held_) {
      ask(sequence);
      if (out.size() == most) break;
      from = std::max(from, sequence + fast_itch::load<std::uint16_t>(&packet[18]));
    }
    ask(known_);
    asked_ = from;
    return out;
  }
  bool ended() const { return end_ != 0 && next_ >= end_; }
  std::uint64_t next() const { return next_; }

 private:
  static constexpr std::size_t kMaxHeld = 10'000;
  static constexpr std::uint64_t kRepeat = 20'000'000;
  static constexpr std::uint64_t kPerRequest = 30;  // about as many as fit in one packet

  template <class Handle>
  void open(std::span<const unsigned char> packet, std::uint64_t sequence, std::uint16_t count,
            Handle&& handle) {
    const bool newest = sequence + count >= known_;
    std::size_t at = kHeader;
    for (std::uint16_t i = 0; i < count; ++i, ++sequence) {
      if (packet.size() - at < 2) return;
      const std::size_t size = fast_itch::load<std::uint16_t>(&packet[at]);
      if (packet.size() - at - 2 < size) return;  // damaged: it will be asked for again
      if (sequence == next_) {
        ++next_;
        handle(packet.subspan(at + 2, size), newest);
      }
      at += 2 + size;
    }
  }

  std::string session_;
  std::uint64_t next_ = 1, known_ = 1, end_ = 0;
  std::uint64_t asked_ = 0, repeat_at_ = 0;  // everything before asked_ was asked for
  std::map<std::uint64_t, Bytes> held_;
};

}  // namespace mold
}  // namespace orderbook
