#include <limits>
#include <stdexcept>
#include <vector>

#include "check.hpp"
#include "orderbook/order_book.hpp"

using namespace orderbook;
using enum Side;
using enum OrderType;
using Trades = std::vector<Trade>;
using Levels = std::vector<LevelInfo>;

static Trades copy(const Result& r) { return {r.trades.begin(), r.trades.end()}; }

static void rests_and_reports_depth() {
  OrderBook b;
  CHECK(!b.best_bid() && !b.best_ask());
  CHECK(b.add(1, Buy, Limit, 99, 10).resting == 10);
  b.add(2, Buy, Limit, 100, 5);
  b.add(3, Buy, Limit, 99, 7);
  b.add(4, Sell, Limit, 102, 1);
  b.add(5, Sell, Limit, 101, 2);
  CHECK(b.best_bid() == 100 && b.best_ask() == 101);
  CHECK((b.depth(Buy) == Levels{{100, 5, 1}, {99, 17, 2}}));
  CHECK((b.depth(Sell) == Levels{{101, 2, 1}, {102, 1, 1}}));
  CHECK((b.depth(Buy, 1) == Levels{{100, 5, 1}}));
  CHECK(b.depth(Buy, 0).empty());
}

static void price_then_time_priority() {
  OrderBook b;
  b.add(1, Sell, Limit, 101, 5);
  b.add(2, Sell, Limit, 100, 5);
  b.add(3, Sell, Limit, 100, 5);
  const Result r = b.add(4, Buy, Limit, 101, 12);
  CHECK((copy(r) == Trades{{2, 4, 100, 5}, {3, 4, 100, 5}, {1, 4, 101, 2}}));
  CHECK(r.filled == 12 && r.resting == 0);
  CHECK(b.find(1)->quantity == 3 && b.size() == 1);
}

static void sell_sweeps_bids_from_the_top() {
  OrderBook b;
  b.add(1, Buy, Limit, 99, 5);
  b.add(2, Buy, Limit, 100, 5);
  const Result r = b.add(3, Sell, Limit, 99, 20);
  CHECK((copy(r) == Trades{{2, 3, 100, 5}, {1, 3, 99, 5}}));
  CHECK(r.resting == 10 && b.best_ask() == 99 && !b.best_bid());
}

static void partial_fill_keeps_priority() {
  OrderBook b;
  b.add(1, Buy, Limit, 100, 10);
  b.add(2, Buy, Limit, 100, 10);
  b.add(3, Sell, Limit, 100, 4);
  CHECK((copy(b.add(4, Sell, Limit, 100, 8)) == Trades{{1, 4, 100, 6}, {2, 4, 100, 2}}));
}

static void market_ignores_price_and_never_rests() {
  OrderBook b;
  CHECK(b.add(9, Buy, Market, 0, 5).filled == 0 && b.size() == 0);
  b.add(1, Sell, Limit, 100, 3);
  b.add(2, Sell, Limit, 5000, 3);
  const Result r = b.add(3, Buy, Market, 0, 10);
  CHECK(r.ok() && r.filled == 6 && r.resting == 0 && b.size() == 0);
}

static void ioc_drops_remainder() {
  OrderBook b;
  b.add(1, Sell, Limit, 100, 3);
  b.add(2, Sell, Limit, 101, 3);
  const Result r = b.add(3, Buy, IOC, 100, 10);
  CHECK(r.filled == 3 && r.resting == 0 && !b.best_bid() && b.size() == 1);
}

static void fok_is_all_or_nothing() {
  OrderBook b;
  b.add(1, Sell, Limit, 100, 3);
  b.add(2, Sell, Limit, 101, 3);
  CHECK(b.add(3, Buy, FOK, 100, 4).status == Status::Unfillable);
  CHECK(b.add(3, Buy, FOK, 101, 7).status == Status::Unfillable);
  CHECK((b.depth(Sell) == Levels{{100, 3, 1}, {101, 3, 1}}));
  CHECK(b.add(3, Buy, FOK, 101, 6).filled == 6 && b.size() == 0);
}

static void post_only_never_takes() {
  OrderBook b;
  b.add(1, Sell, Limit, 100, 3);
  CHECK(b.add(2, Buy, PostOnly, 100, 1).status == Status::WouldCross);
  CHECK(b.add(2, Buy, PostOnly, 99, 1).resting == 1);
  CHECK(b.add(3, Sell, PostOnly, 99, 1).status == Status::WouldCross);
}

