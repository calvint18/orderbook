"""Puts one deliberate bug at a time into a copy of the order book, and checks
that the unit test or the random test fails. Needs Python 3 and a C++ compiler.

    python3 tests/deliberate_bugs.py [number of compilers at a time]

Real Nasdaq data does not cover these rules, so the tests are all there is. These
bugs are a sample: they show what the tests notice, not that they notice everything.
"""
import concurrent.futures
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
CPP, HPP = "src/order_book.cpp", "include/orderbook/order_book.hpp"
COMPILE = [os.environ.get("CXX", "c++"), "-std=c++20", "-O1", "-w"]

# What goes wrong, the file, the line as it is, and the line with the bug.
BUGS = [
    ("stop: a new buy stop misses a trade at exactly its price", CPP,
     "*last_trade_ >= order.stop_price", "*last_trade_ > order.stop_price"),
    ("stop: a new sell stop misses a trade at exactly its price", CPP,
     "*last_trade_ <= order.stop_price", "*last_trade_ < order.stop_price"),
    ("stop: a waiting buy stop misses a trade at exactly its price", CPP,
     "return stop <= high;", "return stop < high;"),
    ("stop: a waiting sell stop misses a trade at exactly its price", CPP,
     "return stop >= low;", "return stop > low;"),
    ("stop: a price passed partway through a sweep down is missed", CPP,
     "low = std::min(low, trades_[i].price);", "low = trades_[i].price;"),
    ("stop: a price passed partway through a sweep up is missed", CPP,
     "high = std::max(high, trades_[i].price);", "high = trades_[i].price;"),
    ("stop: the newest at a price runs first", HPP,
     "return a.sequence < b.sequence;", "return a.sequence > b.sequence;"),
    ("stop: the furthest price runs first", HPP,
     "(side == Side::Buy) == (a.price < b.price)", "(side == Side::Buy) != (a.price < b.price)"),
    ("stop: a stop-limit forgets its limit", CPP,
     "order.type == OrderType::Stop ? OrderType::Market : OrderType::Limit;", "OrderType::Market;"),
    ("stop: one stop cannot set off another", CPP,
     "    collect_stops(first_trade);\n", "\n"),
    ("stop: the first trade of a sweep counts as the last", CPP,
     "last_trade_ = trades_.back().price;", "last_trade_ = trades_[first_trade].price;"),
    ("stop: fills by the stops that an order set off are not reported to it", CPP,
     "if (trades_[i].maker == order.id) result.filled += trades_[i].quantity;", ";"),
    ("stop: the id of a waiting stop can be used twice", CPP,
     "return index_.find(id) != kNone || (!stop_index_.empty() && stop_index_.contains(id));",
     "return index_.find(id) != kNone;"),
    ("stop: a waiting stop has no owner", CPP,
     "return (side == Side::Buy ? buy_stops_ : sell_stops_).at(key).trader;", "return 0;"),
    ("stop: the stop price is cut to 32 bits", CPP,
     "StopKey key{order.stop_price,", "StopKey key{static_cast<std::int32_t>(order.stop_price),"),
    ("stop: a saved book may use an id twice", CPP,
     "order.quantity == 0 || book.exists(order.id)) {", "order.quantity == 0) {"),
    ("stop: a saved book may have another order waiting", CPP,
     "if (!is_stop(order) || order.quantity == 0 ||", "if (order.quantity == 0 ||"),
    ("iceberg: a new slice keeps its place in the queue", CPP,
     "    order.hidden -= order.quantity;\n    insert_before(slot, kNone);",
     "    order.hidden -= order.quantity;\n    insert_before(slot, levels_[order.level].head);"),
    ("iceberg: the second slice shows everything", CPP,
     "order.quantity = std::min(order.display, order.hidden);", "order.quantity = order.hidden;"),
    ("iceberg: the first slice shows everything", CPP,
     "order.display == 0 ? quantity : std::min(order.display, quantity);", "quantity;"),
    ("iceberg: a smaller size leaves the old hidden total on the level", CPP,
     "    levels_[order.level].hidden -= from_hidden;\n", "\n"),
    ("iceberg: the largest allowed number of slices is refused", CPP,
     "quantity <= TotalQuantity{display} * kMaxIcebergSlices", "quantity < TotalQuantity{display} * kMaxIcebergSlices"),
    ("iceberg: one slice too many is allowed", CPP,
     "quantity <= TotalQuantity{display} * kMaxIcebergSlices", "quantity <= TotalQuantity{display} * (kMaxIcebergSlices + 1)"),
    ("iceberg: a last, partial slice does not count", CPP,
     "quantity <= TotalQuantity{display} * kMaxIcebergSlices", "quantity / display <= kMaxIcebergSlices"),
    ("iceberg: the limit on slices overflows", CPP,
     "quantity <= TotalQuantity{display} * kMaxIcebergSlices", "quantity <= display * kMaxIcebergSlices"),
    ("iceberg: restore() allows any number of slices", CPP,
     "  if (!valid_display(order.display, order.quantity)) return Status::InvalidDisplay;\n", "\n"),
    ("iceberg: a saved book may show more than the display size", CPP,
     "displayed <= most &&", ""),
    ("iceberg: a change of price shows the whole order", CPP,
     "  replacement.display = order.display;\n", "\n"),
    ("iceberg: a reloaded book forgets what a level hides", CPP,
     "    book.levels_[entry.level].hidden += traded;\n", "\n"),
    ("FOK: refused when exactly enough is there", CPP,
     "return available >= order.quantity;", "return available > order.quantity;"),
    ("FOK: hidden shares do not count", CPP,
     "available += level.quantity + level.hidden;", "available += level.quantity;"),
    ("FOK: hidden shares do not count for a named trader", CPP,
     "      available += hidden;\n", "\n"),
    ("FOK: hidden shares count before a trader's own order is met", CPP,
     "hidden += pool_[slot].hidden;", "available += pool_[slot].hidden;"),
    ("FOK: shares beyond the limit price count", CPP,
     "if (!crosses(order, ref.price)) return false;", ""),
    ("FOK: a trader's own shares count", CPP,
     "if (!is_self_trade(order, pool_[slot].trader)) {", "if (true) {"),
    ("FOK: looks past the trader's own order, where matching would stop", CPP,
     "return false;  // matching would stop here", ""),
    ("FOK: a level with more than 2^32 shares overflows", CPP,
     "  TotalQuantity available = 0;", "  Quantity available = 0;"),
    ("FOK: hidden shares at a level overflow", HPP,
     "TotalQuantity hidden = 0;", "Quantity hidden = 0;"),
    ("FOK: hidden shares overflow for a named trader", CPP,
     "      TotalQuantity hidden = 0;", "      Quantity hidden = 0;"),
    ("self-trade: only 16 bits of the trader count", CPP,
     "taker.trader == maker;", "static_cast<std::uint16_t>(taker.trader) == static_cast<std::uint16_t>(maker);"),
    ("self-trade: two anonymous orders count as one trader", CPP,
     "return taker.trader != 0 && taker.trader == maker;", "return taker.trader == maker;"),
    ("self-trade: cancels the wrong one of the two", CPP,
     "      if (is_self_trade(order, maker.trader)) {\n        if (order.self_trade == SelfTrade::CancelIncoming) {",
     "      if (is_self_trade(order, maker.trader)) {\n        if (order.self_trade != SelfTrade::CancelIncoming) {"),
    ("self-trade: the rest of a cancelled order stays on the book", CPP,
     "may_rest(order.type) && !result.self_trade", "may_rest(order.type)"),
    ("self-trade: a cancelled resting order is not reported", CPP,
     "        cancelled_.push_back({maker.id, maker.trader});\n", "\n"),
    ("self-trade: a changed order forgets which of the two to cancel", CPP,
     "  replacement.self_trade = order.self_trade;\n", "\n"),
    ("self-trade: a changed order forgets its trader", CPP,
     "  replacement.trader = order.trader;\n", "\n"),
]


