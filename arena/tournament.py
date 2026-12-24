#!/usr/bin/env python3
"""Runs a trading tournament between AI models on the order book in this repository.

  arena/tournament.py --name 2026-W52                    uses your Claude plan, through the claude command
  arena/tournament.py --name 2026-W52 --through api      uses an API key (pip install anthropic)
  arena/tournament.py --name test --through nobody       free: made-up decisions, to test the rest

Every competitor starts each day with $1,000,000 and sees the same information.
Two simple rules trade beside them for comparison. All decisions are saved, so
that anyone can run the same days again and get the same result.
"""
import argparse
import concurrent.futures
import datetime
import json
import pathlib
import random
import statistics
import subprocess
import sys
import tempfile
import threading
import time

HERE = pathlib.Path(__file__).resolve().parent
STEPS = 234_000  # in a trading day, ten a second
THINKING = 50    # steps between seeing the market and acting on it
RULES = ["Buy and hold", "Coin flips"]

SYSTEM = """You are trading one stock, Halden Thermal, in a competition. Whoever makes the most money on average over many days wins. {background} Trade however you think will make the most money; your background is not a rule.

How the day works
- Trading runs from 9:30 to 16:00. You decide before the open, every 15 minutes, and shortly after each headline. Your plan starts about 5 seconds after you see the market and stays in force until your next one.
- You start each day with $1,000,000 and no shares. You may hold shares worth up to twice your money, long or short (negative).
- At 16:00 whatever you still hold is closed in the closing auction. Every day is a different day with a different starting price.
- Your orders are real orders in a price-time priority order book, among market makers, large investors splitting up orders, small traders and other competitors. Large or hurried orders move the price against you.
- Taking someone's order costs $0.0030 a share. When someone takes yours you earn $0.0020 a share. You also pay the gap between the bid and the ask each time you hurry.
- News can take minutes to be fully reflected in the price, or be overdone, or not matter. Rumours can be false.

Your plan
- target_shares: the position to move to and hold. 0 means no position.
- urgency: passive waits in line at the best price and may not fill; normal waits, and takes 100 shares whenever 20 seconds pass without a fill; aggressive takes up to 300 shares a second.
- price_limit: never buy above or sell below this price in dollars while moving to the target. 0 for no limit.
- quote_cents and quote_shares: once near the target, also offer to buy and sell this many shares, each this many cents from the middle price, to earn the gap. Your position will then move up to five times quote_shares from the target. 0 for none.

Doing nothing is a valid plan, and costs nothing. Keep reason to one or two plain sentences that a spectator would understand. Use note to remind yourself of anything you want to remember at your next decision; you see nothing else from earlier decisions."""

SCHEMA = {
    "type": "object",
    "properties": {
        "reason": {"type": "string"},
        "target_shares": {"type": "integer"},
        "urgency": {"type": "string", "enum": ["passive", "normal", "aggressive"]},
        "price_limit": {"type": "number"},
        "quote_cents": {"type": "integer"},
        "quote_shares": {"type": "integer"},
        "note": {"type": "string"},
    },
    "required": ["reason", "target_shares", "urgency", "price_limit", "quote_cents", "quote_shares", "note"],
    "additionalProperties": False,
}
# Dollars per million tokens, in and out, for --through api.
PRICES = {"claude-haiku-5-5": (0.10, 0.50), "claude-sonnet-5-6": (2, 10), "claude-opus-5-6": (4, 20)}


class Budget:
    def __init__(self, limit):
        self.limit, self.spent, self.calls, self.failures = limit, 0.0, 0, 0
        self.lock = threading.Lock()

    def add(self, cost, failed=False):
        with self.lock:
            self.spent += cost
            self.calls += 1
            self.failures += failed


class Plan:
    """Asks through the claude command, which counts towards your Claude plan."""

    def ask(self, model, effort, system, prompt):
        done = subprocess.run(
            ["claude", "-p", "--model", model, "--effort", effort, "--system-prompt", system,
             "--tools", "", "--setting-sources", "", "--strict-mcp-config", "--no-session-persistence",
             "--output-format", "json", "--json-schema", json.dumps(SCHEMA)],
            input=prompt, capture_output=True, text=True, timeout=120, cwd=tempfile.gettempdir())
        try:
            reply = json.loads(done.stdout)
        except json.JSONDecodeError:
            raise RuntimeError((done.stderr or done.stdout or "no answer")[:300]) from None
        cost = reply.get("total_cost_usd") or 0
        answer = reply.get("structured_output")
        return (answer if isinstance(answer, dict) and not reply.get("is_error") else None), cost