static void cancel_from_every_queue_position() {
  const std::vector<OrderId> ids{1, 2, 3};
  for (OrderId victim : ids) {
    OrderBook b;
    for (OrderId id : ids) b.add(id, Buy, Limit, 100, 1);
    CHECK(b.cancel(victim) == Status::Accepted);
    CHECK(b.cancel(victim) == Status::UnknownOrder);
    Trades expected;
    for (OrderId id : ids) {
      if (id != victim) expected.push_back({id, 9, 100, 1});
    }
    CHECK(copy(b.add(9, Sell, Market, 0, 5)) == expected);
  }
  OrderBook b;
  b.add(1, Buy, Limit, 100, 1);
  b.cancel(1);
  CHECK(!b.best_bid() && b.depth(Buy).empty());
}

static void modify_priority_rules() {
  const auto first_maker = [](Price price, Quantity quantity) {
    OrderBook b;
    b.add(1, Buy, Limit, 100, 10);
    b.add(2, Buy, Limit, 100, 10);
    CHECK(b.modify(1, price, quantity).resting == quantity);
    return b.add(9, Sell, Market, 0, 1).trades.front().maker;
  };
  CHECK(first_maker(100, 4) == 1);   // smaller: keeps its place
  CHECK(first_maker(100, 10) == 1);  // unchanged: keeps its place
  CHECK(first_maker(100, 11) == 2);  // larger: back of the queue
  CHECK(first_maker(99, 10) == 2);   // worse price
}

static void modify_can_match() {
  OrderBook b;
  b.add(1, Buy, Limit, 99, 10);
  b.add(2, Sell, Limit, 101, 4);
  const Result r = b.modify(1, 101, 10);
  CHECK((copy(r) == Trades{{2, 1, 101, 4}}));
  CHECK((r.resting == 6 && b.find(1) == OrderInfo{Buy, 101, 6}));
}

static void modified_post_only_stays_post_only() {
  OrderBook b;
  b.add(1, Buy, PostOnly, 99, 10);
  b.add(2, Sell, Limit, 101, 4);
  CHECK(b.modify(1, 101, 10).status == Status::WouldCross);
  CHECK((b.find(1) == OrderInfo{Buy, 99, 10}));  // untouched
  CHECK(b.modify(1, 100, 10).resting == 10);
  CHECK(b.modify(1, 101, 10).status == Status::WouldCross);  // still post-only
}

static void level_totals_follow_every_change() {
  OrderBook b;
  b.add(1, Sell, Limit, 100, 10);
  b.add(2, Sell, Limit, 100, 10);
  b.add(3, Buy, Limit, 100, 4);
  CHECK((b.depth(Sell) == Levels{{100, 16, 2}}));  // partial fill
  b.add(4, Buy, Limit, 100, 8);
  CHECK((b.depth(Sell) == Levels{{100, 8, 1}}));  // full fill plus partial
  b.modify(2, 100, 5);
  CHECK((b.depth(Sell) == Levels{{100, 5, 1}}));
  b.add(5, Sell, Limit, 100, 1);
  b.cancel(2);
  CHECK((b.depth(Sell) == Levels{{100, 1, 1}}));
}

static void rejects_bad_input() {
  OrderBook b;
  CHECK(b.add(1, Buy, Limit, 100, 0).status == Status::InvalidQuantity);
  b.add(1, Buy, Limit, 100, 5);
  CHECK(b.add(1, Sell, Limit, 100, 5).status == Status::DuplicateId);
  CHECK(b.modify(1, 100, 0).status == Status::InvalidQuantity);
  CHECK(b.modify(2, 100, 1).status == Status::UnknownOrder);
  CHECK((b.find(1) == OrderInfo{Buy, 100, 5}));
  b.cancel(1);
  CHECK(b.add(1, Sell, Limit, 100, 5).ok());  // id reusable once gone
}

