#include <map>
#include <random>

#include "check.hpp"
#include "orderbook/risk.hpp"

using namespace orderbook;
using Verdict = RiskGate::Verdict;

namespace {

constexpr std::uint64_t kSecond = 1'000'000'000;

void each_limit() {
  RiskGate::Limits limits;
  limits.order_shares = 500;
  limits.order_value = 40'000'0000;  // 400 shares at $100
  limits.position = 600;
  limits.gross_value = 70'000'0000;
  limits.orders_per_second = 3;
  limits.loss = 1'000'0000;
  RiskGate gate(limits, 2);
  const Price dollar = 10'000, p = 100 * dollar;
  CHECK(gate.send(0, Side::Buy, p, 100, 1) == Verdict::StaleQuote);  // no quote yet
  gate.quote(0, p, 1);
  gate.quote(1, p, 1);
  CHECK(gate.send(0, Side::Buy, p, 0, 1) == Verdict::OrderSize);
  CHECK(gate.send(0, Side::Buy, p, 501, 1) == Verdict::OrderSize);
  CHECK(gate.send(0, Side::Buy, p, 401, 1) == Verdict::OrderValue);
  CHECK(gate.send(0, Side::Buy, p + dollar + 1, 100, 1) == Verdict::Collar);  // 1% is the limit
  CHECK(gate.send(0, Side::Sell, p - dollar - 1, 100, 1) == Verdict::Collar);
  CHECK(gate.send(0, Side::Buy, p, 100, 2 + kSecond) == Verdict::StaleQuote);
  CHECK(gate.send(0, Side::Buy, p, 400, 1) == Verdict::Pass);
  CHECK(gate.send(0, Side::Buy, p, 201, 1) == Verdict::Position);  // the open order counts
  CHECK(gate.send(1, Side::Sell, p, 301, 1) == Verdict::GrossValue);
  CHECK(gate.send(1, Side::Sell, p, 300, 1) == Verdict::Pass);
  CHECK(gate.send(0, Side::Sell, p, 100, 1) == Verdict::Pass);  // cannot raise the total
  CHECK(gate.send(0, Side::Sell, p, 1, kSecond) == Verdict::TooMany);
  CHECK(gate.send(0, Side::Sell, p, 1, kSecond + 1) == Verdict::Pass);

  gate.filled(0, Side::Buy, p, 400);
  gate.closed(0, Side::Sell, 101);
  gate.closed(1, Side::Sell, 300);
  CHECK(gate.position(0) == 400 && gate.gross() == 400 * p && gate.profit() == 0);
  gate.quote(0, p - 2 * dollar, 2 * kSecond);
  CHECK(!gate.stopped() && gate.profit() == -800 * dollar);
  gate.quote(0, p - 5 * dollar / 2, 2 * kSecond);
  CHECK(gate.stopped());
  gate.quote(0, p + dollar, 2 * kSecond);  // recovering does not start it again
  CHECK(gate.send(0, Side::Sell, p, 100, 2 * kSecond) == Verdict::Stopped);
}

// Whatever the strategy asks for and however its orders fill, nothing that
// could fill may break a limit. Checked against a plain recount.
void never_exceeded(unsigned seed) {
  std::mt19937 random(seed);
  const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
  RiskGate::Limits limits;
  limits.position = 1'500;
  limits.gross_value = 300'000'0000;
  limits.orders_per_second = 40;
  limits.loss = 3'000'0000;
  RiskGate gate(limits, 3);
  struct Open { std::size_t stock; Side side; Price price; Quantity shares; };
  std::vector<Open> open;
  std::int64_t position[3] = {}, cash = 0;
  Price middle[3] = {50'0000, 100'0000, 200'0000};
  std::vector<std::uint64_t> sends;
  std::uint64_t now = 0;
  int passed = 0;
  bool stopped = false;
  std::int64_t last_gross = 0;
  for (int step = 0; step < 100'000; ++step) {
    now += static_cast<std::uint64_t>(pick(2'000'000));
    const auto s = static_cast<std::size_t>(pick(3));
    const int what = pick(10);
    bool sent = false;
    if (what < 3 || middle[s] == 0 || step < 3) {
      const auto k = step < 3 ? static_cast<std::size_t>(step) : s;
      middle[k] += pick(401) - 200;
      gate.quote(k, middle[k], now);
    } else if (what < 7) {
      const Side side = pick(2) ? Side::Buy : Side::Sell;
      const auto shares = static_cast<Quantity>(pick(1'100));
      const Price price = middle[s] + pick(20'001) - 10'000;
      if (gate.send(s, side, price, shares, now) == Verdict::Pass) {
        CHECK(!stopped);
        CHECK(shares > 0 && shares <= limits.order_shares);
        CHECK(std::abs(price - middle[s]) * 100 <= middle[s]);
        open.push_back({s, side, price, shares});
        sends.push_back(now);
        const auto n = sends.size();
        CHECK(n <= 40 || sends[n - 41] + kSecond <= now);
        ++passed;
        sent = true;
      }
    } else if (!open.empty()) {
      const auto i = static_cast<std::size_t>(pick(static_cast<int>(open.size())));
      Open& o = open[i];
      const auto part = static_cast<Quantity>(1 + pick(static_cast<int>(o.shares)));
      if (what == 7) {
        gate.closed(o.stock, o.side, part);
      } else {
        const std::int64_t change = o.side == Side::Buy ? part : -std::int64_t{part};
        gate.filled(o.stock, o.side, o.price, part, 30 * part);
        position[o.stock] += change;
        cash -= change * o.price + 30 * part;
      }
      if ((o.shares -= part) == 0) open.erase(open.begin() + static_cast<std::ptrdiff_t>(i));
    }
    std::int64_t gross = 0, value = cash;
    for (std::size_t k = 0; k < 3; ++k) {
      std::int64_t most = position[k], least = position[k];
      for (const Open& o : open) {
        if (o.stock != k) continue;
        if (o.side == Side::Buy) most += o.shares;
        else least -= o.shares;
      }
      CHECK(most <= limits.position && least >= -limits.position);
      gross += std::max(most, -least) * middle[k];
      value += position[k] * middle[k];
      CHECK(gate.position(k) == position[k]);
    }
    if (step >= 3) {
      CHECK(gate.gross() == gross);
      CHECK(gate.profit() == value);
      // Prices can carry the total past its limit, but an order cannot.
      if (sent && gross > last_gross) CHECK(gross <= limits.gross_value);
      last_gross = gross;
      stopped = stopped || value <= -limits.loss;
      CHECK(gate.stopped() == stopped);
    }
  }
  CHECK(passed > 100);
}

}  // namespace

int main() {
  each_limit();
  for (unsigned seed = 1; seed <= 8; ++seed) never_exceeded(seed);
}