class Api:
    """Asks through the Claude API, billed to the key's account."""

    def __init__(self):
        import anthropic
        self.client = anthropic.Anthropic(timeout=120)

    def ask(self, model, effort, system, prompt):
        reply = self.client.messages.create(
            model=model, max_tokens=8000, system=system, messages=[{"role": "user", "content": prompt}],
            output_config={"effort": effort, "format": {"type": "json_schema", "schema": SCHEMA}})
        price = PRICES.get(model, (10, 50))  # unknown models count as expensive
        cost = (reply.usage.input_tokens * price[0] + reply.usage.output_tokens * price[1]) / 1e6
        text = "".join(block.text for block in reply.content if block.type == "text")
        try:
            return (json.loads(text) if reply.stop_reason == "end_turn" else None), cost
        except json.JSONDecodeError:
            return None, cost


class Nobody:
    """Costs nothing. Decides at random, and sometimes badly, to test the rest."""

    def ask(self, model, effort, system, prompt):
        rng = random.Random(system + prompt)
        if rng.random() < 0.03:
            return None, 0
        if rng.random() < 0.03:
            raise RuntimeError("made-up failure")
        quoting = rng.random() < 0.3
        return {"reason": "A made-up decision, to test the tournament for free.",
                "target_shares": rng.choice([0, 0, 1000, -1000, 3000, -3000, 10**12]),
                "urgency": rng.choice(["passive", "normal", "aggressive"]), "price_limit": 0,
                "quote_cents": 3 * quoting, "quote_shares": 100 * quoting, "note": "x" * 900}, 0


