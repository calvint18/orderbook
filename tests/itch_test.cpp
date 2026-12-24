// Usage: itch_test [output file]   (with a file, also saves the generated feed)
#include <fstream>
#include <random>
#include <sstream>

#include "check.hpp"
#include "orderbook/itch.hpp"
#include "orderbook/itch_match.hpp"

using namespace orderbook;

namespace {

// Builds ITCH 5.0 messages field by field.
class Message {
 public:
  Message(char type, std::uint16_t locate) {
    text(std::string(1, type));
    number(locate, 2);
    number(0, 2);  // tracking number
    number(0, 6);  // timestamp
  }
  Message& number(std::uint64_t value, int size) {
    for (int i = size - 1; i >= 0; --i) bytes.push_back(static_cast<unsigned char>(value >> (8 * i)));
    return *this;
  }
  Message& text(const std::string& s) {
    bytes.insert(bytes.end(), s.begin(), s.end());
    return *this;
  }
  std::vector<unsigned char> bytes;
};

Message directory(std::uint16_t locate, const std::string& symbol) {
  std::string padded = symbol;
  padded.resize(8, ' ');
  return Message('R', locate).text(padded).text(std::string(20, ' '));
}
Message add(std::uint16_t locate, OrderId id, Side side, Quantity shares, Price price,
            bool attributed = false) {
  Message m('A', locate);
  if (attributed) m.bytes[0] = 'F';
  m.number(id, 8).text(side == Side::Buy ? "B" : "S").number(shares, 4).text("SYMBOL  ");
  m.number(static_cast<std::uint64_t>(price), 4);
  return attributed ? m.text("MPID") : m;
}
Message executed(std::uint16_t locate, OrderId id, Quantity shares) {
  return Message('E', locate).number(id, 8).number(shares, 4).number(0, 8);
}
Message cancel(std::uint16_t locate, OrderId id, Quantity shares) {
  return Message('X', locate).number(id, 8).number(shares, 4);
}
Message erase(std::uint16_t locate, OrderId id) { return Message('D', locate).number(id, 8); }
Message replace(std::uint16_t locate, OrderId old_id, OrderId id, Quantity shares, Price price) {
  return Message('U', locate).number(old_id, 8).number(id, 8).number(shares, 4).number(
      static_cast<std::uint64_t>(price), 4);
}

void each_message_type() {
  ItchReplay r;
  const auto send = [&](const Message& m) { r.message(m.bytes); };
  send(directory(7, "AAPL"));
  send(add(7, 1, Side::Buy, 100, 1'500'000));
  send(add(7, 2, Side::Sell, 50, 1'500'100, true));
  send(executed(7, 1, 30));
  send(cancel(7, 1, 20));
  const OrderBook& book = r.find("AAPL")->book;
  CHECK((book.find(1) == OrderInfo{Side::Buy, 1'500'000, 50}));
  send(Message('C', 7).number(2, 8).number(10, 4).number(0, 8).text("Y").number(1'500'050, 4));
  CHECK(book.find(2)->quantity == 40);
  send(replace(7, 2, 3, 60, 1'500'200));
  CHECK((!book.find(2) && book.find(3) == OrderInfo{Side::Sell, 1'500'200, 60}));
  send(executed(7, 1, 50));  // the rest of it
  send(erase(7, 3));
  CHECK(book.size() == 0);
  CHECK(r.stats().unknown_orders == 0 && r.stats().malformed == 0);
  CHECK(r.stats().book_events == 8);
}

void crossed_quotes_do_not_match() {  // normal in the feed before the open
  ItchReplay r;
  r.message(add(1, 1, Side::Buy, 5, 200).bytes);
  r.message(add(1, 2, Side::Sell, 5, 100).bytes);
  CHECK(r.stocks()[1].book.size() == 2);
}

Message at(Message m, int hour, int minute) {
  auto ns = static_cast<std::uint64_t>(hour * 60 + minute) * 60'000'000'000;
  for (std::size_t i = 10; i > 4; --i, ns >>= 8) m.bytes[i] = static_cast<unsigned char>(ns);
  return m;
}

void checks_executions_against_priority() {
  ItchReplay r;
  const auto send = [&](const Message& m) { r.message(m.bytes); };
  send(add(1, 1, Side::Buy, 5, 200));
  send(add(1, 2, Side::Buy, 5, 200));
  send(add(1, 3, Side::Buy, 5, 100));
  send(at(executed(1, 1, 1), 9, 0));   // before the open: not checked
  send(at(executed(1, 1, 1), 10, 0));  // first in line
  send(at(executed(1, 2, 1), 10, 0));  // best price, but behind order 1
  send(at(executed(1, 3, 1), 10, 0));  // worse price
  CHECK(r.stats().executions == 3 && r.stats().executions_at_best_price == 2);
  CHECK(r.stats().executions_in_priority == 1);

  send(add(2, 4, Side::Buy, 5, 100));
  send(add(2, 5, Side::Sell, 5, 101));
  send(add(1, 6, Side::Sell, 5, 200));  // crosses stock 1
  send(at(erase(1, 3), 15, 59));
  CHECK(r.stats().symbols_quoted_at_close == 2 && r.stats().symbols_crossed_at_close == 1);
}

Message state(std::uint16_t locate, char code) {
  return Message('H', locate).text("SYMBOL  ").text(std::string(1, code)).text("     ");
}

void engine_is_compared_with_the_feed() {
  ItchMatchCheck c;
  int minute = 0;
  const auto send = [&](const Message& m) { c.message(at(m, 10, minute).bytes); };
  const auto next = [&] { ++minute; };  // a new timestamp means a new incoming order
  send(state(1, 'T'));
  send(add(1, 1, Side::Sell, 5, 100));
  send(add(1, 2, Side::Sell, 5, 100));
  send(add(1, 3, Side::Sell, 5, 101));
  next();  // one order takes both prices
  send(executed(1, 1, 5));
  send(executed(1, 2, 5));
  send(executed(1, 3, 1));
  next();  // takes the rest, and what is left of it joins the book
  send(executed(1, 3, 4));
  send(add(1, 4, Side::Buy, 7, 101));
  next();  // the same, but displayed at a worse price
  send(executed(1, 4, 7));
  send(add(1, 5, Side::Sell, 2, 102));
  next();
  CHECK(c.stats().incoming == 3 && c.stats().matched == 3);
  CHECK(c.stats().several_prices == 1 && c.stats().with_remainder == 1 && c.stats().repriced == 1);

  // Fills that price-time priority does not allow must be noticed.
  send(add(1, 6, Side::Sell, 5, 102));
  next();
  send(executed(1, 6, 1));  // order 5 was first
  next();
  send(add(1, 7, Side::Buy, 1, 1));
  CHECK(c.stats().incoming == 4 && c.stats().matched == 3);
  send(add(1, 8, Side::Buy, 1, 102));  // should have traded
  CHECK(c.stats().resting_traded == 1);

  send(state(1, 'H'));
  send(add(1, 9, Side::Buy, 1, 103));  // crossing is normal in a halt
  CHECK(c.stats().halted == 1 && c.stats().resting_traded == 1);

  // Trading resumes, but the book stays crossed until the auction is reported.
  const auto before = c.stats().incoming;
  send(state(1, 'T'));
  next();
  send(add(1, 10, Side::Buy, 1, 103));
  for (OrderId id : {OrderId{9}, OrderId{10}}) send(executed(1, id, 1));
  CHECK(c.stats().halted == 2 && c.stats().halted_fills > 0);
  send(erase(1, 8));  // order 8 was the last buy that crossed
  next();
  send(add(1, 11, Side::Buy, 1, 50));
  CHECK(c.stats().resting_traded == 1 && c.stats().halted == 2);
  next();
  send(executed(1, 11, 1));
  next();
  send(add(1, 12, Side::Buy, 1, 50));
  CHECK(c.stats().incoming == before + 1 && c.stats().matched == 4);
}

void bad_input_is_counted() {
  ItchReplay r;
  Message cut = add(1, 1, Side::Buy, 5, 100);
  cut.bytes.pop_back();
  r.message(cut.bytes);
  r.message({});
  r.message(add(1, 1, Side::Buy, 0, 100).bytes);  // no shares
  CHECK(r.stats().malformed == 3);
  r.message(erase(1, 9).bytes);
  r.message(executed(1, 9, 1).bytes);
  r.message(replace(1, 9, 10, 1, 1).bytes);
  CHECK(r.stats().unknown_orders == 3);
  r.message(add(1, 1, Side::Buy, 5, 100).bytes);
  r.message(executed(1, 1, 6).bytes);  // more than is there
  CHECK(r.stats().malformed == 4 && r.stocks()[1].book.find(1)->quantity == 5);

  std::istringstream half(std::string("\0\x13" "D", 3));
  r.read(half);
  CHECK(r.stats().truncated);
}

// Runs the matching engine as the exchange, publishes what it does as ITCH,
// and checks that the replayed books equal the exchange's after every event.
void replay_matches_exchange(const char* output) {
  std::mt19937 rng(1);
  const auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
  std::string feed;
  ItchReplay replay;
  const auto publish = [&](const Message& m) {
    feed.push_back(static_cast<char>(m.bytes.size() >> 8));
    feed.push_back(static_cast<char>(m.bytes.size()));
    feed.append(m.bytes.begin(), m.bytes.end());
    replay.message(m.bytes);
  };

  OrderBook exchange[3];
  publish(directory(1, "ONE"));
  publish(directory(2, "TWO"));
  OrderId next = 1;
  for (int step = 0; step < 100'000; ++step) {
    const auto locate = static_cast<std::uint16_t>(pick(1, 2));
    OrderBook& book = exchange[locate];
    const OrderId recent = next > 300 ? next - static_cast<OrderId>(pick(1, 300)) : 1;
    const auto shares = static_cast<Quantity>(pick(1, 500));
    const Price price = 1'000'000 + 100 * pick(-20, 20);
    const auto old = book.find(recent);
    const int action = pick(0, 9);
    if (action < 6) {
      const Side side = pick(0, 1) ? Side::Buy : Side::Sell;
      const Result r = book.add(next, side, OrderType::Limit, price, shares);
      for (const Trade& t : r.trades) publish(executed(locate, t.maker, t.quantity));
      if (r.resting) publish(add(locate, next, side, r.resting, price, pick(0, 1)));
      ++next;
    } else if (old && action < 8) {
      book.cancel(recent);
      publish(erase(locate, recent));
    } else if (old && action == 8 && shares < old->quantity) {
      book.modify(recent, old->price, old->quantity - shares);
      publish(cancel(locate, recent, shares));
    } else if (old && action == 9) {
      book.cancel(recent);
      const Result r = book.add(next, old->side, OrderType::PostOnly, price, shares);
      publish(r.ok() ? replace(locate, recent, next, shares, price) : erase(locate, recent));
      ++next;
    }
    const OrderBook& rebuilt = replay.stocks()[locate].book;
    CHECK(rebuilt.depth(Side::Buy) == book.depth(Side::Buy));
    CHECK(rebuilt.depth(Side::Sell) == book.depth(Side::Sell));
  }
  CHECK(replay.stats().unknown_orders == 0 && replay.stats().malformed == 0);

  std::istringstream in(feed);
  ItchReplay from_stream;
  from_stream.read(in);
  CHECK(!from_stream.stats().truncated);
  CHECK(from_stream.stats().messages == replay.stats().messages);
  CHECK(from_stream.find("TWO")->book.depth(Side::Buy) == exchange[2].depth(Side::Buy));
  if (output) std::ofstream(output, std::ios::binary) << feed;
  std::cout << "replayed books matched the exchange over " << replay.stats().messages
            << " messages\n";
}

}  // namespace

int main(int argc, char** argv) {
  each_message_type();
  crossed_quotes_do_not_match();
  checks_executions_against_priority();
  engine_is_compared_with_the_feed();
  bad_input_is_counted();
  replay_matches_exchange(argc > 1 ? argv[1] : nullptr);
}
