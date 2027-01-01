// Arbitrage between two securities, on made-up prices that can be checked by hand.
#include "orderbook/pair_arbitrage.hpp"

#include <cmath>

#include "check.hpp"

using namespace orderbook;
using Quote = PairArbitrage::Quote;

namespace {

constexpr std::uint64_t kSecond = 1'000'000'000;
constexpr std::uint64_t kReady = 300 * kSecond;  // the average has settled by now

Quote around(Price middle, TotalQuantity shares = 1000) {  // a spread of two cents
  return {middle - 100, middle + 100, shares, shares};
}
bool near(double a, double b) { return std::abs(a - b) < 0.02; }

PairArbitrage pair(std::uint64_t latency, Price fee = 0) {
  PairArbitrage::Settings settings;
  settings.latency = latency;
  settings.fee = fee;
  settings.dollars = 10'000;
  PairArbitrage p(settings);
  p.quote(0, kSecond, around(1'000'000));  // $100
  p.quote(1, kSecond, around(1'000'000));
  return p;
}

// The first one falls by $1 for a while. Bought at 99.01 and sold at 100.00 less
// two spreads, for $10,000 of each.
void earns_the_gap_if_it_is_instant() {
  for (const int cheap : {0, 1}) {
    PairArbitrage p = pair(0);
    p.quote(cheap, kReady + 2 * kSecond, around(990'000));
    p.quote(cheap, kReady + 3 * kSecond, around(1'000'000));
    p.quote(cheap, kReady + 4 * kSecond, around(1'000'000, 999));
    p.finish();
    const auto& s = p.stats();
    const double shares = 10'000 / 99.0, other = 100;
    CHECK(near(s.profit, shares * (99.99 - 99.01) + other * (99.99 - 100.01)));
    CHECK(s.seen > 0 && near(s.seen, s.got));
  }
}

void loses_when_it_comes_too_late() {
  PairArbitrage p = pair(2 * kSecond);
  p.quote(0, kReady + 2 * kSecond, around(990'000));
  p.quote(0, kReady + 3 * kSecond, around(1'000'000));  // gone before the order is there
  p.quote(0, kReady + 9 * kSecond, around(1'000'000, 999));
  p.finish();
  const auto& s = p.stats();
  CHECK(s.trades == 1 && s.seen > 0 && s.got < 0);
  CHECK(near(s.profit, 4 * 100 * -0.01));  // half a spread on each of four legs
}

void pays_fees_on_every_share() {
  PairArbitrage free = pair(0), paying = pair(0, 30);
  for (PairArbitrage* p : {&free, &paying}) {
    p->quote(0, kReady + 2 * kSecond, around(990'000));
    p->quote(0, kReady + 9 * kSecond, around(1'000'000));
    p->finish();
  }
  const double shares = 2 * (10'000 / 99.0 + 100);  // in and out, of both
  CHECK(near(paying.stats().fees, shares * 0.003));
  CHECK(near(free.stats().profit - paying.stats().profit, shares * 0.003));
}

// The smaller of what the cheap one offers and what the other bids for, both when
// deciding and when the orders arrive.
void opens_no_more_than_is_there() {
  for (const int cheap : {0, 1}) {
    for (const int scarce : {0, 1}) {
      for (const bool later : {false, true}) {
        PairArbitrage p = pair(kSecond);
        const auto offer = [&](std::uint64_t time, TotalQuantity few) {
          Quote low = around(990'000), high = around(1'000'000);
          (scarce == 0 ? low.ask_shares : high.bid_shares) = few;
          p.quote(1 - cheap, time, high);
          p.quote(cheap, time, low);
        };
        offer(kReady + 2 * kSecond, later ? 1000 : 7);
        offer(kReady + 2 * kSecond + 1, later ? 7 : 1000);
        p.quote(0, kReady + 9 * kSecond, around(1'000'000));
        p.finish();
        const double dollars = 7 * (scarce == 0 ? 99.0 : 100.0);
        CHECK(p.stats().trades == 1 && p.stats().left == 1);
        CHECK(std::abs(p.stats().volume - 4 * dollars) < 0.02 * dollars);
        CHECK(near(p.stats().got, dollars * std::log(99.99 / 99.01)));
      }
    }
  }
}

// Buys 101 shares of the first at $99, then sells them when it costs $101.
void closes_when_the_gap_turns_round() {
  for (const bool scarce : {false, true}) {
    PairArbitrage p = pair(0);
    p.quote(0, kReady + 2 * kSecond, around(990'000));
    p.quote(0, kReady + 3 * kSecond, around(990'000, 999));  // no second one on top
    if (scarce) {  // takes three goes: 50, 20 and the rest
      p.quote(0, kReady + 4 * kSecond, around(1'010'000, 50));
      p.quote(0, kReady + 5 * kSecond, around(1'010'000, 20));
      CHECK(p.stats().trades == 1);
    }
    p.quote(0, kReady + 6 * kSecond, around(1'010'000));
    p.quote(0, kReady + 7 * kSecond, around(1'000'000));
    p.finish();
    const auto& s = p.stats();
    CHECK(s.trades == 2 && s.left == 0);  // closing in parts is one trade
    const double shares = 10'000 / 99.0;
    CHECK(near(s.profit, shares * (100.99 - 99.01) + 100 * (99.99 - 100.01)));
  }
}

// What it sees in closing depends on the position, not on how much is there.
void counts_the_edge_of_its_own_shares() {
  PairArbitrage p = pair(0);
  p.quote(0, kReady + 2 * kSecond, around(990'000, 7));
  p.quote(0, kReady + 3 * kSecond, around(1'010'000));
  p.quote(0, kReady + 4 * kSecond, around(1'000'000));
  CHECK(p.stats().trades == 2 && p.stats().seen > 13 && p.stats().seen < 15);  // 1% of $1,400
}

void wants_the_edge_after_fees() {
  const auto trades = [](double edge, Price fee) {
    PairArbitrage::Settings settings;
    settings.edge = edge;
    settings.fee = fee;
    PairArbitrage p(settings);
    p.quote(0, kSecond, around(1'000'000));
    p.quote(1, kSecond, around(1'000'000));
    p.quote(0, kReady + 2 * kSecond, around(990'000));
    p.quote(0, kReady + 3 * kSecond, around(990'000, 999));
    return p.stats().trades;
  };
  // A gap of 1%, less half a spread on each side: 98 basis points.
  CHECK(trades(97e-4, 0) == 1 && trades(100e-4, 0) == 0);
  CHECK(trades(47e-4, 2500) == 1 && trades(50e-4, 2500) == 0);  // 25 cents for each share
}

// It trades at the prices that held when it arrived, or not at all.
void arrives_exactly_on_time() {
  for (const bool gone : {false, true}) {
    PairArbitrage p = pair(2 * kSecond);
    p.quote(0, kReady + 2 * kSecond, around(990'000));
    p.quote(0, kReady + 4 * kSecond - gone, around(1'000'000));
    p.quote(0, kReady + 9 * kSecond, around(1'000'000, 999));
    p.finish();
    CHECK(p.stats().trades == 1 && (p.stats().got < 0) == gone);
  }
  PairArbitrage p = pair(2 * kSecond);
  p.quote(0, kReady + 2 * kSecond, around(990'000));
  p.quote(0, kReady + 3 * kSecond, {0, 990'000, 0, 100});
  p.quote(0, kReady + 9 * kSecond, around(1'000'000));
  p.quote(0, kReady + 20 * kSecond, around(1'000'000, 999));
  CHECK(p.stats().trades == 0 && p.stats().volume == 0);
}

void closes_at_the_last_proper_prices() {
  PairArbitrage p = pair(0);
  p.quote(0, kReady + 2 * kSecond, around(990'000));
  p.quote(0, kReady + 3 * kSecond, around(1'000'000));
  p.quote(0, kReady + 4 * kSecond, {0, 1'000'100, 0, 100});  // nobody buys it now
  p.quote(1, kReady + 4 * kSecond, {999'900, 0, 100, 0});
  p.finish();
  CHECK(near(p.stats().profit, 10'000 / 99.0 * (99.99 - 99.01) + 100 * (99.99 - 100.01)));
}

void stays_out_without_a_reason() {
  PairArbitrage early = pair(0);  // knows no normal ratio yet
  early.quote(0, 100 * kSecond, around(990'000));
  early.quote(0, 101 * kSecond, around(1'000'000));
  early.finish();
  CHECK(early.stats().trades == 0);

  PairArbitrage small = pair(0);  // a gap of one cent does not cover the spreads
  small.quote(0, kReady + 2 * kSecond, around(999'900));
  small.quote(0, kReady + 3 * kSecond, around(1'000'000));
  CHECK(small.stats().trades == 0);

  PairArbitrage broken = pair(0);  // no proper market
  broken.quote(0, kReady + 2 * kSecond, {1'000'100, 990'000, 100, 100});
  broken.quote(0, kReady + 3 * kSecond, {0, 990'000, 0, 100});
  broken.quote(0, kReady + 4 * kSecond, {990'000, 0, 100, 0});
  broken.quote(0, kReady + 5 * kSecond, around(1'000'000));
  broken.quote(0, kReady + 6 * kSecond, around(1'000'000, 999));
  broken.finish();
  CHECK(broken.stats().trades == 0 && broken.stats().seen == 0);
}

// Two that never cost the same: only a change from the usual ratio counts.
void learns_the_usual_ratio() {
  PairArbitrage::Settings settings;
  PairArbitrage p(settings);
  p.quote(0, kSecond, around(6'000'000));
  p.quote(1, kSecond, around(1'000'000));
  p.quote(1, kReady + 2 * kSecond, around(1'000'000, 999));
  p.quote(1, kReady + 3 * kSecond, around(1'000'000));
  CHECK(p.stats().trades == 0);
  p.quote(1, kReady + 4 * kSecond, around(1'010'000));
  p.quote(1, kReady + 5 * kSecond, around(1'010'000, 999));
  CHECK(p.stats().trades == 1);
}

// After a change that lasts for `memory`, the average has gone 1 - 1/e of the way.
void forgets_the_old_ratio_slowly() {
  PairArbitrage p = pair(0);
  const std::uint64_t start = kReady + 2 * kSecond;
  p.quote(0, start, around(999'800));  // too small to trade on
  p.quote(0, start + kReady, around(990'000));
  p.quote(0, start + kReady + 1, around(1'000'000));
  const double usual = std::log(0.9998) * (1 - std::exp(-1));
  const double seen = std::log(99.99) - std::log(99.01) + usual;
  CHECK(p.stats().trades == 1 && near(p.stats().seen, seen * 10'000));
}

}  // namespace

int main() {
  earns_the_gap_if_it_is_instant();
  loses_when_it_comes_too_late();
  pays_fees_on_every_share();
  opens_no_more_than_is_there();
  closes_when_the_gap_turns_round();
  counts_the_edge_of_its_own_shares();
  wants_the_edge_after_fees();
  arrives_exactly_on_time();
  closes_at_the_last_proper_prices();
  stays_out_without_a_reason();
  learns_the_usual_ratio();
  forgets_the_old_ratio_slowly();
  std::cout << "pair arbitrage tests passed\n";
}