class Market:
    """One trading day, run by the arena program."""

    def __init__(self, program, seed):
        self.process = subprocess.Popen([program, str(seed)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, text=True)

    def tell(self, line):
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()

    def ask(self, line):
        self.tell(line)
        answer = self.process.stdout.readline()
        if not answer:
            raise RuntimeError("the arena program stopped")
        return json.loads(answer)

    def close(self):
        self.process.stdin.close()
        self.process.wait(timeout=60)
        self.process.stdout.close()


def clock(step):
    seconds = 9 * 3600 + 30 * 60 + step // 10
    return f"{seconds // 3600}:{seconds // 60 % 60:02d}:{seconds % 60:02d}"


def dollars(cents):
    return f"{cents / 100:.2f}"


def describe(state, minutes, me, last, lessons):
    """What one competitor sees. Everything but its own account is the same for all."""
    lines = [f"It is {clock(state['step'])}."]
    if state["step"] == 0:
        lines.append(f"The market opens in a moment, at about ${dollars(state['mid'])}.")
    else:
        bids, asks = state["book"]
        show = lambda side: ", ".join(f"{shares} at {dollars(price)}" for price, shares in side)
        lines += [f"Best buyers: {show(bids)}", f"Best sellers: {show(asks)}", "",
                  "Prices so far (time, open, high, low, last, shares traded):"]
        # Quarter hours for the day so far, then single minutes for the latest ones.
        latest = max(0, len(minutes) - 15)
        groups = [minutes[i:min(i + 15, latest)] for i in range(0, latest, 15)]
        start = 0
        for group in groups + [[m] for m in minutes[latest:]]:
            if any(m[4] for m in group):
                lines.append(f"{clock(start * 600)[:-3]} " + " ".join(dollars(v) for v in (
                    group[0][0], max(m[1] for m in group), min(m[2] for m in group), group[-1][3]))
                    + f" {sum(m[4] for m in group)}")
            start += len(group)
    lines += ["", "News today:"]
    lines += [f"{clock(step)} {headline}" for step, headline in state["news"]] or ["None so far."]
    a = state["agents"][me]
    lines += ["", f"You hold {a['position']} shares. Profit today, with those valued at the current price: "
                  f"${a['profit']:.0f}, after ${a['fees']:.0f} of fees. You may hold up to {a['most']} shares."]
    if last:
        lines.append(f"Your current plan: {json.dumps({k: v for k, v in last.items() if k != 'note'})}")
        lines.append(f"Your note: {last['note'] or 'none'}")
    if lessons:
        lines += ["", "Your earlier days in this tournament:"] + lessons
    lines += ["", "What is your plan now?"]
    return "\n".join(lines)


def tidy(answer, most):
    """Makes any answer safe to use: numbers in range and text of a sensible length."""
    within = lambda value, low, high: int(max(low, min(high, value)))
    plan = {
        "target_shares": within(answer["target_shares"], -most, most),
        "urgency": answer["urgency"] if answer["urgency"] in ("passive", "normal", "aggressive") else "normal",
        "price_limit": round(max(0.0, min(100_000.0, float(answer["price_limit"]))), 2),
        "quote_cents": within(answer["quote_cents"], 0, 200),
        "quote_shares": within(answer["quote_shares"], 0, 2000),
        "reason": str(answer["reason"])[:500],
        "note": str(answer["note"])[:500],
    }
    return plan


def command(who, plan, delay):
    return (f"plan {who} {plan['target_shares']} {plan['urgency']} {round(plan['price_limit'] * 100)} "
            f"{plan['quote_cents']} {plan['quote_shares']} {delay}")


def play(program, seed, number, config, backend, budget, lessons, pool):
    people = config["competitors"]
    names = [p["name"] for p in people] + RULES
    market = Market(program, seed)
    luck = random.Random(seed)
    plans = [None] * len(people)
    decisions, curve = [], []
    regular = list(range(0, STEPS - 9000 + 1, 9000))
    extra = []

    def decide(i, state, minutes):
        person = people[i]
        if budget.spent >= budget.limit:
            return None
        prompt = describe(state, minutes, i, plans[i], lessons[i])
        cost, answer, failure = 0, None, "no usable answer"
        for _ in range(2):
            try:
                answer, more = backend.ask(person.get("model", config["model"]), config["effort"],
                                           SYSTEM.format(background=person["background"]), prompt)
                cost += more
                if answer:
                    answer = tidy(answer, state["agents"][i]["most"])
                    break
            except Exception as error:  # a competitor that cannot answer keeps its plan
                answer, failure = None, f"{type(error).__name__}: {error}"
        budget.add(cost, failed=answer is None)
        if answer is None:
            print(f"  {person['name']} gave no answer: {failure}", file=sys.stderr)
        return answer

    state = market.ask("until 0")
    while True:
        if state["step"] in regular or state["step"] in extra:
            minutes = market.ask("minutes")
            answers = list(pool.map(lambda i: decide(i, state, minutes), range(len(people))))
            delay = THINKING if state["step"] else 0
            for i, plan in enumerate(answers):
                if plan:
                    plans[i] = plan
                    market.tell(command(i, plan, delay))
                    decisions.append({"step": state["step"], "who": i, "delay": delay, **plan})
            if state["step"] in regular:
                simple = [(len(people) + 1, luck.choice([-2000, 0, 2000]))]
                if state["step"] == 0:
                    simple.append((len(people), 5000))
                for who, target in simple:
                    plan = {"target_shares": target, "urgency": "normal", "price_limit": 0,
                            "quote_cents": 0, "quote_shares": 0}
                    market.tell(command(who, plan, delay))
                    decisions.append({"step": state["step"], "who": who, "delay": delay, **plan})
        curve.append([state["step"]] + [round(a["profit"]) for a in state["agents"][:len(names)]])
        if state["done"]:
            break
        known = len(state["news"])
        later = [s for s in regular + extra if s > state["step"]] + [STEPS + 1]
        chart = (state["step"] // 3000 + 1) * 3000  # a point on the chart every five minutes
        state = market.ask(f"until {min(later + [chart])}")
        if len(state["news"]) > known and state["step"] < STEPS - 1200:
            extra.append(state["step"] + 150)  # time to read the headline and see the first reaction

    result, minutes = market.ask("result"), market.ask("minutes")
    market.close()
    if not result["balanced"]:
        raise RuntimeError(f"shares or money went missing on day {number}")
    final = [{"name": n, "profit": round(a["profit"], 2), "fees": round(a["fees"], 2),
              "made": a["made"], "taken": a["taken"]} for n, a in zip(names, state["agents"])]
    for i in range(len(people)):
        mine = [d for d in decisions if d["who"] == i]
        lessons[i].append(
            f"Day {number}: you made ${final[i]['profit']:.0f} (price went from {dollars(minutes[0][0])} to "
            f"{dollars(state['mid'])}; {final[i]['taken']} shares taken, {final[i]['made']} made). "
            f"Your last note: {mine[-1]['note'] if mine else 'none'}")
    return {"seed": seed, "requests": result["requests"], "trades": result["trades"], "news": result["news"],
            "close": state["mid"], "minutes": minutes, "curve": curve, "final": final, "decisions": decisions}


def table(days):
    """Average daily profit, and how far that average could be off by luck alone."""
    rows = []
    for i, name in enumerate(f["name"] for f in days[0]["final"]):
        profits = [d["final"][i]["profit"] for d in days]
        error = statistics.stdev(profits) / len(profits) ** 0.5 if len(profits) > 1 else 0
        best = sum(max(d["final"], key=lambda f: f["profit"])["name"] == name for d in days)
        rows.append({"name": name, "average": round(statistics.mean(profits), 2),
                     "error": round(error, 2), "best_days": best, "days": profits})
    return sorted(rows, key=lambda r: -r["average"])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", default=datetime.date.today().strftime("%G-W%V"))
    parser.add_argument("--through", choices=["plan", "api", "nobody"], default="plan")
    parser.add_argument("--config", type=pathlib.Path, default=HERE / "competitors.json")
    parser.add_argument("--program", default=str(HERE.parent / "build" / "arena"))
    parser.add_argument("--results", type=pathlib.Path, default=HERE / "results")
    parser.add_argument("--days", type=int)
    args = parser.parse_args()
    config = json.loads(args.config.read_text())
    count = args.days or config["days"]
    if len(config["competitors"]) + len(RULES) > 8:
        parser.error("the market has room for six competitors")
    target = args.results / f"{args.name}.json"
    if target.exists():
        parser.error(f"{target} already exists; choose another --name")

    backend = {"plan": Plan, "api": Api, "nobody": Nobody}[args.through]()
    budget = Budget(config["budget_dollars"])
    lessons = [[] for _ in config["competitors"]]
    seeds = random.Random(f"halden {args.name}")  # the days follow from the name, so nobody picks them
    started, days = time.time(), []
    with concurrent.futures.ThreadPoolExecutor(len(config["competitors"])) as pool:
        for number in range(1, count + 1):
            day = play(args.program, seeds.randrange(1, 2**31), number, config, backend, budget, lessons, pool)
            days.append(day)
            print(f"day {number}: " + ", ".join(f"{f['name']} {f['profit']:.0f}" for f in day["final"])
                  + f" (${budget.spent:.2f} so far)", flush=True)
    if budget.failures * 5 > budget.calls:
        sys.exit(f"{budget.failures} of {budget.calls} decisions failed, so this tournament does not count")
    outcome = {"name": args.name, "date": datetime.date.today().isoformat(), "through": args.through,
               "competitors": [{**p, "model": p.get("model", config["model"])} for p in config["competitors"]],
               "decisions": budget.calls, "failures": budget.failures, "cost": round(budget.spent, 4),
               "over_budget": budget.spent >= budget.limit, "table": table(days), "days": days}
    args.results.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(outcome, separators=(",", ":")))
    names = sorted(p.stem for p in args.results.glob("*.json") if p.stem != "index")
    (args.results / "index.json").write_text(json.dumps(names))
    for row in outcome["table"]:
        print(f"{row['name']:14} {row['average']:10.0f} a day, give or take {2 * row['error']:.0f}")
    print(f"{budget.calls} decisions ({budget.failures} failed), ${budget.spent:.2f} at API prices, "
          f"{(time.time() - started) / 60:.1f} minutes")


if __name__ == "__main__":
    main()
