#include "orderbook/backtest.hpp"

#include <algorithm>
#include <cstdlib>

namespace orderbook {

std::optional<std::uint64_t> QuoteBacktest::ahead(Side side) const {
  const auto& quote = lines_[static_cast<int>(side)].quote;
  return quote ? std::optional(quote->ahead) : std::nullopt;
}

void QuoteBacktest::trade(Side side, Quantity shares) {
  Quote& quote = *line(side).quote;
  const std::int64_t signed_shares = side == Side::Buy ? shares : -std::int64_t{shares};
  const std::int64_t mid = bid_ + ask_;
  ++stats_.fills;
  stats_.shares += shares;
  stats_.edge += signed_shares * (mid - 2 * quote.price);
  position_ += signed_shares;
  cash_ -= 2 * quote.price * signed_shares;
  stats_.largest_position = std::max(stats_.largest_position, std::abs(position_));
  recent_.push_back({now_, signed_shares, mid});
  quote.left -= shares;
  if (quote.left == 0) line(side).quote.reset();
}

void QuoteBacktest::settle_drift(std::uint64_t time) {
  while (!recent_.empty() && time - recent_.front().time >= settings_.horizon) {
    stats_.drift += recent_.front().signed_shares * (bid_ + ask_ - recent_.front().mid);
    recent_.pop_front();
  }
}

void QuoteBacktest::apply_changes(std::uint64_t time, const OrderBook& book) {
  for (const Side side : {Side::Buy, Side::Sell}) {
    Line& mine = line(side);
    if (!mine.change || time < mine.change->at) continue;
    const auto price = mine.change->price;
    mine.change.reset();
    mine.quote.reset();
    if (!price) continue;
    // Post-only: if the market has moved so that this would trade, it is
    // rejected, and after() tries again.
    const auto other = side == Side::Buy ? book.best_ask() : book.best_bid();
    if (other && (side == Side::Buy ? *price >= *other : *price <= *other)) continue;
    std::uint64_t ahead = 0;
    for (const LevelInfo& level : book.depth(side, 20)) {
      if (level.price == *price) ahead = level.quantity;
    }
    mine.quote = Quote{*price, settings_.size, ahead, highest_};
  }
}

void QuoteBacktest::before(const ItchEvent& event, const OrderBook& book) {
  if (!event.regular_hours()) return;
  now_ = event.time;
  settle_drift(event.time);
  apply_changes(event.time, book);

  const bool leaves = event.type == 'E' || event.type == 'C' || event.type == 'X' ||
                      event.type == 'D' || event.type == 'U';
  if (!leaves) return;
  const auto order = book.find(event.id);
  if (!order || !line(order->side).quote) return;
  Quote& quote = *line(order->side).quote;
  const bool whole = event.type == 'D' || event.type == 'U';
  const Quantity shares = whole ? order->quantity : std::min(event.shares, order->quantity);
  const bool in_front = order->price == quote.price && event.id <= quote.joined;

  if (event.type == 'E') {
    const bool through =
        order->side == Side::Buy ? order->price < quote.price : order->price > quote.price;
    if (through) {
      trade(order->side, quote.left);
      return;
    }
    if (order->price == quote.price && (settings_.first_in_queue || !in_front)) {
      trade(order->side, std::min(shares, quote.left));
      return;
    }
  }
  if (in_front) quote.ahead -= std::min<std::uint64_t>(quote.ahead, shares);
}

void QuoteBacktest::after(const ItchEvent& event, const OrderBook& book) {
  const bool adds = event.type == 'A' || event.type == 'F' || event.type == 'U';
  const OrderId id = event.type == 'U' ? event.new_id : event.id;
  if (adds && event.regular_hours()) {  // some orders appear after others they rank ahead of
    const auto order = book.find(id);
    if (order && line(order->side).quote) {
      Quote& quote = *line(order->side).quote;
      if (order->price == quote.price && id <= quote.joined) quote.ahead += order->quantity;
    }
  }
  if (adds) highest_ = std::max(highest_, id);

  const auto bid = book.best_bid();
  const auto ask = book.best_ask();
  if (!event.regular_hours() || !bid || !ask || *bid >= *ask) return;
  bid_ = *bid;
  ask_ = *ask;
  for (const Side side : {Side::Buy, Side::Sell}) {
    Line& mine = line(side);
    if (mine.change) continue;  // one change at a time
    const std::int64_t held = side == Side::Buy ? position_ : -position_;
    std::optional<Price> wanted = side == Side::Buy ? bid_ : ask_;
    if (!mine.allowed || held + settings_.size > settings_.max_position) wanted.reset();
    const std::optional<Price> current =
        mine.quote ? std::optional(mine.quote->price) : std::nullopt;
    if (wanted != current) mine.change = Change{event.time + settings_.latency, wanted};
  }
}

void QuoteBacktest::finish() {
  settle_drift(now_ + settings_.horizon);
  cash_ += 2 * position_ * (position_ > 0 ? bid_ : ask_);
  stats_.closed += std::abs(position_);
  position_ = 0;
  stats_.profit = cash_;
  lines_[0] = lines_[1] = {};
}

}  // namespace orderbook