static void self_trade_prevention() {
  const auto order = [](OrderId id, Side side, OrderType type, Quantity quantity,
                        TraderId trader, SelfTrade policy) {
    return NewOrder{id, side, type, 100, quantity, trader, policy, 0, 0};
  };
  const auto setup = [&] {
    OrderBook b;
    b.add(order(1, Sell, Limit, 5, 7, SelfTrade::CancelResting));
    b.add(order(2, Sell, Limit, 5, 8, SelfTrade::CancelResting));
    b.add(order(3, Sell, Limit, 5, 7, SelfTrade::CancelResting));
    return b;
  };
  {
    OrderBook b = setup();  // own orders 1 and 3 are cancelled, 2 trades
    const Result r = b.add(order(4, Buy, Limit, 9, 7, SelfTrade::CancelResting));
    CHECK((copy(r) == Trades{{2, 4, 100, 5, 8, 7}}));
    CHECK(r.cancelled.size() == 2);
    CHECK((r.cancelled[0] == OrderRef{1, 7} && r.cancelled[1] == OrderRef{3, 7}));
    CHECK(r.resting == 4 && !r.self_trade && !b.best_ask());
  }
  {
    OrderBook b = setup();  // stops at order 1 without trading or resting
    const Result r = b.add(order(4, Buy, Limit, 9, 7, SelfTrade::CancelIncoming));
    CHECK(r.ok() && r.self_trade && r.filled == 0 && r.resting == 0 && b.size() == 3);
  }
  {
    OrderBook b = setup();  // own quantity does not count toward FOK
    CHECK(b.add(order(4, Buy, FOK, 6, 7, SelfTrade::CancelResting)).status ==
          Status::Unfillable);
    CHECK(b.size() == 3);
    CHECK(b.add(order(4, Buy, FOK, 5, 7, SelfTrade::CancelResting)).filled == 5);
  }
  OrderBook b;  // anonymous orders always trade
  b.add(1, Sell, Limit, 100, 5);
  CHECK(b.add(2, Buy, Limit, 100, 5).filled == 5);
}

static NewOrder stop(OrderId id, Side side, Price trigger, Quantity quantity) {
  NewOrder order;
  order.id = id;
  order.side = side;
  order.type = Stop;
  order.quantity = quantity;
  order.stop_price = trigger;
  return order;
}

static void stops_wait_then_trigger() {
  OrderBook b;
  CHECK(b.add(stop(1, Sell, 95, 5)).waiting);
  CHECK(b.waiting_stops() == 1 && b.size() == 0 && !b.find(1));
  CHECK(b.add(stop(1, Buy, 95, 5)).status == Status::DuplicateId);
  CHECK(b.modify(1, 1, 1).status == Status::NotModifiable);

  b.add(2, Buy, Limit, 96, 1);
  b.add(3, Buy, Limit, 95, 1);
  b.add(4, Buy, Limit, 90, 9);
  CHECK(b.add(5, Sell, Market, 0, 1).triggered.empty());  // trades at 96
  const Result r = b.add(6, Sell, Market, 0, 1);          // trades at 95
  CHECK((copy(r) == Trades{{3, 6, 95, 1}, {4, 1, 90, 5}}));
  CHECK(r.filled == 1 && r.triggered.size() == 1 && r.triggered[0].id == 1);
  CHECK(b.waiting_stops() == 0 && b.last_trade() == 90);
  CHECK(b.add(stop(7, Sell, 92, 2)).filled == 2);  // already reached: runs now
}

static void stops_cascade_in_order() {
  OrderBook b;
  for (Price p : {100, 101, 102, 103}) b.add(static_cast<OrderId>(p), Sell, Limit, p, 1);
  b.add(stop(3, Buy, 102, 1));
  b.add(stop(1, Buy, 100, 1));
  b.add(stop(2, Buy, 101, 1));
  const Result r = b.add(9, Buy, Market, 0, 1);
  CHECK((copy(r) == Trades{{100, 9, 100, 1}, {101, 1, 101, 1}, {102, 2, 102, 1}, {103, 3, 103, 1}}));
}

static void stop_reached_mid_sweep_triggers() {
  OrderBook b;
  b.add(1, Buy, Limit, 110, 1);
  b.add(2, Sell, Market, 0, 1);  // last trade 110
  b.add(3, Sell, Limit, 100, 1);
  b.add(4, Sell, Limit, 105, 1);
  b.add(5, Buy, Limit, 90, 1);
  b.add(stop(6, Sell, 102, 1));
  CHECK(b.add(7, Buy, Market, 0, 2).triggered.size() == 1);  // trades 100, then 105
}

static void result_counts_fills_from_triggered_stops() {
  OrderBook b;
  b.add(1, Sell, Limit, 100, 1);
  b.add(stop(2, Sell, 100, 3));
  const Result r = b.add(3, Buy, Limit, 100, 10);
  CHECK(r.filled == 4 && r.resting == 6 && b.find(3)->quantity == 6);
}

