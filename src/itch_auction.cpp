#include "orderbook/itch_auction.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <set>
#include <sstream>
#include <utility>

namespace orderbook {
namespace {

std::uint64_t big_endian(std::span<const unsigned char> bytes) {
  std::uint64_t value = 0;
  for (const unsigned char byte : bytes) value = value << 8 | byte;
  return value;
}

// Fills of an auction are all listed within this time.
constexpr std::uint64_t kWait = 100'000'000;
// Orders that a restriction kept out are deleted within this time.
constexpr std::uint64_t kWithheld = 2'000'000;

using Fills = std::map<OrderId, Quantity>;

struct Held {
  std::optional<AuctionPrice> price;
  Fills filled;  // visible orders only
};

// Adds the unseen shares, which are the auction's size less `visible` on each
// side, as market orders, and holds the auction.
Held hold(OrderBook book, const ItchAuction& auction, const std::uint64_t (&visible)[2]) {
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
  Held out{result.price, {}};
  for (const Trade& trade : result.result.trades) {
    if (trade.maker <= next) out.filled[trade.maker] += trade.quantity;
    if (trade.taker <= next) out.filled[trade.taker] += trade.quantity;
  }
  return out;
}

Quantity shares_of(const Fills& fills, OrderId id) {
  const auto found = fills.find(id);
  return found == fills.end() ? 0 : found->second;
}

bool matches(const Held& held, const ItchAuction& auction, const Fills& filled) {
  return held.price && held.price->volume == auction.shares && held.filled == filled;
}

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
  if (bytes[0] == 'Y' && bytes.size() >= 20) restricted_[locate] = bytes[19] != '0';
  if (bytes[0] == 'D' && bytes.size() >= 19 && pending != pending_.end()) {
    pending->second.deleted[big_endian(bytes.subspan(11, 8))] = time;
  }

  if (const auto auction = decode_auction(bytes)) {
    if (auction->shares == 0) return;
    begin(locate, time).auction = auction;
    return;
  }
  // Trades that a total includes are marked as not printable.
  if (bytes.size() >= 36 && bytes[0] == 'C' && bytes[31] == 'N') {
    if (const auto event = decode_itch(bytes)) {
      begin(locate, time).filled[event->id] += event->shares;
    }
  }
  replay_.message(bytes);
}

// The pending auction of a stock, or a new one with the book as it is now.
ItchAuctionCheck::Pending& ItchAuctionCheck::begin(std::uint16_t locate, std::uint64_t time) {
  const auto [at, added] = pending_.try_emplace(locate);
  if (added) {
    at->second.time = time;
    if (locate < replay_.stocks().size()) at->second.book = replay_.stocks()[locate].book;
    at->second.restricted = restricted_[locate];
  }
  return at->second;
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

  const Held held = hold(pending.book, auction, visible);
  const bool same = matches(held, auction, pending.filled);
  const bool same_price = held.price && held.price->price == auction.price;

  bool same_without = same;
  if (auction.type == 'H' && pending.restricted) {
    // Leaving orders out changes who should have traded, so look again until
    // there are no more of them.
    OrderBook book = pending.book;
    Held now = held;
    std::set<OrderId> withheld;
    std::size_t before = 0;
    do {
      before = withheld.size();
      for (const SavedOrder& saved : pending.book.resting_orders()) {
        NewOrder order = saved.order;
        const auto deleted = pending.deleted.find(order.id);
        if (order.side == Side::Buy || order.price > auction.price ||
            deleted == pending.deleted.end() || deleted->second > auction.time + kWithheld) {
          continue;
        }
        // At the auction price itself, having to wait is normal, unless its place
        // in the queue would have given the order more.
        const Quantity traded = shares_of(pending.filled, order.id);
        if (order.price == auction.price && shares_of(now.filled, order.id) <= traded) continue;
        if (!withheld.insert(order.id).second) continue;
        book.cancel(order.id);
        if (traded == 0) continue;
        // It did trade, so it stays, but at the auction price and not ahead of
        // better ones. Of the auctions checked so far, only one needs this.
        order.price = auction.price;
        book.restore(order);
      }
      now = hold(book, auction, visible);
    } while (withheld.size() > before);
    s.withheld += withheld.size();
    same_without = matches(now, auction, pending.filled);
  }

  ++s.auctions;
  s.same_fills += same;
  s.same_without_withheld += same_without;
  s.same_price += same_price;
  if (held.price) {
    s.largest_price_difference = std::max(s.largest_price_difference,
                                          std::abs(held.price->price - auction.price));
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
  if (held.price) {
    out << "\n  engine: " << held.price->volume << " @ " << held.price->price
        << ", imbalance " << held.price->imbalance << ", visible orders " << held.filled.size();
  }
  const auto bid = pending.book.best_bid();
  const auto ask = pending.book.best_ask();
  out << "\n  book before: " << (bid ? std::to_string(*bid) : "-") << " / "
      << (ask ? std::to_string(*ask) : "-");
  on_mismatch(out.str());
}

}  // namespace orderbook