def run(command, **options):
    return subprocess.run(command, capture_output=True, text=True, **options)


def compiled(source, include, output):
    result = run([*COMPILE, "-c", str(source), "-I", str(include), "-I", str(ROOT / "tests"), "-o", str(output)])
    if result.returncode:
        raise SystemExit(f"{source} does not compile:\n{result.stderr}")
    return output


def noticed_by(folder, bug=None, ready=None):
    """Builds the tests with this bug. Returns the ones that fail. `ready` has the
    compiled tests, which still fit if the bug is not in the header."""
    shutil.copytree(ROOT / "include", folder / "include")
    (folder / "src").mkdir()
    shutil.copy(ROOT / CPP, folder / CPP)
    if bug:
        what, file, line, broken = bug
        text = (folder / file).read_text()
        if text.count(line) != 1:
            raise SystemExit(f"{what}: the line is in {file} {text.count(line)} times, not once. Update this bug.")
        (folder / file).write_text(text.replace(line, broken))
    book = compiled(folder / CPP, folder / "include", folder / "book.o")
    failed = []
    for name, arguments in ("unit_tests", []), ("fuzz_test", ["25"]):
        reuse = ready and bug[1] == CPP
        test = ready / f"{name}.o" if reuse else compiled(ROOT / f"tests/{name}.cpp", folder / "include", folder / f"{name}.o")
        linked = run([*COMPILE, str(test), str(book), "-o", str(folder / name)])
        if linked.returncode:
            raise SystemExit(linked.stderr)
        try:
            code = run([str(folder / name), *arguments], timeout=120).returncode
            if code:  # a CHECK that fails exits with 1
                failed.append(name if code == 1 else f"{name} crashed")
        except subprocess.TimeoutExpired:
            failed.append(f"{name} never ended")
    return failed


def main():
    jobs = int(sys.argv[1]) if len(sys.argv) > 1 else os.cpu_count()
    with tempfile.TemporaryDirectory() as folder, concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        folders = [pathlib.Path(folder) / str(i) for i in range(len(BUGS) + 1)]
        for f in folders:
            f.mkdir()
        if failed := noticed_by(folders[0]):
            raise SystemExit(f"these fail without any bug: {failed}")
        results = list(pool.map(noticed_by, folders[1:], BUGS, [folders[0]] * len(BUGS)))
    for (what, *_), failed in zip(BUGS, results):
        print(f"{'caught' if failed else 'MISSED'}  {what}" + (f"  [{', '.join(failed)}]" if failed else ""))
    missed = results.count([])
    print(f"{len(BUGS) - missed} of {len(BUGS)} deliberate bugs caught")
    return 1 if missed else 0


if __name__ == "__main__":
    sys.exit(main())
