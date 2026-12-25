#include "orderbook/fast_path.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>

namespace orderbook {

namespace {

template <class Stock>
std::vector<Stock> read(std::istream& in) {
  std::vector<Stock> models;
  for (std::string line; std::getline(in, line);) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream fields(line);
    Stock m;
    fields >> m.symbol;
    for (std::size_t i = 0; i < m.model.weights.size(); ++i) {
      fields >> m.model.weights[i] >> m.model.limits[i];
      if (!fields || !std::isfinite(m.model.weights[i]) || !(m.model.limits[i] >= 0)) {
        throw std::runtime_error("not a valid model: " + line.substr(0, 40));
      }
    }
    std::string more;
    if (fields >> more) throw std::runtime_error("too many numbers for " + m.symbol);
    models.push_back(m);
  }
  return models;
}

}  // namespace

std::vector<StockModel> read_models(std::istream& in) { return read<StockModel>(in); }
std::vector<StockFillModel> read_fill_models(std::istream& in) { return read<StockFillModel>(in); }

FastPath::FastPath(const Settings& settings, const std::vector<StockFillModel>& models)
    : settings_(settings), models_(models), risk_(settings.limits, models.size()) {
  stocks_.reserve(models.size());
  orders_.reserve(1 << 12);
}

void FastPath::listen(std::uint16_t locate, const std::string& symbol) {
  for (const StockFillModel& m : models_) {
    if (m.symbol != symbol || index_[locate] != 0 || stocks_.size() == models_.size()) continue;
    Stock& s = stocks_.emplace_back();
    s.model = m.model;
    s.symbol.fill(' ');
    std::copy_n(symbol.begin(), std::min<std::size_t>(symbol.size(), 8), s.symbol.begin());
    for (Working& w : s.working) w.maybe.reserve(64);
    index_[locate] = static_cast<std::uint16_t>(stocks_.size());
    if (symbol == "SPY") spy_ = index_[locate];
    if (symbol == "QQQ") qqq_ = index_[locate];
  }
}

// Moves the order on this side to another price, or enters or cancels it.
std::size_t FastPath::change(std::size_t stock, Stock& s, Side side, Price price,
                             std::uint64_t time, OrderMessage& out) {
  Working& w = s.working[static_cast<int>(side)];
  bool enters = price != 0;
  // Until the exchange confirms that the old order is gone, both count.
  if (enters && risk_.send(stock, side, price, settings_.shares, time) != RiskGate::Verdict::Pass) {
    ++refused_;
    enters = false;
    if (w.price == 0) return 0;  // otherwise at least take the old order away
  }
  if (!enters) {
    out.cancel(w.reference);
    w.price = 0;
    w.busy = true;
    return 1;
  }
  const std::uint32_t reference = ++reference_;
  orders_[reference] = {static_cast<std::uint32_t>(stock), side, settings_.shares};
  if (w.price != 0) out.replace(w.reference, reference, settings_.shares, price);
  else out.enter(reference, side, s.symbol, settings_.shares, price);
  reset(w);
  w.price = price;
  w.reference = reference;
  w.busy = true;
  w.left = settings_.shares;
  return 1;
}

std::vector<std::uint32_t> FastPath::open_references() const {
  std::vector<std::uint32_t> all;
  for (const auto& [reference, order] : orders_) all.push_back(reference);
  std::sort(all.begin(), all.end());
  return all;
}

void FastPath::accepted(std::uint32_t reference, OrderId id) {
  const auto found = orders_.find(reference);
  if (found == orders_.end()) return;
  Stock& s = stocks_[found->second.stock];
  Working& w = s.working[static_cast<int>(found->second.side)];
  if (w.reference != reference || w.price == 0) return;
  w.busy = false;
  w.id = id;
  // The feed and this message can come in either order.
  w.shown = false;
  w.ahead = static_cast<std::int64_t>(s.book.shares_at(found->second.side, w.price));
  for (const auto& maybe : w.maybe) {
    if (maybe.id != id) continue;
    w.shown = true;
    w.ahead = std::max<std::int64_t>(maybe.ahead, 0);
  }
  w.maybe.clear();
}

void FastPath::filled(std::uint32_t reference, Price price, Quantity shares, std::int64_t fee) {
  const auto found = orders_.find(reference);
  if (found == orders_.end() || shares > found->second.left) {
    risk_.stop();  // the exchange and this program disagree
    return;
  }
  risk_.filled(found->second.stock, found->second.side, price, shares, fee);
  found->second.left -= shares;
  traded_ += shares;
  Working& w = stocks_[found->second.stock].working[static_cast<int>(found->second.side)];
  if (w.reference == reference) w.left = found->second.left;
  if (found->second.left == 0) closed(reference);
}

void FastPath::closed(std::uint32_t reference) {
  const auto found = orders_.find(reference);
  if (found == orders_.end()) return;
  const Sent order = found->second;
  orders_.erase(found);
  if (order.left) risk_.closed(order.stock, order.side, order.left);
  Working& w = stocks_[order.stock].working[static_cast<int>(order.side)];
  if (w.reference == reference) reset(w);
}

}  // namespace orderbook
