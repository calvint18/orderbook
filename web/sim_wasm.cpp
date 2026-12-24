// What the pages in web/ call. Built into web/engine.js by web/build.sh.
#include <emscripten.h>

#include <string>

#include "orderbook/market_sim.hpp"
#include "orderbook/trading_day.hpp"

using namespace orderbook;

namespace {
std::string text;  // the latest one returned
}

extern "C" {
EMSCRIPTEN_KEEPALIVE MarketSim* sim_new(unsigned seed) { return new MarketSim(seed); }
EMSCRIPTEN_KEEPALIVE void sim_free(MarketSim* sim) { delete sim; }
EMSCRIPTEN_KEEPALIVE void sim_step(MarketSim* sim, int count) { sim->step(count); }
EMSCRIPTEN_KEEPALIVE void sim_active(MarketSim* sim, int trader, int active) {
  sim->set_active(static_cast<TraderId>(trader), active != 0);
}
EMSCRIPTEN_KEEPALIVE void sim_news(MarketSim* sim, int cents) { sim->news(cents); }
EMSCRIPTEN_KEEPALIVE void sim_fund(MarketSim* sim, unsigned shares) { sim->fund_sells(shares); }
EMSCRIPTEN_KEEPALIVE void sim_halt(MarketSim* sim, int steps) { sim->halt(steps); }
EMSCRIPTEN_KEEPALIVE double sim_requests(MarketSim* sim) {
  return static_cast<double>(sim->requests());
}
EMSCRIPTEN_KEEPALIVE double sim_mid(MarketSim* sim) { return sim->mid(); }
EMSCRIPTEN_KEEPALIVE double sim_value(MarketSim* sim) { return sim->value(); }
EMSCRIPTEN_KEEPALIVE int sim_cancel(MarketSim* sim, double id) {
  return sim->cancel(static_cast<OrderId>(id));
}
// Returns [accepted, filled, resting].
EMSCRIPTEN_KEEPALIVE const char* sim_place(MarketSim* sim, int sell, int market, int price,
                                           unsigned quantity) {
  const Result r = sim->place(sell ? Side::Sell : Side::Buy,
                              market ? OrderType::Market : OrderType::Limit, price, quantity);
  text = "[" + std::to_string(r.ok()) + "," + std::to_string(r.filled) + "," +
         std::to_string(r.resting) + "]";
  return text.c_str();
}
// Tournament days, which web/tournament.html runs again from the saved decisions.
EMSCRIPTEN_KEEPALIVE TradingDay* day_new(unsigned seed) { return new TradingDay(seed); }
EMSCRIPTEN_KEEPALIVE void day_free(TradingDay* day) { delete day; }
EMSCRIPTEN_KEEPALIVE void day_step(TradingDay* day, int count) { day->step(count); }
EMSCRIPTEN_KEEPALIVE void day_plan(TradingDay* day, int agent, int target, int urgency, int limit,
                                   int spread, int size, int delay) {
  day->set_plan(static_cast<std::size_t>(agent),
                {target, static_cast<TradingDay::Urgency>(urgency), limit, spread,
                 static_cast<Quantity>(size)},
                delay);
}
EMSCRIPTEN_KEEPALIVE const char* day_json(TradingDay* day) {
  text = day->json(true);
  return text.c_str();
}
EMSCRIPTEN_KEEPALIVE const char* sim_json(MarketSim* sim) {
  text = sim->json();
  return text.c_str();
}
}
