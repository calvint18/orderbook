"""The parts of arena/tournament.py that need no market: python3 -m pytest"""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "arena"))
import tournament


def plan(**changes):
    return {"reason": "r", "target_shares": 100, "urgency": "normal", "price_limit": 0,
            "quote_cents": 0, "quote_shares": 0, "note": "", **changes}


def test_wild_answers_are_kept_in_range():
    tidy = tournament.tidy(plan(target_shares=10**12, urgency="now!", price_limit=-5, quote_cents=999,
                                quote_shares=-1, reason="x" * 900, note="y" * 900), 5000)
    assert tidy["target_shares"] == 5000 and tidy["urgency"] == "normal"
    assert tidy["price_limit"] == 0 and tidy["quote_cents"] == 200 and tidy["quote_shares"] == 0
    assert len(tidy["reason"]) == len(tidy["note"]) == 500
    assert tournament.tidy(plan(target_shares=-10**12), 5000)["target_shares"] == -5000


def test_prices_are_sent_in_cents():
    tidy = tournament.tidy(plan(price_limit=101.29, quote_cents=2, quote_shares=300), 5000)
    assert tournament.command(3, tidy, 50) == "plan 3 100 normal 10129 2 300 50"


def test_clock():
    assert tournament.clock(0) == "9:30:00"
    assert tournament.clock(tournament.STEPS) == "16:00:00"


def test_table_ranks_by_average_profit():
    day = lambda a, b: {"final": [{"name": "A", "profit": a}, {"name": "B", "profit": b}]}
    first, second = tournament.table([day(10, 30), day(-10, 10)])
    assert (first["name"], first["average"], first["best_days"], first["days"]) == ("B", 20, 2, [30, 10])
    assert (second["name"], second["average"], second["error"]) == ("A", 0, 10)
