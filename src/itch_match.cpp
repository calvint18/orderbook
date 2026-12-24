#include "orderbook/itch_match.hpp"

#include <algorithm>
#include <limits>
#include <sstream>

namespace orderbook {
namespace {

// Id for an incoming order that never rested, whose real number is not shown.
constexpr OrderId kUnnamed = std::numeric_limits<OrderId>::max();

NewOrder make_order(OrderId id, Side side, OrderType type, Price price, Quantity quantity) {
  NewOrder order;
  order.id = id;
  order.side = side;
  order.type = type;
  order.price = price;
  order.quantity = quantity;
  return order;
}

bool crossed(const OrderBook& book) {
  const auto bid = book.best_bid();
  const auto ask = book.best_ask();
  return bid && ask && *bid >= *ask;
}

}  // namespace

void ItchMatchCheck::message(std::span<const unsigned char> bytes) {
  const auto decoded = decode_itch(bytes);
  if (!decoded || decoded->type == 0) {
    replay_.message(bytes);
    return;
  }
  const ItchEvent& event = *decoded;
  if (event.locate >= stocks_.size()) stocks_.resize(event.locate + std::size_t{1});
  if (!compared_ && !event.regular_hours() && event.time > 12 * 3'600'000'000'000u) compare_books();
  Stock& stock = stocks_[event.locate];
  const bool adds = event.type == 'A' || event.type == 'F';

  // Look up the resting order before replay_ changes it.
  std::optional<OrderInfo> resting;
  if (!adds && event.type != 'R' && event.type != 'H' && event.locate < replay_.stocks().size()) {
    resting = replay_.stocks()[event.locate].book.find(event.id);
  }

  if (stock.reopening) stock.reopening = crossed(replay_.stocks()[event.locate].book);

  if (!stock.fills.empty()) {
    const bool same_order = event.time == stock.time;
    if (same_order && event.type == 'E' && resting && resting->side == stock.maker_side) {
      stock.fills.push_back({event.id, resting->price, event.shares});
      replay_.apply(event);
      return;
    }
    if (same_order && adds && event.side == opposite(stock.maker_side)) {
      const Price worst = stock.fills.back().price;
      const bool repriced = event.side == Side::Buy ? event.price < worst : event.price > worst;
      if (!repriced) {
        replay_.apply(event);
        finish(stock, event.locate, &event);
        return;
      }
      ++stats_.repriced;
    }
    finish(stock, event.locate, nullptr);
  }

  replay_.apply(event);
  switch (event.type) {
    case 'H':
      stock.trading = event.state == 'T';
      stock.reopening = event.locate < replay_.stocks().size() &&
                        crossed(replay_.stocks()[event.locate].book);
      break;
    case 'A':
    case 'F':
      rest(stock, event, event.id, event.side);
      break;
    case 'E':
      if (event.regular_hours() && stock.checked() && resting) {
        stock.time = event.time;
        stock.maker_side = resting->side;
        stock.fills.push_back({event.id, resting->price, event.shares});
        break;
      }
      stats_.halted_fills += event.regular_hours();
      [[fallthrough]];
    case 'C':
    case 'X':
      if (event.type == 'C' && event.regular_hours()) ++stats_.unchecked_fills;
      if (!resting) break;
      reduce_order(stock.engine, event.id, event.shares);
      if (event.shares >= resting->quantity) {
        record(Input::Kind::Cancel, event.locate, event.id);
      } else {
        record(Input::Kind::Modify, event.locate, event.id, resting->side, resting->price,
               resting->quantity - event.shares);
      }
      break;
    case 'D':
      stock.engine.cancel(event.id);
      record(Input::Kind::Cancel, event.locate, event.id);
      break;
    case 'U':
      if (!resting) break;
      stock.engine.cancel(event.id);
      record(Input::Kind::Cancel, event.locate, event.id);
      rest(stock, event, event.new_id, resting->side);
      break;
  }
}

// An order that Nasdaq showed joining the book, so it must not trade.
void ItchMatchCheck::rest(Stock& stock, const ItchEvent& event, OrderId id, Side side) {
  const NewOrder order = make_order(id, side, OrderType::Limit, event.price, event.shares);
  const bool late = id < stock.highest;
  stock.highest = std::max(stock.highest, id);
  if (!event.regular_hours() || !stock.checked() || late) {
    stats_.halted += event.regular_hours() && !stock.checked();
    stats_.late += event.regular_hours() && stock.checked();
    stock.engine.restore(order);
    record(Input::Kind::Rest, event.locate, id, side, event.price, event.shares);
    return;
  }
  ++stats_.resting;
  record(Input::Kind::Limit, event.locate, id, side, event.price, event.shares);
  if (stock.engine.add(order).filled > 0) {
    ++stats_.resting_traded;
    if (on_mismatch) {
      on_mismatch(replay_.stocks()[event.locate].symbol + ": order " + std::to_string(id) +
                  " should have rested");
    }
    resync(stock, event.locate);
  }
}

// Sends the rebuilt incoming order to the engine and compares the fills.
void ItchMatchCheck::finish(Stock& stock, std::uint16_t locate, const ItchEvent* remainder) {
  const std::vector<Fill>& expected = stock.fills;
  std::uint64_t total = remainder ? remainder->shares : 0;
  for (const Fill& fill : expected) total += fill.quantity;
  const Side side = opposite(stock.maker_side);
  const NewOrder order =
      remainder ? make_order(remainder->id, side, OrderType::Limit, remainder->price,
                             static_cast<Quantity>(total))
                : make_order(kUnnamed, side, OrderType::IOC, expected.back().price,
                             static_cast<Quantity>(total));
  if (remainder) stock.highest = std::max(stock.highest, remainder->id);

  ++stats_.incoming;
  stats_.fills += expected.size();
  stats_.several_fills += expected.size() > 1;
  stats_.several_prices += expected.front().price != expected.back().price;
  stats_.with_remainder += remainder != nullptr;
  record(remainder ? Input::Kind::Limit : Input::Kind::IOC, locate, order.id, side, order.price,
         order.quantity);

  const Result result = stock.engine.add(order);
  bool same = result.trades.size() == expected.size() &&
              result.resting == (remainder ? remainder->shares : 0);
  for (std::size_t i = 0; same && i < expected.size(); ++i) {
    const Trade& trade = result.trades[i];
    same = Fill{trade.maker, trade.price, trade.quantity} == expected[i];
  }
  if (same) {
    ++stats_.matched;
  } else {
    if (on_mismatch) {
      std::ostringstream out;
      out << replay_.stocks()[locate].symbol << " at " << stock.time << (remainder ? " limit " : " ")
          << order.price << " x " << total << "\n  Nasdaq:";
      for (const Fill& f : expected) out << ' ' << f.maker << ':' << f.quantity << '@' << f.price;
      out << "\n  engine:";
      for (const Trade& t : result.trades) {
        out << ' ' << t.maker << ':' << t.quantity << '@' << t.price;
      }
      on_mismatch(out.str());
    }
    resync(stock, locate);
  }
  stock.fills.clear();
}

// After a mismatch, carry on from Nasdaq's book, so that one difference is
// counted once.
void ItchMatchCheck::resync(Stock& stock, std::uint16_t locate) {
  stock.engine = replay_.stocks()[locate].book;
}

void ItchMatchCheck::compare_books() {
  compared_ = true;
  for (std::size_t i = 0; i < stocks_.size() && i < replay_.stocks().size(); ++i) {
    Stock& stock = stocks_[i];
    if (!stock.fills.empty()) finish(stock, static_cast<std::uint16_t>(i), nullptr);
    const OrderBook& real = replay_.stocks()[i].book;
    if (real.size() == 0 && stock.engine.size() == 0) continue;
    ++stats_.books;
    stats_.books_equal += real.depth(Side::Buy) == stock.engine.depth(Side::Buy) &&
                          real.depth(Side::Sell) == stock.engine.depth(Side::Sell);
  }
}

}  // namespace orderbook
