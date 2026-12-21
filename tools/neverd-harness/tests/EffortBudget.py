#!/usr/bin/env python3
"""Fit or veto an experimental opening-chat budget from scored ChatEffort receipts.

No provider calls. Never predict the cost or correctness of an unobserved arm.
"""

import argparse
from collections import Counter
import json
from math import ceil
from pathlib import Path
from statistics import median
from urllib.parse import urlsplit


LEVELS = ("medium", "high")
# One task repeated many times is not evidence of transfer to other work.
MIN_TASKS = 3


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_policy(path, model, route, cap, *, high=False):
    policy = json.loads(path.read_bytes())
    require(isinstance(policy, dict), "expected budget object")
    if high:
        value = policy.get("reviewTokens")
        require(type(value) is int and 0 < value < cap, "invalid review point")
        choice = dict(reviewTokens=value)
    else:
        require(policy.get("level") in LEVELS, "invalid effort level")
        choice = dict(level=policy["level"])
    require(
        type(policy.get("version")) is int
        and type(policy.get("cap")) is int
        and policy == dict(version=1, model=model, route=route, cap=cap, **choice),
        "budget is invalid or does not match the active model, route and cap",
    )
    return policy


def receipts(path, modes, *, paired):
    groups = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        row = json.loads(line)
        require(
            isinstance(row, dict) and row["source"] == "live", "expected live receipts"
        )
        # The original text-only study predates workspace and answerCorrect.
        if row["mode"] not in modes:
            require(not paired, "unexpected feedback arm")
            continue
        require(type(row.get("workspace", False)) is bool, "invalid workspace flag")
        if not paired and row.get("workspace"):
            continue
        require(type(row.get("hasPrior", False)) is bool, "invalid history flag")
        require(isinstance(row["case"], str) and row["case"], "missing case")
        key = (row.get("repeat", 1), row["case"])
        require(type(key[0]) is int and key[0] > 0, "invalid repeat")
        group = groups.setdefault(key, {})
        require(row["mode"] not in group, "duplicate observation")
        group[row["mode"]] = row
    return groups


def scope(row):
    for k in ("suite", "version", "model", "route", "level"):
        require(isinstance(row[k], str) and row[k], f"invalid {k}")
    if not row.get("workspace"):
        require(
            isinstance(row["reportedModelHash"], str) and row["reportedModelHash"],
            "missing provider identity",
        )
    route = urlsplit(row["route"])
    require(
        route.scheme in ("http", "https")
        and route.hostname
        and route.username is None
        and route.password is None
        and not route.query
        and not route.fragment,
        "expected a credential-free endpoint",
    )
    for k in ("elapsedMs", "input", "output", "cap", "requests"):
        require(type(row[k]) is int and row[k] > 0, f"invalid {k}")
    require(type(row["correct"]) is bool, "expected exact grade")
    if "workspace" in row:
        require(
            type(row["answerCorrect"]) is type(row["verified"]) is bool
            and (row["workspace"] or row["verified"])
            and row["correct"] == (row["answerCorrect"] and row["verified"]),
            "inconsistent grade",
        )
    return row["model"], row["route"], row["cap"], row["reportedModelHash"]


def direct_high(row):
    return (
        not row["workspace"]
        and not row.get("hasPrior")
        and row["reason"] == "complex"
        and row["level"] == "high"
    )


def calculation_gains(samples, ceiling):
    """One conservative allowance per class, never a per-prompt lookup.

    Use only *paired* guarded outcomes, with all follow-ups and corrections.
    A large outlier or a repeatedly sampled task must not set the forecast.
    """
    classes = {"arithmetic": {}, "count": {}}
    for band, baseline, guarded in samples:
        require(band in classes, "unknown calculation class")
        task = classes[band].setdefault(baseline["case"], [])
        extra = guarded["input"] - baseline["input"]
        saved = baseline["output"] - guarded["output"]
        # Only debit overruns: the runtime still charges the entire replay
        # estimate for the new prompt, even if past inputs were cheaper.
        overrun = max(0, extra - guarded["steps"][0]["calculationCost"])
        task.append((
            guarded["slot"], guarded["correct"], saved - overrun,
            saved - extra, baseline["elapsedMs"] - guarded["elapsedMs"],
        ))

    gains = {}
    for band, tasks in classes.items():
        bounds = []
        for observations in tasks.values():
            slots, passed, savings, net, ms = zip(*observations)
            if (
                not all(passed)
                or not slots.count(0) == slots.count(1) > 0
                or median(net) <= 0
                or median(ms) <= 0
            ):
                break
            bounds.append(sorted(savings)[ceil(len(savings) / 4) - 1])
        gains[band] = (
            max(0, min(ceiling, int(median(bounds))))
            if len(bounds) == len(tasks) >= MIN_TASKS
            else 0
        )
    return gains