static void stop_cancel_and_stop_limit() {
  OrderBook b;
  b.add(stop(1, Buy, 100, 1));
  CHECK(b.cancel(1) == Status::Accepted && b.cancel(1) == Status::UnknownOrder);
  NewOrder order = stop(2, Buy, 100, 5);
  order.type = StopLimit;
  order.price = 101;
  b.add(order);
  b.add(3, Sell, Limit, 100, 1);
  b.add(4, Sell, Limit, 105, 9);
  b.add(5, Buy, Market, 0, 1);
  CHECK((b.find(2) == OrderInfo{Buy, 101, 5}));  // rests instead of paying 105
}

static NewOrder iceberg(OrderId id, Quantity quantity, Quantity display) {
  NewOrder order;
  order.id = id;
  order.side = Sell;
  order.price = 100;
  order.quantity = quantity;
  order.display = display;
  return order;
}

static void iceberg_shows_one_slice_at_a_time() {
  OrderBook b;
  CHECK(b.add(iceberg(1, 25, 10)).resting == 25);
  b.add(2, Sell, Limit, 100, 5);
  CHECK((b.depth(Sell) == Levels{{100, 15, 2}}));
  CHECK((b.find(1) == OrderInfo{Sell, 100, 25}));
  // The first slice trades, then the refill waits behind order 2.
  CHECK((copy(b.add(3, Buy, Limit, 100, 17)) ==
         Trades{{1, 3, 100, 10}, {2, 3, 100, 5}, {1, 3, 100, 2}}));
  CHECK((b.depth(Sell) == Levels{{100, 8, 1}}));
  CHECK(b.add(4, Buy, FOK, 100, 14).status == Status::Unfillable);
  CHECK(b.add(4, Buy, FOK, 100, 13).filled == 13);  // FOK can reach hidden quantity
  CHECK(b.size() == 0 && !b.best_ask());
}

static void iceberg_reduces_hidden_part_first() {
  OrderBook b;
  b.add(iceberg(1, 25, 10));
  b.modify(1, 100, 12);
  CHECK((b.depth(Sell) == Levels{{100, 10, 1}}) && b.find(1)->quantity == 12);
  b.modify(1, 100, 4);
  CHECK((b.depth(Sell) == Levels{{100, 4, 1}}));
}

