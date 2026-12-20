#!/usr/bin/env python3
"""Fit or veto an experimental opening-chat budget from scored ChatEffort receipts.

No provider calls. Never predict the cost or correctness of an unobserved arm.
"""

import argparse
import json
from math import ceil
from pathlib import Path
from urllib.parse import urlsplit


LEVELS = ("medium", "high")
# One task repeated many times is not evidence of transfer to other work.
MIN_TASKS = 3


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_policy(path, model, route, cap):
    policy = json.loads(path.read_bytes())
    require(
        isinstance(policy, dict)
        and type(policy.get("version")) is int
        and type(policy.get("cap")) is int
        and policy.get("level") in LEVELS
        and policy
        == dict(version=1, model=model, route=route, cap=cap, level=policy["level"]),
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
        "--output", type=Path, help="write a new experimental policy if eligible"
    )
    args = parser.parse_args()
    try:
        require(not args.output or not args.output.exists(), "output already exists")
        report, policy = fit(args.train, args.validate, args.feedback)
        if args.output and policy:
            with args.output.open("x", encoding="utf-8") as out:
                print(json.dumps(policy, separators=(",", ":")), file=out)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.error(str(exc))
    print(json.dumps(dict(**report, policy=policy), indent=2))


if __name__ == "__main__":
    main()