def count_allowance(tasks, ceiling):
    """Price the whole fallback before it is available, not just the first POST.

    Each task gets one vote. Missing counterbalanced measurements give
    no positive credit. Never mistake a fast abstention for saved work.
    """
    bounds = []
    full = 0
    for orders in tasks:
        if len(orders) != 2:
            bounds.append(0)
            continue
        full += 1
        net = elapsed = benefit = 0
        for baseline, trial in orders:
            prior = baseline["input"] + baseline["output"]
            saved = baseline["output"] - trial["output"]
            extra = trial["input"] - baseline["input"]
            # A non-delivery would incur a fresh full-price Auto answer.
            fallback = not trial["countCertified"]
            if fallback:
                saved -= prior
            net += saved - extra
            elapsed += (0 if fallback else baseline["elapsedMs"]) - trial["elapsedMs"]
            benefit += saved - max(0, extra - trial["steps"][0]["calculationCost"])
        bounds.append(benefit // 2 if min(net, elapsed) > 0 else min(0, benefit // 2))
    require(full >= MIN_TASKS, "insufficient complete count calibration tasks")
    return max(0, min(ceiling, int(median(bounds))))


def calibrate_high(path, feedback=None):
    """A review point, not a hard cap. Read only the unmodified reference arm."""
    groups = receipts(path, ("baseline", "auto"), paired=True)
    runs, tasks, samples = set(), set(), []
    for group in groups.values():
        require(len(group) == 2, "incomplete calibration pair")
        old = group["baseline"]
        require(
            old.get("plannedPairs", len(groups)) == len(groups), "incomplete campaign"
        )
        identity = scope(old)
        if not direct_high(old):
            continue
        runs.add((identity, old["suite"], old["version"]))
        require(
            not old["judge"]
            and old["requests"] == 1
            and old["steps"] == [dict(level="high", reason="complex")],
            "expected unmodified single-request high effort",
        )
        tokens = old["answerReasoningTokens"]
        require(
            type(tokens) is int and 0 <= tokens <= old["output"],
            "missing or invalid reasoning breakdown",
        )
        require(old["case"] == old["task"], "not an opening turn")
        tasks.add(old["task"])
        samples.append(old)
    require(len(runs) == 1, "missing or mixed calibration run")
    scores = metrics(samples)
    report = dict(distinctTasks=len(tasks), reference=scores)
    # Do not learn a short budget by silently dropping hard or failed cases.
    if len(tasks) < MIN_TASKS or scores["correct"] != len(samples):
        return report, None
    identity, suite, version = runs.pop()
    model, route, cap, _ = identity
    reference = [g["baseline"] for g in groups.values()]
    require(
        all(
            (r["model"], r["route"], r["suite"], r["version"])
            == (model, route, suite, version)
            for r in reference
        ),
        "mixed reference panels",
    )
    point = ceil(median(r["answerReasoningTokens"] for r in samples))
    if not 0 < point < cap:
        return report, None
    if feedback:
        # Freeze cohort membership from the prior reference only. Re-sorting
        # each arm independently would compare different tasks in the tail.
        cutoff = metrics(reference)["p90Ms"]
        slow = {r["case"] for r in samples if r["elapsedMs"] >= cutoff}
        previous = {r["case"] for r in reference}
        report["feedback"], passed = check_high(
            feedback, identity, point, previous, slow
        )
        if not passed:
            return report, None
    return report, dict(
        version=1, model=model, route=route, cap=cap, reviewTokens=point
    )


def check_high(path, identity, point, previous, slow):
    groups = receipts(path, ("baseline", "auto"), paired=True)
    builds, rounds, unseen = set(), {}, set()
    order = Counter()
    panels = {
        k: [] for k in ("overall", "previous", "high", "priorTail", "unseen", "files")
    }
    for (repeat, case), pair in groups.items():
        require(len(pair) == 2, "incomplete feedback pair")
        old, new = pair["baseline"], pair["auto"]
        profile = scope(old)
        require(
            {old["slot"], new["slot"]} == {0, 1}
            and old["task"] == new["task"]
            and old["workspace"] == new["workspace"]
            and old["hasPrior"] == new["hasPrior"]
            and profile == scope(new)
            and profile[:2] == identity[:2]
            and (old["workspace"] or profile == identity),
            "unmatched pair or incompatible feedback profile",
        )
        apply = direct_high(old)
        for mode, row in pair.items():
            require(row["plannedPairs"] == len(groups), "incomplete campaign")
            builds.add((row["suite"], row["version"]))
            if apply:
                step = dict(level="high", reason="complex")
                if mode == "auto":
                    step["reviewTokens"] = point
                require(
                    direct_high(row)
                    and row["steps"] == [step]
                    and row["requests"] == 1
                    and not row["judge"],
                    "missing or altered high-effort comparison",
                )
            else:
                require(
                    all("reviewTokens" not in s for s in row["steps"]),
                    "review point applied to control",
                )
        rounds.setdefault(repeat, set()).add(case)
        order[case] += 1 if old["slot"] == 0 else -1
        panels["overall"].append(pair)
        if case in previous:
            panels["previous"].append(pair)
        if old["workspace"]:
            panels["files"].append(pair)
        if case in slow:
            require(apply, "prior tail no longer on high")
            panels["priorTail"].append(pair)
        if apply:
            panels["high"].append(pair)
            if case not in previous:
                unseen.add(old["task"])
                panels["unseen"].append(pair)
    require(len(builds) == 1, "missing or mixed feedback build or suite")
    require(
        1 in rounds
        and all(cases == rounds[1] and previous <= cases for cases in rounds.values()),
        "different or missing workloads",
    )
    result = {}
    passed = bool(slow) and len(unseen) >= MIN_TASKS and not any(order.values())
    for name, pairs in panels.items():
        if not pairs:
            continue
        control = metrics([p["baseline"] for p in pairs])
        candidate = metrics([p["auto"] for p in pairs])
        result[name] = dict(
            baseline=control,
            candidate=candidate,
            lostCorrect=sum(
                p["baseline"]["correct"] and not p["auto"]["correct"] for p in pairs
            ),
        )
        # Tool controls already count in the overall quality and cost gate.
        if name != "files":
            passed &= wins(control, candidate)
    return result, passed


def matched(path, feedback=None):
    """Join only within one run. Case and repeat are join keys, never policy inputs."""
    base, alternatives = ("baseline", ("auto",)) if feedback else ("auto", LEVELS)
    groups = receipts(path, (base, *alternatives), paired=bool(feedback))
    observed = {mode: [] for mode in (base, *alternatives)}
    full = {mode: [] for mode in observed}
    identities, builds, tasks = set(), set(), set()
    for (_, case), group in groups.items():
        require(base in group, "missing reference arm")
        old = group[base]
        if not feedback and (old["reason"] != "judge" or old.get("hasPrior")):
            continue
        require(len(group) == len(observed), "incomplete matched effort arms")
        identity = scope(old)
        task = old.get("task", case)
        require(isinstance(task, str) and task, "missing task")
        for mode, row in group.items():
            require(
                row.get("task", case) == task
                and row.get("hasPrior") == old.get("hasPrior")
                and row.get("workspace") == old.get("workspace")
                and (mode == base or scope(row) == identity),
                "unmatched task, history or profile",
            )
            builds.add((row["version"], row["suite"]))
            if feedback:
                require(
                    row.get("plannedPairs", len(groups)) == len(groups),
                    "incomplete feedback campaign",
                )
                full[mode].append(row)

        # File controls use a different output cap and do not report provider
        # hashes. Include them in the overall veto, never in the learned arm.
        if not old.get("workspace"):
            identities.add(identity)
        if feedback:
            new = group["auto"]
            require({old["slot"], new["slot"]} == {0, 1}, "unmatched pair order")
            if new["reason"] != "history":
                continue
            require(
                not old["workspace"]
                and not old.get("hasPrior")
                and old["reason"] in ("judge", "fallback"),
                "unexpected intervention",
            )
        judge = old["judge"]
        require(
            isinstance(judge, dict)
            and type(judge["requests"]) is int
            and judge["requests"] == 1
            and judge["estimated"] is False
            and judge["incomplete"] is False
            and old["requests"] == 2,
            "expected one measured assessment and one answer",
        )
        tasks.add(task)
        observed[base].append(old)
        for mode in alternatives:
            row = group[mode]
            require(
                row["reason"] == ("history" if feedback else "manual")
                and row["level"] == (feedback or mode)
                and row["judge"] == {}
                and row["requests"] == 1,
                "missing matching single-request outcome",
            )
            observed[mode].append(row)
    require(
        tasks and len(identities) == len(builds) == 1,
        "missing observations or mixed model, route, cap, build or suite",
    )
    identity = identities.pop()
    require(
        all((r["model"], r["route"]) == identity[:2] for r in full[base]),
        "mixed feedback profiles",
    )
    return identity, tasks, observed, full


def metrics(rows):
    times = sorted(row["elapsedMs"] for row in rows)
    return dict(
        cases=len(rows),
        correct=sum(r["correct"] for r in rows),
        p90Ms=times[ceil(len(times) * 0.90) - 1],
        tokens=sum(r["input"] + r["output"] for r in rows),
    )


def wins(control, candidate):
    return (
        candidate["correct"] == candidate["cases"]
        and candidate["p90Ms"] < control["p90Ms"]
        and candidate["tokens"] < control["tokens"]
    )


def fit(path, validation=(), feedback=None):
    identity, tasks, runs, _ = matched(path)
    scores = {mode: metrics(rows) for mode, rows in runs.items()}
    report = dict(distinctTasks=len(tasks), training=scores, validation=[])
    choices = [m for m in LEVELS if wins(scores["auto"], scores[m])]
    if not choices or len(tasks) < MIN_TASKS:
        return report, None
    level = min(choices, key=lambda m: (scores[m]["p90Ms"], scores[m]["tokens"]))
    report["candidate"] = level
    allowed = True
    for check in validation:
        other, cases, arms, _ = matched(check)
        require(
            other == identity and not cases & tasks,
            "overlapping tasks or incompatible holdout",
        )
        old, new = metrics(arms["auto"]), metrics(arms[level])
        report["validation"].append(dict(auto=old, candidate=new))
        allowed &= len(cases) >= MIN_TASKS and wins(old, new)
    if feedback:
        other, cases, arms, full = matched(feedback, level)
        require(
            other == identity and not cases & tasks,
            "overlapping tasks or incompatible feedback",
        )
        old, new = metrics(arms["baseline"]), metrics(arms["auto"])
        all_old, all_new = metrics(full["baseline"]), metrics(full["auto"])
        report["feedback"] = dict(
            distinctTasks=len(cases),
            baseline=old,
            candidate=new,
            overall=dict(baseline=all_old, candidate=all_new),
        )
        # Changed turns alone cannot justify a regression across the whole study.
        allowed &= len(cases) >= MIN_TASKS and wins(old, new) and wins(all_old, all_new)
    if not allowed:
        return report, None
    model, route, cap, _ = identity
    return report, dict(version=1, model=model, route=route, cap=cap, level=level)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--train", type=Path, required=True)
    parser.add_argument("--validate", type=Path, action="append", default=[])
    parser.add_argument("--feedback", type=Path)
    parser.add_argument(
        "--calibrate-high",
        action="store_true",
        help="estimate a soft review point from a completed paired baseline, not an approval",
    )
    parser.add_argument(
        "--output", type=Path, help="write a new experimental policy if eligible"
    )
    args = parser.parse_args()
    try:
        require(not args.output or not args.output.exists(), "output already exists")
        if args.calibrate_high:
            require(not args.validate, "use paired --feedback with --calibrate-high")
            report, policy = calibrate_high(args.train, args.feedback)
        else:
            report, policy = fit(args.train, args.validate, args.feedback)
        if args.output and policy:
            with args.output.open("x", encoding="utf-8") as out:
                print(json.dumps(policy, separators=(",", ":")), file=out)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.error(str(exc))
    print(json.dumps(dict(**report, policy=policy), indent=2))


if __name__ == "__main__":
    main()
