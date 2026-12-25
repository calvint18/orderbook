#pragma once

#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "orderbook/order_book.hpp"
#include "orderbook/soup.hpp"

namespace orderbook {

// A practice exchange for one stock and one client: the matching engine, other
// traders who place random orders, a market data feed in ITCH, and order entry in
// OUCH over SoupBinTCP. It does no input or output itself.
//
// The message layouts were written from memory of Nasdaq's documents. They were
// never checked against the real exchange.
class ExchangeSim {
 public:
  static constexpr std::uint16_t kLocate = 7;
  static constexpr std::int64_t kTakeFee = 30, kMakeRebate = 20;  // 1/10000 dollar a share

  ExchangeSim(std::string symbol, std::string user, std::string password, unsigned seed)
      : symbol_(std::move(symbol)), user_(std::move(user)), password_(std::move(password)), random_(seed) {}

  std::function<void(std::span<const unsigned char>)> publish;  // gets each ITCH message
  Bytes output;  // for the client; the program sends and empties it

  void open(std::uint64_t time);  // ns after midnight; publishes the stock's name
  void step(std::uint64_t time);  // another trader does something

  void connected();  // the client's connection was made ...
  void disconnected();  // ... or lost. Its orders stay on the book.
  void receive(std::span<const unsigned char> bytes, std::uint64_t time);
  void heartbeat();  // call once a second
  bool failed() const { return failed_; }  // the connection should be closed

  // The client's account, as the exchange sees it. Money includes fees.
  std::int64_t position() const { return position_; }
  std::int64_t cash() const { return cash_; }
  std::int64_t traded() const { return traded_; }
  std::size_t open_orders() const { return live_.size(); }
  // Shares ahead of the client's order on this side, or -1 if it has none.
  std::int64_t ahead(Side side) const;
  const OrderBook& book() const { return book_; }
  int count(char type) const { return counts_[static_cast<unsigned char>(type) & 127]; }  // of client messages

 private:
  struct Resting {
    Side side;
    Price price;
    Quantity left;
  };
  std::uint64_t pick(std::uint64_t n) { return random_() % n; }
  Bytes feed(char type) const;
  void add(OrderId id, Side side, Price price, Quantity shares, OrderType type);
  void remove(OrderId id);
  void login(std::span<const unsigned char> payload);
  void order(std::span<const unsigned char> m);
  void enter(std::uint32_t reference, std::uint32_t replaces, Side side, Quantity shares, Price price);
  void cancelled(std::uint32_t reference, Quantity shares);
  void rejected(std::uint32_t reference);
  Bytes reply(char type, std::uint32_t reference) const;
  void number_and_send(Bytes message);

  std::string symbol_, user_, password_;
  std::mt19937_64 random_;
  std::uint64_t time_ = 0;
  OrderBook book_;
  std::map<OrderId, Resting> resting_;            // everything on the book
  std::map<std::uint32_t, OrderId> live_;         // the client's orders, by reference
  std::map<OrderId, std::uint32_t> references_;   // ... and back
  std::vector<OrderId> others_;
  OrderId last_id_ = 0;
  Price center_ = 100 * 10'000;

  soup::Reader reader_;
  std::vector<Bytes> log_;  // every numbered message, for clients that missed some
  bool logged_in_ = false, failed_ = false;
  std::uint32_t last_reference_ = 0;
  std::int64_t position_ = 0, cash_ = 0, traded_ = 0;
  std::uint64_t matches_ = 0;
  int counts_[128] = {};
};

}  // namespace orderbook
