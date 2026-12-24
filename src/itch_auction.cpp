#include "orderbook/itch_auction.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <sstream>

namespace orderbook {
namespace {

std::uint64_t big_endian(std::span<const unsigned char> bytes) {
  std::uint64_t value = 0;
  for (const unsigned char byte : bytes) value = value << 8 | byte;
  return value;
}

// Fills of an auction are all listed within this time.
constexpr std::uint64_t kWait = 100'000'000;

}  // namespace

std::optional<ItchAuction> decode_auction(std::span<const unsigned char> bytes) {
  if (bytes.size() < 40 || bytes[0] != 'Q') return std::nullopt;
  ItchAuction auction;
  auction.locate = static_cast<std::uint16_t>(big_endian(bytes.subspan(1, 2)));
  auction.time = big_endian(bytes.subspan(5, 6));
  auction.shares = big_endian(bytes.subspan(11, 8));
  auction.price = static_cast<Price>(big_endian(bytes.subspan(27, 4)));
  auction.type = static_cast<char>(bytes[39]);
  return auction;
}

void ItchAuctionCheck::message(std::span<const unsigned char> bytes) {
  if (bytes.size() < 11) return;
  const auto locate = static_cast<std::uint16_t>(big_endian(bytes.subspan(1, 2)));
  const std::uint64_t time = big_endian(bytes.subspan(5, 6));
  auto pending = pending_.find(locate);
  if (pending != pending_.end() && time > pending->second.time + kWait) {
    check(pending->second);
    pending_.erase(pending);
    pending = pending_.end();
  }
  const auto book_now = [&] {
    return locate < replay_.stocks().size() ? replay_.stocks()[locate].book : OrderBook();
  };

  if (const auto auction = decode_auction(bytes)) {
    if (auction->shares == 0) return;
    if (pending == pending_.end()) {
      pending = pending_.emplace(locate, Pending{time, {}, book_now(), {}}).first;
    }
    pending->second.auction = auction;
    return;
  }
  // Trades that a total includes are marked as not printable.
  if (bytes.size() >= 36 && bytes[0] == 'C' && bytes[31] == 'N') {
    if (const auto event = decode_itch(bytes)) {
      if (pending == pending_.end()) {
        pending = pending_.emplace(locate, Pending{time, {}, book_now(), {}}).first;
      }
      pending->second.filled[event->id] += event->shares;
    }
  }
  replay_.message(bytes);
}

void ItchAuctionCheck::finish() {
  for (auto& [locate, pending] : pending_) check(pending);
  pending_.clear();
}

void ItchAuctionCheck::check(Pending& pending) {
  if (!pending.auction) return;
  const ItchAuction& auction = *pending.auction;
  Stats& s = stats_[auction.type];
  std::uint64_t visible[2] = {0, 0};
  for (const auto& [id, quantity] : pending.filled) {
    const auto order = pending.book.find(id);
    if (!order) continue;
    visible[static_cast<int>(order->side)] += quantity;
    const bool allowed = order->side == Side::Buy ? order->price >= auction.price
                                                  : order->price <= auction.price;
    if (allowed) continue;
    NewOrder moved;
    moved.id = id;
    moved.side = order->side;
    moved.price = auction.price;
    moved.quantity = order->quantity;
    pending.book.cancel(id);
    pending.book.restore(moved);
    ++s.moved;
  }

  OrderBook book = pending.book;
  book.open_auction();
  OrderId next = std::numeric_limits<OrderId>::max();
  constexpr std::uint64_t kLargest = std::numeric_limits<Quantity>::max();
  for (const Side side : {Side::Buy, Side::Sell}) {
    const std::uint64_t shown = visible[static_cast<int>(side)];
    std::uint64_t unseen = auction.shares - std::min(auction.shares, shown);
    for (; unseen > 0; unseen -= std::min(unseen, kLargest)) {
      book.add(next--, side, OrderType::Market, 0,
               static_cast<Quantity>(std::min(unseen, kLargest)));
    }
  }
  const AuctionResult result = book.close_auction(auction.price);

  std::map<OrderId, Quantity> filled;
  for (const Trade& trade : result.result.trades) {
    if (trade.maker <= next) filled[trade.maker] += trade.quantity;
    if (trade.taker <= next) filled[trade.taker] += trade.quantity;
  }
  const bool same_price = result.price && result.price->price == auction.price;
  const bool same_volume = result.price && result.price->volume == auction.shares;
  const bool same = same_volume && filled == pending.filled;

  ++s.auctions;
  s.same_fills += same;
  s.same_price += same_price;
  if (result.price) {
    s.largest_price_difference = std::max(s.largest_price_difference,
                                          std::abs(result.price->price - auction.price));
  }
  s.shares += auction.shares;
  s.with_visible += !pending.filled.empty();
  s.with_visible_same += !pending.filled.empty() && same;
  s.visible_orders += pending.filled.size();
  if (same || !on_mismatch) return;

  std::ostringstream out;
  out << (auction.locate < replay_.stocks().size() ? replay_.stocks()[auction.locate].symbol : "?")
      << " type " << auction.type << " at " << auction.time << "\n  Nasdaq: " << auction.shares
      << " @ " << auction.price << ", visible buys " << visible[0] << " sells " << visible[1]
      << " in " << pending.filled.size() << " orders";
  if (result.price) {
    out << "\n  engine: " << result.price->volume << " @ " << result.price->price
        << ", imbalance " << result.price->imbalance << ", visible orders " << filled.size();
  }
  const auto bid = pending.book.best_bid();
  const auto ask = pending.book.best_ask();
  out << "\n  book before: " << (bid ? std::to_string(*bid) : "-") << " / "
      << (ask ? std::to_string(*ask) : "-");
  on_mismatch(out.str());
}

}  // namespace orderbook