static void iceberg_display_limits() {
  OrderBook b;
  CHECK(b.add(iceberg(1, 5000, 1)).status == Status::InvalidDisplay);
  CHECK(b.add(iceberg(1, 1001, 1)).status == Status::InvalidDisplay);
  NewOrder market = iceberg(1, 10, 5);
  market.type = Market;
  CHECK(b.add(market).status == Status::InvalidDisplay);
  CHECK(b.add(iceberg(1, 1000, 1)).ok());
  CHECK(b.modify(1, 100, 5000).status == Status::InvalidDisplay);
  CHECK(b.find(1)->quantity == 1000);
  CHECK(b.add(iceberg(2, 10'000, 10)).ok());
  CHECK(b.add(iceberg(3, 10'001, 10)).status == Status::InvalidDisplay);  // the last share is a slice too
  CHECK(b.add(iceberg(3, 4'000'000'000, 5'000'000)).ok());  // the limit is above 2^32 here
  CHECK(b.restore(iceberg(4, 5000, 1)) == Status::InvalidDisplay);
}

static bool loads(std::vector<SavedOrder> resting, std::vector<NewOrder> waiting) {
  try {
    OrderBook::load(resting, waiting, {});
    return true;
  } catch (const std::invalid_argument&) {
    return false;
  }
}

static void load_refuses_impossible_books() {
  const NewOrder resting = iceberg(1, 20, 5);
  NewOrder stop;
  stop.id = 2;
  stop.type = Stop;
  stop.quantity = 1;
  CHECK(loads({{resting, 5}}, {stop}));
  CHECK(!loads({{resting, 10}}, {}));  // shows more than its display size
  CHECK(!loads({}, {stop, stop}));
  stop.id = 1;
  CHECK(!loads({{resting, 5}}, {stop}));
  stop.type = Limit;
  CHECK(!loads({}, {stop}));
}

static void copies_are_independent() {
  OrderBook original;
  original.add(1, Buy, Limit, 100, 10);
  OrderBook duplicate = original;
  duplicate.modify(1, 100, 4);
  CHECK((original.depth(Buy) == Levels{{100, 10, 1}}));
  CHECK((duplicate.depth(Buy) == Levels{{100, 4, 1}}));
  duplicate.cancel(1);
  CHECK(original.size() == 1 && duplicate.depth(Buy).empty());
}

static void restored_orders_queue_by_id() {
  OrderBook b;
  for (OrderId id : {OrderId{5}, OrderId{2}, OrderId{9}, OrderId{3}, OrderId{1}}) {
    NewOrder order;
    order.id = id;
    order.price = 100;
    order.quantity = 1;
    CHECK(b.restore(order) == Status::Accepted);
  }
  CHECK((b.depth(Buy) == Levels{{100, 5, 5}}));
  CHECK((copy(b.add(10, Sell, Market, 0, 9)) == Trades{
      {1, 10, 100, 1}, {2, 10, 100, 1}, {3, 10, 100, 1}, {5, 10, 100, 1}, {9, 10, 100, 1}}));
}

static void auction_trades_at_one_price() {
  OrderBook book;
  book.add(1, Side::Buy, OrderType::Limit, 100, 5);
  CHECK(book.close_auction().result.status == Status::NoAuction);
  CHECK(book.open_auction() == Status::Accepted);
  CHECK(book.open_auction() == Status::AuctionOpen);
  CHECK(book.add(2, Side::Sell, OrderType::Limit, 98, 8).resting == 8);  // no match yet
  CHECK(book.add(3, Side::Buy, OrderType::Limit, 102, 4).resting == 4);
  CHECK(book.add(4, Side::Sell, OrderType::Market, 0, 3).resting == 3);
  CHECK(book.add(5, Side::Buy, OrderType::IOC, 99, 6).resting == 6);
  CHECK(book.add(6, Side::Buy, OrderType::FOK, 99, 1).status == Status::NotInAuction);
  CHECK(book.add(7, Side::Buy, OrderType::PostOnly, 90, 1).status == Status::NotInAuction);
  // At 99 or 98 buyers want 15 and sellers offer 11. At 100 only 9 would trade.
  CHECK((book.auction_price(100) == AuctionPrice{99, 11, 4}));
  CHECK((book.auction_price(50) == AuctionPrice{98, 11, 4}));
  const AuctionResult r = book.close_auction(100);
  CHECK((std::vector<Trade>(r.result.trades.begin(), r.result.trades.end()) ==
         std::vector<Trade>{{3, 4, 99, 3}, {3, 2, 99, 1}, {1, 2, 99, 5}, {5, 2, 99, 2}}));
  CHECK(r.result.cancelled.size() == 1 && r.result.cancelled[0].id == 5);
  CHECK(book.size() == 0 && book.last_trade() == 99 && !book.in_auction());
}

void auction_without_limit_prices_needs_a_reference() {
  OrderBook book;
  for (const bool with_reference : {false, true}) {
    book.open_auction();
    book.add(1, Side::Buy, OrderType::Market, 0, 5);
    book.add(2, Side::Sell, OrderType::Market, 0, 3);
    const auto r = with_reference ? book.close_auction(70) : book.close_auction();
    CHECK(r.price.has_value() == with_reference);
    CHECK(r.result.trades.size() == (with_reference ? 1u : 0u) && book.size() == 0);
  }
}

void auction_sets_off_stops() {
  OrderBook book;
  book.add(9, Side::Sell, OrderType::Limit, 105, 5);
  NewOrder stop;
  stop.id = 1;
  stop.type = OrderType::Stop;
  stop.stop_price = 100;
  stop.quantity = 2;
  book.add(stop);
  book.open_auction();
  book.add(2, Side::Buy, OrderType::Limit, 100, 4);
  book.add(3, Side::Sell, OrderType::Limit, 100, 4);
  const AuctionResult r = book.close_auction();
  CHECK(r.result.triggered.size() == 1 && r.result.trades.size() == 2);
  CHECK((r.result.trades[1] == Trade{9, 1, 105, 2}));  // after the auction, at the best price
}

void moved_from_book_is_usable() {
  OrderBook b;
  for (OrderId id = 1; id <= 100; ++id) b.add(id, Buy, Limit, 100, 1);
  const OrderBook target = std::move(b);
  CHECK(target.size() == 100);
  CHECK(b.size() == 0 && !b.find(1));  // NOLINT: reuse after move is the point
  for (OrderId id = 1; id <= 100; ++id) CHECK(b.add(id, Sell, Limit, 100, 1).resting == 1);
  CHECK(b.size() == 100);
}

static void levels_stay_sorted() {
  OrderBook b;
  OrderId id = 1;
  for (Price p : {50, 10, 90, 30, 70}) {
    b.add(id++, Buy, Limit, p, 1);
    b.add(id++, Sell, Limit, 200 - p, 1);
  }
  b.cancel(1);  // buy 50, a middle level
  b.cancel(6);  // sell 110, the best ask
  CHECK((b.depth(Buy) == Levels{{90, 1, 1}, {70, 1, 1}, {30, 1, 1}, {10, 1, 1}}));
  CHECK((b.depth(Sell) == Levels{{130, 1, 1}, {150, 1, 1}, {170, 1, 1}, {190, 1, 1}}));
}

static void extreme_values() {
  constexpr Quantity qmax = std::numeric_limits<Quantity>::max();
  constexpr Price pmin = std::numeric_limits<Price>::min();
  constexpr Price pmax = std::numeric_limits<Price>::max();
  OrderBook b;
  b.add(1, Sell, Limit, pmax, qmax);
  b.add(2, Sell, Limit, pmax, qmax);
  CHECK(b.depth(Sell)[0].quantity == 2ull * qmax);  // no 32-bit wraparound
  CHECK(b.add(3, Buy, FOK, pmax, qmax).filled == qmax);  // nor when FOK adds up shares
  b.add(1, Sell, Limit, pmax, qmax);
  b.add(3, Buy, Limit, pmin, 1);
  CHECK(b.add(4, Sell, Market, 0, 1).trades.front().price == pmin);
  CHECK(b.add(5, Buy, Market, 0, qmax).filled == qmax);
}

static void large_values_are_not_cut_short() {
  for (const TraderId trader : {0u, 7u}) {  // FOK counts hidden shares in two ways
    OrderBook b;
    b.add(iceberg(1, 4'000'000'000, 4'000'000));
    b.add(iceberg(2, 4'000'000'000, 4'000'000));
    NewOrder fok;
    fok.id = 3;
    fok.type = FOK;
    fok.price = 100;
    fok.quantity = 4'000'000'000;
    fok.trader = trader;
    CHECK(b.add(fok).filled == fok.quantity);
  }
  OrderBook b;
  const Price far = Price{1} << 33;
  NewOrder order;
  order.id = 1;
  order.type = Stop;
  order.stop_price = far;
  order.quantity = 1;
  CHECK(b.add(order).waiting);
  order = {};
  order.id = 2;
  order.side = Sell;
  order.price = 5;
  order.quantity = 1;
  order.trader = 1;
  b.add(order);
  order.id = 3;
  order.side = Buy;
  order.trader = 1 + (1 << 16);
  const Result r = b.add(order);
  CHECK(r.filled == 1 && r.cancelled.empty());  // not the same trader
  CHECK(r.triggered.empty());                   // and far from the stop price
}

int main() {
  rests_and_reports_depth();
  price_then_time_priority();
  sell_sweeps_bids_from_the_top();
  partial_fill_keeps_priority();
  market_ignores_price_and_never_rests();
  ioc_drops_remainder();
  fok_is_all_or_nothing();
  post_only_never_takes();
  cancel_from_every_queue_position();
  modify_priority_rules();
  modify_can_match();
  modified_post_only_stays_post_only();
  level_totals_follow_every_change();
  rejects_bad_input();
  self_trade_prevention();
  stops_wait_then_trigger();
  stops_cascade_in_order();
  stop_reached_mid_sweep_triggers();
  result_counts_fills_from_triggered_stops();
  stop_cancel_and_stop_limit();
  iceberg_shows_one_slice_at_a_time();
  iceberg_reduces_hidden_part_first();
  iceberg_display_limits();
  load_refuses_impossible_books();
  copies_are_independent();
  restored_orders_queue_by_id();
  auction_trades_at_one_price();
  auction_without_limit_prices_needs_a_reference();
  auction_sets_off_stops();
  moved_from_book_is_usable();
  levels_stay_sorted();
  extreme_values();
  large_values_are_not_cut_short();
  std::cout << "33 unit tests passed\n";
}
