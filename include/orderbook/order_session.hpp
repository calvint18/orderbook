#pragma once

#include <string>

#include "orderbook/fast_path.hpp"
#include "orderbook/soup.hpp"

namespace orderbook {

// Connects a FastPath to an exchange that speaks OUCH over SoupBinTCP. It does no
// input or output itself: the program around it moves the bytes and tells the time.
//
// The hard part is a connection that breaks. The exchange repeats everything that
// it had sent, but what this side had sent may or may not have arrived. So after
// each new login:
//   1. read all missed messages;
//   2. ask for the next unused order number: any order from there on never arrived;
//   3. cancel every order that is still open, and wait until they are gone;
//   4. only then trade again.
class OrderSession {
 public:
  enum class State { Down, LoggingIn, CatchingUp, Clearing, Ready };

  OrderSession(FastPath& path, std::string user, std::string password)
      : path_(path), user_(std::move(user)), password_(std::move(password)) {
    path_.pause();
  }

  void connected(std::uint64_t now);  // times are in ns, on any steady clock
  void lost();                        // the connection broke, or must be closed
  void receive(std::span<const unsigned char> bytes, std::uint64_t now);
  // Sends what FastPath::message() returned.
  void send(const OrderMessage& order, std::uint64_t now);
  // For the end of the program, or an emergency: takes every order away. It will
  // not trade again until the next login.
  void cancel_all(std::uint64_t now);
  // Heartbeats. Returns false if the connection should be closed.
  bool tick(std::uint64_t now);

  State state() const { return state_; }
  bool refused() const { return refused_; }  // wrong user, password or session: do not retry
  bool ended() const { return ended_; }      // the exchange says that the day is over
  std::uint64_t next_sequence() const { return sequence_; }
  Bytes output;  // to be sent; the program empties it

 private:
  void packet(char type, std::span<const unsigned char> payload, std::uint64_t now);
  void reply(std::span<const unsigned char> m, std::uint64_t now);
  void cancel(std::uint32_t reference, std::uint64_t now);
  void cleared();

  FastPath& path_;
  std::string user_, password_, session_;
  State state_ = State::Down;
  soup::Reader reader_;
  std::uint64_t sequence_ = 1;  // of the next 'S' packet
  std::uint64_t sent_ = 0, heard_ = 0;
  bool refused_ = false, failed_ = false, ended_ = false;
};

}  // namespace orderbook
