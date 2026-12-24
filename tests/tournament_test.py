"""Plays a free tournament twice: tournament_test.py <arena program>"""
import json
import pathlib
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(root / "arena"))
import tournament

outcomes = []
for _ in range(2):
    with tempfile.TemporaryDirectory() as folder:
        run = [sys.executable, str(root / "arena/tournament.py"), "--name", "check", "--through", "nobody",
               "--days", "1", "--program", sys.argv[1], "--results", folder]
        subprocess.run(run, check=True, capture_output=True, timeout=300)
        outcomes.append(json.loads((pathlib.Path(folder) / "check.json").read_text()))
        assert json.loads((pathlib.Path(folder) / "index.json").read_text()) == ["check"]
        again = subprocess.run(run, capture_output=True, text=True)
        assert again.returncode and "already exists" in again.stderr, "results are never overwritten"

first, second = outcomes
assert first == second, "the same name must give the same tournament"
assert 0 < first["failures"] < first["decisions"] / 5
for day in first["days"]:
    assert len(day["minutes"]) == 390 and day["curve"][-1][0] == 234_000
    assert [round(f["profit"]) for f in day["final"]] == day["curve"][-1][1:]
    for d in day["decisions"]:
        assert abs(d["target_shares"]) <= 40_000 and len(d.get("note", "")) <= 500

wild = {"target_shares": 1e18, "urgency": "now", "price_limit": -5, "quote_cents": -1,
        "quote_shares": 1e9, "reason": "r" * 9999, "note": ""}
safe = tournament.tidy(wild, 1000)
assert (safe["target_shares"], safe["urgency"], safe["price_limit"], safe["quote_cents"],
        safe["quote_shares"], len(safe["reason"])) == (1000, "normal", 0, 0, 2000, 500)
print("ok")
