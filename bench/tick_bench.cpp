// Times the software path from a market data message to an order:
//   tick_bench <day.itch> <models.txt>
//
// Every message is timed on its own, from the raw bytes to the finished order
// message. The network and its driver are not included. The file is in memory
// and read back to back, so the caches are warmer than on a quiet live feed.
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#ifdef __linux__
#include <sched.h>
#endif
#if defined(__x86_64__)
#include <x86intrin.h>
#endif

#include "orderbook/fast_path.hpp"
#include "orderbook/itch.hpp"

using namespace orderbook;
using Clock = std::chrono::steady_clock;

namespace {

#if defined(__x86_64__)
std::uint64_t ticks() {
  unsigned int cpu;
  const std::uint64_t now = __rdtscp(&cpu);
  _mm_lfence();
  return now;
}
#else
std::uint64_t ticks() { return static_cast<std::uint64_t>(Clock::now().time_since_epoch().count()); }
#endif

void report(const char* name, std::vector<std::uint32_t>& t, double ns) {
  if (t.empty()) return;
  std::sort(t.begin(), t.end());
  const auto at = [&](double p) {
    return static_cast<double>(t[static_cast<std::size_t>(p * static_cast<double>(t.size() - 1))]) * ns;
  };
  std::cout << std::left << std::setw(16) << name << std::right << std::setw(10) << t.size()
            << "  p50 " << std::setw(5) << at(.5) << "  p90 " << std::setw(5) << at(.9) << "  p99 "
            << std::setw(5) << at(.99) << "  p99.9 " << std::setw(6) << at(.999) << "  max "
            << at(1) << '\n';
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: tick_bench <day.itch> <models.txt>\n";
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary), model_file(argv[2]);
  if (!in || !model_file) {
    std::cerr << "cannot open the files\n";
    return 1;
  }
  const auto models = read_fill_models(model_file);
  std::vector<unsigned char> bytes;
  std::vector<std::size_t> messages;
  std::vector<std::pair<std::uint16_t, std::string>> names;
  read_itch(in, [&](std::span<const unsigned char> m) {
    if (m.empty()) return;
    if (m[0] == 'R') {
      if (const auto event = decode_itch(m)) names.emplace_back(event->locate, event->symbol);
    }
    if (m.size() != fast_itch::itch_size(m[0])) return;
    messages.push_back(bytes.size());
    bytes.insert(bytes.end(), m.begin(), m.end());
  });
  bytes.resize(bytes.size() + 64);
#ifdef __linux__
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(sched_getcpu(), &cpus);
  if (sched_setaffinity(0, sizeof cpus, &cpus) != 0) std::cout << "warning: not pinned\n";
#endif

  FastPath::Settings settings;
  // Nothing is filled here, and the exchange answers at once.
  const auto answer = [](FastPath& path, const OrderMessage& m) {
    const auto reference = [&](std::size_t at) { return fast_itch::load<std::uint32_t>(&m.bytes[at]); };
    if (m.type() != 'O') path.closed(reference(1));
    if (m.type() != 'X') path.accepted(reference(m.type() == 'O' ? 1 : 5), 0);
  };
  std::uint64_t check = 0;
  // Without a clock around each message.
  std::vector<double> runs;
  for (int run = 0; run < 3; ++run) {
    FastPath path(settings, models);
    for (const auto& [locate, name] : names) path.listen(locate, name);
    const auto start = Clock::now();
    for (const std::size_t at : messages) {
      const unsigned char* m = &bytes[at];
      for (const OrderMessage& order : path.message(m)) {
        check += order.bytes[4];
        answer(path, order);
      }
    }
    runs.push_back(std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
                   static_cast<double>(messages.size()));
  }
  std::sort(runs.begin(), runs.end());

  const auto wall = Clock::now();
  const std::uint64_t begin = ticks();
  FastPath path(settings, models);
  for (const auto& [locate, name] : names) path.listen(locate, name);
  std::vector<std::uint32_t> quiet, sent, clock;
  quiet.reserve(messages.size());
  for (const std::size_t at : messages) {
    const unsigned char* m = &bytes[at];
    const std::uint64_t start = ticks();
    const auto orders = path.message(m);
    const auto time = static_cast<std::uint32_t>(ticks() - start);
    (orders.empty() ? quiet : sent).push_back(time);
    for (const OrderMessage& order : orders) answer(path, order);
  }
  const double ns = std::chrono::duration<double, std::nano>(Clock::now() - wall).count() /
                    static_cast<double>(ticks() - begin);
  for (int i = 0; i < 100'000; ++i) {
    const std::uint64_t start = ticks();
    clock.push_back(static_cast<std::uint32_t>(ticks() - start));
  }
  std::cout << std::fixed << std::setprecision(0) << messages.size() << " messages, "
            << path.predictions() << " predictions, " << sent.size() << " led to orders\n"
            << "average " << std::setprecision(1) << runs[1] << " ns a message ["
            << runs.front() << " - " << runs.back() << "]\n"
            << std::setprecision(0) << "ns, clock included:\n";
  report("no order", quiet, ns);
  report("order or cancel", sent, ns);
  report("clock alone", clock, ns);
  std::cout << "(checksum " << check << ")\n";
}
