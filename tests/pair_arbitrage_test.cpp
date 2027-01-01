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

void trades_no_more_than_is_there() {
  PairArbitrage p = pair(0);
  p.quote(0, kReady + 2 * kSecond, around(990'000, 7));
  p.quote(0, kReady + 3 * kSecond, around(990'000, 8));
  p.finish();
  CHECK(near(p.stats().volume, 4 * 7 * 99.0));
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
  broken.quote(0, kReady + 4 * kSecond, around(1'000'000));
  broken.finish();
  CHECK(broken.stats().trades == 0);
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

}  // namespace

int main() {
  earns_the_gap_if_it_is_instant();
  loses_when_it_comes_too_late();
  pays_fees_on_every_share();
  trades_no_more_than_is_there();
  stays_out_without_a_reason();
  learns_the_usual_ratio();
  std::cout << "pair arbitrage tests passed\n";
}
