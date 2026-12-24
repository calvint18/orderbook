// Runs one trading day for arena/tournament.py, which decides for the competitors.
//   arena <seed>          reads commands, and answers each of these with a line of JSON:
//     until <step>        trades up to that step, or to the next headline if sooner
//     minutes             one-minute prices so far: [open, high, low, close, volume]
//     result              the day's news with its real effect, and checks
//   and without an answer:
//     plan <competitor> <target> <passive|normal|aggressive> <limit> <spread> <size> <delay>
//   arena stats <days>    compares simulated days with the numbers of itch_stats
#include <iostream>
#include <sstream>
#include <string>

#include "orderbook/trading_day.hpp"

using namespace orderbook;

int main(int argc, char** argv) {
  const std::string first = argc > 1 ? argv[1] : "";
  if (first == "stats") {
    MarketStats::header(std::cout);
    const int days = argc > 2 ? std::stoi(argv[2]) : 10;
    for (int seed = 1; seed <= days; ++seed) {
      TradingDay day(static_cast<std::uint32_t>(seed));
      while (!day.done()) day.step(10'000);
      day.stats().print(std::cout, "day " + std::to_string(seed));
    }
    return 0;
  }
  if (first.empty() || first.find_first_not_of("0123456789") != std::string::npos) {
    std::cerr << "usage: arena <seed> | arena stats <days>\n";
    return 2;
  }
  TradingDay day(static_cast<std::uint32_t>(std::stoul(first)));
  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream in(line);
    std::string command;
    in >> command;
    if (command == "until") {
      int step = 0;
      in >> step;
      const auto headlines = [&] {
        int count = 0;
        for (const auto& n : day.news()) count += n.step < day.now();
        return count;
      };
      const int known = headlines();
      while (!day.done() && day.now() < step && headlines() == known) day.step();
      if (step > TradingDay::kSteps) day.step();  // the closing auction
      std::cout << day.json() << std::endl;
    } else if (command == "minutes") {
      std::cout << '[';
      bool comma = false;
      for (const auto& bar : day.minutes()) {
        std::cout << (comma ? "," : "") << '[' << bar.open << ',' << bar.high << ',' << bar.low
                  << ',' << bar.close << ',' << bar.volume << ']';
        comma = true;
      }
      std::cout << ']' << std::endl;
    } else if (command == "result") {
      std::cout << "{\"balanced\":" << (day.balanced() ? "true" : "false")
                << ",\"requests\":" << day.requests() << ",\"trades\":" << day.trades()
                << ",\"news\":[";
      bool comma = false;
      for (const auto& n : day.news()) {
        std::cout << (comma ? "," : "") << '[' << n.step << ",\"" << n.headline << "\"," << n.effect
                  << ']';
        comma = true;
      }
      std::cout << "]}" << std::endl;
    } else if (command == "plan") {
      std::size_t agent = 0;
      std::string urgency;
      TradingDay::Plan plan;
      int delay = 0;
      in >> agent >> plan.target >> urgency >> plan.limit >> plan.quote_spread >> plan.quote_size >>
          delay;
      if (!in || agent >= TradingDay::kAgents) {
        std::cerr << "bad plan: " << line << '\n';
        return 1;
      }
      plan.urgency = urgency == "passive"      ? TradingDay::Urgency::Passive
                     : urgency == "aggressive" ? TradingDay::Urgency::Aggressive
                                               : TradingDay::Urgency::Normal;
      day.set_plan(agent, plan, delay);
    } else {
      std::cerr << "unknown command: " << line << '\n';
      return 1;
    }
  }
}
