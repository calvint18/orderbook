#include "orderbook/exchange_sim.hpp"

namespace orderbook {
namespace {

constexpr Price kCent = 100;
constexpr char kSession[] = "PRACTICE";

void append_time(Bytes& out, std::uint64_t time) {
  for (int shift = 40; shift >= 0; shift -= 8) out.push_back(static_cast<unsigned char>(time >> shift));
}
char letter(Side side) { return side == Side::Buy ? 'B' : 'S'; }

}  // namespace

// --- Market data ---

Bytes ExchangeSim::feed(char type) const {
  Bytes m{static_cast<unsigned char>(type)};
  append_number(m, kLocate);
  append_number(m, std::uint16_t{0});
  append_time(m, time_);
  return m;
}

void ExchangeSim::open(std::uint64_t time) {
  time_ = time;
  Bytes m = feed('R');
  soup::text(m, symbol_, 8);
  soup::text(m, "QN", 2);
  append_number(m, std::uint32_t{100});
  soup::text(m, "NCZ PN 1N", 9);
  m.resize(39, ' ');
  publish(m);
}

void ExchangeSim::add(OrderId id, Side side, Price price, Quantity shares, OrderType type) {
  const Result result = book_.add(id, side, type, price, shares);
  const std::vector<Trade> trades(result.trades.begin(), result.trades.end());
  const Quantity left = result.resting;
  for (const Trade& t : trades) {
    Bytes m = feed('E');
    append_number(m, t.maker);
    append_number(m, t.quantity);
    append_number(m, ++matches_);
    publish(m);
    Resting& maker = resting_.at(t.maker);
    maker.left -= t.quantity;
    if (const auto mine = references_.find(t.maker); mine != references_.end()) {
      const std::int64_t sign = maker.side == Side::Buy ? 1 : -1;
      position_ += sign * t.quantity;
      cash_ += kMakeRebate * t.quantity - sign * t.price * t.quantity;
      traded_ += t.quantity;
      Bytes fill = reply('E', mine->second);
      append_number(fill, t.quantity);
      append_number(fill, static_cast<std::uint64_t>(t.price));
      fill.push_back('A');  // it added liquidity
      append_number(fill, matches_);
      append_number(fill, std::uint16_t{0});
      number_and_send(std::move(fill));
      if (maker.left == 0) {
        live_.erase(mine->second);
        references_.erase(mine);
      }
    }
    if (maker.left == 0) resting_.erase(t.maker);
  }
  if (left == 0) return;
  resting_[id] = {side, price, left};
  Bytes m = feed('A');
  append_number(m, id);
  m.push_back(static_cast<unsigned char>(letter(side)));
  append_number(m, left);
  soup::text(m, symbol_, 8);
  append_number(m, static_cast<std::uint32_t>(price));
  publish(m);
}

void ExchangeSim::remove(OrderId id) {
  if (book_.cancel(id) != Status::Accepted) return;
  resting_.erase(id);
  Bytes m = feed('D');
  append_number(m, id);
  publish(m);
}

void ExchangeSim::step(std::uint64_t time) {
  time_ = time;
  if (pick(20) == 0) center_ += static_cast<Price>(pick(3)) * kCent - kCent;
  const Side side = pick(2) ? Side::Buy : Side::Sell;
  const Price away = static_cast<Price>(pick(6)) * kCent;
  const auto shares = static_cast<Quantity>(pick(4) ? 1 + pick(300) : 100);
  const auto kind = pick(10);
  if (kind < 5) {
    const OrderId id = ++last_id_;
    others_.push_back(id);
    add(id, side, center_ + (side == Side::Buy ? -away : away + kCent), shares, OrderType::Limit);
  } else if (kind < 9 && !others_.empty()) {
    const std::size_t i = pick(others_.size());
    remove(others_[i]);
    others_[i] = others_.back();
    others_.pop_back();
  } else if (const auto best = side == Side::Buy ? book_.best_ask() : book_.best_bid()) {
    add(++last_id_, side, *best, shares, OrderType::IOC);
  }
}

std::int64_t ExchangeSim::ahead(Side side) const {
  for (const auto& [reference, id] : live_) {
    const Resting& mine = resting_.at(id);
    if (mine.side != side) continue;
    std::int64_t shares = 0;
    for (const auto& [other, order] : resting_) {
      if (other < id && order.side == side && order.price == mine.price) shares += order.left;
    }
    return shares;
  }
  return -1;
}

// --- Order entry ---

void ExchangeSim::connected() {
  disconnected();
  failed_ = false;
}

void ExchangeSim::disconnected() {
  logged_in_ = false;
  reader_.clear();
  output.clear();
}

void ExchangeSim::heartbeat() {
  if (logged_in_) soup::packet(output, 'H');
}

void ExchangeSim::receive(std::span<const unsigned char> bytes, std::uint64_t time) {
  time_ = time;
  reader_.add(bytes);
  char type = 0;
  std::span<const unsigned char> payload;
  while (!failed_ && reader_.next(type, payload)) {
    if (type == 'L' && !logged_in_) login(payload);
    else if (type == 'U' && logged_in_) order(payload);
    else if (type == 'O') failed_ = true;
    else if (type != 'R' && type != '+') failed_ = true;
  }
  if (reader_.broken()) failed_ = true;
}

void ExchangeSim::login(std::span<const unsigned char> payload) {
  std::uint64_t next = 0;
  const bool good = payload.size() == soup::kLoginSize && soup::read_number(payload.subspan(26), next);
  const std::string session = good ? soup::trimmed(payload.subspan(16, 10)) : "";
  char reason = 0;
  if (!good || soup::trimmed(payload.first(6)) != user_ || soup::trimmed(payload.subspan(6, 10)) != password_) {
    reason = 'A';  // not authorized
  } else if (!session.empty() && session != kSession) {
    reason = 'S';  // no such session
  }
  if (reason) {
    const auto byte = static_cast<unsigned char>(reason);
    soup::packet(output, 'J', {&byte, 1});
    failed_ = true;
    return;
  }
  if (next == 0 || next > log_.size() + 1) next = log_.size() + 1;
  Bytes accepted;
  soup::text(accepted, std::string(10 - (sizeof kSession - 1), ' ') + kSession, 10);
  soup::number(accepted, next);
  soup::packet(output, 'A', accepted);
  logged_in_ = true;
  for (std::size_t i = next - 1; i < log_.size(); ++i) soup::packet(output, 'S', log_[i]);
}

Bytes ExchangeSim::reply(char type, std::uint32_t reference) const {
  Bytes m{static_cast<unsigned char>(type)};
  append_number(m, time_);
  append_number(m, reference);
  return m;
}

void ExchangeSim::number_and_send(Bytes message) {
  log_.push_back(std::move(message));
  if (logged_in_) soup::packet(output, 'S', log_.back());
}

void ExchangeSim::rejected(std::uint32_t reference) {
  Bytes m = reply('J', reference);
  append_number(m, std::uint16_t{1});
  soup::text(m, "", 14);
  append_number(m, std::uint16_t{0});
  number_and_send(std::move(m));
}

void ExchangeSim::cancelled(std::uint32_t reference, Quantity shares) {
  Bytes m = reply('C', reference);
  append_number(m, shares);
  m.push_back('U');  // the user asked for it
  number_and_send(std::move(m));
}

void ExchangeSim::order(std::span<const unsigned char> m) {
  if (m.empty()) {
    failed_ = true;
    return;
  }
  ++counts_[m[0] & 127];
  const auto u32 = [&](std::size_t at) { return fast_itch::load<std::uint32_t>(&m[at]); };
  const auto price = [&](std::size_t at) { return static_cast<Price>(fast_itch::load<std::uint64_t>(&m[at])); };
  if (m[0] == 'O' && m.size() >= 47) {
    const std::uint32_t reference = u32(1);
    if (reference <= last_reference_) return;  // a repeat: ignored
    last_reference_ = reference;
    if (soup::trimmed(m.subspan(10, 8)) != symbol_) return rejected(reference);
    enter(reference, 0, m[5] == 'B' ? Side::Buy : Side::Sell, u32(6), price(18));
  } else if (m[0] == 'U' && m.size() >= 40) {
    const std::uint32_t old = u32(1), reference = u32(5);
    if (reference <= last_reference_) return;
    last_reference_ = reference;
    const auto found = live_.find(old);
    if (found == live_.end()) return rejected(reference);
    const OrderId id = found->second;
    const Resting gone = resting_.at(id);
    live_.erase(found);
    references_.erase(id);
    remove(id);
    const auto other = gone.side == Side::Buy ? book_.best_ask() : book_.best_bid();
    if (other && (gone.side == Side::Buy ? price(13) >= *other : price(13) <= *other)) {
      cancelled(old, gone.left);
      return rejected(reference);
    }
    enter(reference, old, gone.side, u32(9), price(13));
  } else if (m[0] == 'X' && m.size() >= 9) {
    const auto found = live_.find(u32(1));
    if (found == live_.end()) return;  // too late: ignored
    const std::uint32_t reference = found->first;
    const OrderId id = found->second;
    const Quantity left = resting_.at(id).left;
    live_.erase(found);
    references_.erase(id);
    remove(id);
    cancelled(reference, left);
  } else if (m[0] == 'Q') {
    number_and_send(reply('Q', last_reference_ + 1));
  } else {
    failed_ = true;
  }
}

void ExchangeSim::enter(std::uint32_t reference, std::uint32_t replaces, Side side, Quantity shares,
                        Price price) {
  const auto other = side == Side::Buy ? book_.best_ask() : book_.best_bid();
  if (shares == 0 || price <= 0 || price % kCent != 0 ||
      (other && (side == Side::Buy ? price >= *other : price <= *other))) {
    return rejected(reference);  // it would trade at once, and this practice client never wants that
  }
  const OrderId id = ++last_id_;
  Bytes m = reply(replaces ? 'U' : 'A', replaces ? replaces : reference);
  if (replaces) append_number(m, reference);
  m.push_back(static_cast<unsigned char>(letter(side)));
  append_number(m, shares);
  soup::text(m, symbol_, 8);
  append_number(m, static_cast<std::uint64_t>(price));
  soup::text(m, "0Y", 2);
  append_number(m, id);
  soup::text(m, "PNNL", 4);
  soup::text(m, "", 14);
  append_number(m, std::uint16_t{0});
  live_[reference] = id;
  references_[id] = reference;
  number_and_send(std::move(m));
  add(id, side, price, shares, OrderType::PostOnly);
}

}  // namespace orderbook
