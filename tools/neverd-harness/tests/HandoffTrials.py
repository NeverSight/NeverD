#!/usr/bin/env python3
"""Plan, blind and join human desktop trials. Never upload or select a default."""

import argparse
import csv
from datetime import date, timedelta
from decimal import Decimal, InvalidOperation
import hashlib
from itertools import product
import json
from pathlib import Path
import re
from statistics import median
import sys
import tempfile
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
from HandoffStudy import ROUTES, SCOPES, measure  # noqa: E402

PLAN = ("trial", "block", "scope", "route")
SHEETS = {
    "analysis": ("trial", "day", "analysis_s", "model_usd"),
    "review": ("trial", "reviewer", "correct", "review_s", "wrong_accepts"),
    "resume": ("trial", "resume_day", "resume_s"),
}


# The hashed plan pins the sheet version. A missing second review may not
# silently turn a current trial into a legacy, unchecked recovery.
RECOVERY = {
    "analysis": (*SHEETS["analysis"], "corrections"),
    "review": (*SHEETS["review"], "unverified_wrong_accepts"),
    "resume": (*SHEETS["resume"], "corrections", "model_usd"),
    "recheck": (*SHEETS["review"], "unverified_wrong_accepts"),
}


def assignments(blocks):
    # Alternate which task is first. Each route starts equally often per
    # scope over a complete rotation of anonymous participant blocks.
    for i in range(blocks):
        for scope in SCOPES[:: -1 if i % 2 else 1]:
            offset = (i + SCOPES.index(scope)) % len(ROUTES)
            for route in ROUTES[offset:] + ROUTES[:offset]:
                yield str(i + 1), scope, route


def prepare(root, blocks, *, legacy=False):
    if blocks < 1:
        raise ValueError("at least one anonymous participant required")
    root.mkdir(mode=0o700)
    trials = []
    with (root / "plan.csv").open("x", encoding="utf-8", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(PLAN if legacy else (*PLAN, "protocol"))
        for cell in assignments(blocks):
            trial = uuid.uuid4().hex
            writer.writerow((trial, *cell) if legacy else (trial, *cell, "recovery-v2"))
            trials.append(trial)
    for name, fields in (SHEETS if legacy else RECOVERY).items():
        with (root / (name + ".csv")).open("x", encoding="utf-8", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(fields)
            # Give reviewers only this randomly ordered sheet and the
            # corresponding anonymous work products, never the route map.
            for trial in sorted(trials) if name in ("review", "recheck") else trials:
                writer.writerow([trial] + [""] * (len(fields) - 1))
    return hashlib.sha256((root / "plan.csv").read_bytes()).hexdigest()


def read(root, name, fields):
    result = {}
    with (root / (name + ".csv")).open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.reader(stream)
        if tuple(next(reader, ())) != fields:
            raise ValueError(f"{name}: wrong header")
        for n, row in enumerate(reader, 2):
            if (
                len(row) != len(fields)
                or not re.fullmatch("[0-9a-f]{32}", row[0])
                or row[0] in result
            ):
                raise ValueError(f"{name} row {n}: invalid or duplicate trial")
            result[row[0]] = row[1:]
    return result


def number(value):
    if not re.fullmatch(r"[0-9]+(?:\.[0-9]+)?", value):
        raise ValueError("expected a nonnegative decimal")
    return measure(value)


def day(value):
    result = date.fromisoformat(value)
    if result.isoformat() != value:
        raise ValueError("use YYYY-MM-DD")
    return result


def count(text):
    if not re.fullmatch("[0-9]+", text):
        raise ValueError("expected a nonnegative integer count")
    return int(text)


def verdict(values, block, seconds):
    reviewer, correct, duration, wrong, *details = values
    if not re.fullmatch("[1-9][0-9]*", reviewer) or reviewer == block:
        raise ValueError("require a different anonymous reviewer number")
    if correct not in ("0", "1"):
        raise ValueError("invalid verdict")
    result = dict(correct=int(correct), human=seconds + number(duration), wrong=count(wrong))
    if details:
        result["unverified"] = count(details[0])
        if result["unverified"] > result["wrong"]:
            raise ValueError("unverified errors exceed all accepted errors")
    return result


def recovery_report(rows, blocks):
    visits = [r for r in rows if "resume" in r]
    checked = [r for r in rows if "recheck" in r]
    initial = [r for r in rows if "correct" in r]
    times = [r["human"] for r in initial if r["correct"]]
    recovered = [r["recheck"]["human"] for r in checked if r["recheck"]["correct"]]
    both = sum(r["correct"] and r["recheck"]["correct"] for r in checked if "correct" in r)
    # All attempts (including failures) must have known spend and verdicts.
    complete = len(initial) == len(checked) == blocks
    priced = complete and all(r["cost"] is not None and r["resume_cost"] is not None for r in rows)
    return dict(
        median_correct_s=median(times) if times else None,
        corrections=sum(r["corrections"] for r in rows) if rows else None,
        unverified_wrong_accepts=sum(r["unverified"] for r in initial) if initial else None,
        resume_corrections=sum(r["resume_corrections"] for r in visits) if visits else None,
        resume_reviewed=len(checked),
        resume_correct=len(recovered) if checked else None,
        median_resume_correct_s=median(recovered) if recovered else None,
        resume_unverified_wrong_accepts=sum(r["recheck"]["unverified"] for r in checked)
        if checked
        else None,
        both_correct=both if complete else None,
        usd_per_both_correct=sum(r["cost"] + r["resume_cost"] for r in rows) / both
        if priced and both
        else None,
    )


def evaluate(root, digest):
    if hashlib.sha256((root / "plan.csv").read_bytes()).hexdigest() != digest:
        raise ValueError("plan differs from the frozen digest")
    with (root / "plan.csv").open(encoding="utf-8-sig", newline="") as stream:
        legacy = tuple(next(csv.reader(stream), ())) == PLAN
    plan = read(root, "plan", PLAN if legacy else (*PLAN, "protocol"))
    if not legacy:
        for cell in plan.values():
            if cell.pop() != "recovery-v2":
                raise ValueError("unknown trial protocol")
    blocks = len(plan) // (len(SCOPES) * len(ROUTES))
    if not blocks or [tuple(v) for v in plan.values()] != list(assignments(blocks)):
        raise ValueError("incomplete or reordered participant block")
    sheets = {}
    for name, fields in (SHEETS if legacy else RECOVERY).items():
        sheets[name] = read(root, name, fields)
        if sheets[name].keys() != plan.keys():
            raise ValueError(f"{name}: missing or unplanned trial; leave missed rows blank")

    cells = {key: [] for key in product(SCOPES, ROUTES)}
    for n, (trial, (block, scope, route)) in enumerate(plan.items(), 2):
        analyst = sheets["analysis"][trial]
        review = sheets["review"][trial]
        visit = sheets["resume"][trial]
        recheck = [] if legacy else sheets["recheck"][trial]
        if not any(analyst + review + visit + recheck):
            continue
        try:
            when = day(analyst[0])
            seconds = number(analyst[1])
            cost = number(analyst[2]) if analyst[2] else None
            row = {"block": block, "cost": cost}
            if not legacy:
                row["corrections"] = count(analyst[3])
            if any(review):
                row.update(verdict(review, block, seconds))
            if any(visit):
                if day(visit[0]) != when + timedelta(days=1):
                    raise ValueError("recovery must be measured the next calendar day")
                row["resume"] = number(visit[1])
                if not legacy:
                    row["resume_corrections"] = count(visit[2])
                    row["resume_cost"] = number(visit[3]) if visit[3] else None
            if any(recheck):
                if "resume" not in row:
                    raise ValueError("next-day review without recovery")
                row["recheck"] = verdict(recheck, block, row["resume"])
            cells[scope, route].append(row)
        except (ValueError, InvalidOperation, OverflowError) as error:
            raise ValueError(f"plan row {n}: invalid measurement ({error})") from error

    report = []
    for scope in SCOPES:
        required = {"correct", "resume"} if legacy else {"correct", "recheck"}
        paired = set.intersection(
            *({r["block"] for r in cells[scope, route] if required <= r.keys()} for route in ROUTES)
        )
        for route in ROUTES:
            rows = cells[scope, route]
            reviews = [r for r in rows if "correct" in r]
            correct = sum(r["correct"] for r in reviews)
            resumes = [r["resume"] for r in rows if "resume" in r]
            costs = [r["cost"] for r in rows if r["cost"] is not None]
            report.append(
                dict(
                    scope=scope,
                    route=route,
                    planned=blocks,
                    analyzed=len(rows),
                    reviewed=len(reviews),
                    correct=correct if reviews else None,
                    accuracy=correct / len(reviews) if reviews else None,
                    wrong_accepts=sum(r["wrong"] for r in reviews) if reviews else None,
                    median_human_s=median(r["human"] for r in reviews) if reviews else None,
                    resumed=len(resumes),
                    median_resume_s=median(resumes) if resumes else None,
                    cost_n=len(costs),
                    median_usd=median(costs) if costs else None,
                    usd_per_correct=sum(costs) / correct
                    if correct and len(costs) == len(reviews) == blocks
                    else None,
                    paired_blocks=len(paired),
                    **({} if legacy else recovery_report(rows, blocks)),
                )
            )
    return dict(plan=digest, cells=report)


def self_test():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "study"
        digest = prepare(root, 4, legacy=True)
        empty = evaluate(root, digest)["cells"]
        assert len(empty) == 8 and all(c["planned"] == 4 and c["accuracy"] is None for c in empty)
        assert (root / "review.csv").read_text().splitlines()[0].split(",") == list(
            SHEETS["review"]
        )
        print("RUN handoff_blank")
        plan = read(root, "plan", PLAN)
        for scope in SCOPES:
            assert {r[2] for r in [v for v in plan.values() if v[1] == scope][::4]} == set(ROUTES)
        print("RUN handoff_rotation")
        for name, suffix in [
            ("analysis", "2028-02-28,30,0.25"),
            ("review", "5,1,6,0"),
            ("resume", "2028-02-29,15"),
        ]:
            path = root / (name + ".csv")
            lines = path.read_text().splitlines()
            path.write_text(
                lines[0]
                + "\n"
                + "".join(line.split(",")[0] + "," + suffix + "\n" for line in lines[1:])
            )
        full = evaluate(root, digest)["cells"]
        assert all(
            c["correct"] == 4
            and c["paired_blocks"] == 4
            and c["median_human_s"] == 36
            and c["median_resume_s"] == 15
            and c["usd_per_correct"] == Decimal(".25")
            for c in full
        )
        print("RUN handoff_complete")
        first = next(iter(plan))
        for label, name, old, new in [
            ("same_person", "review", "5,1,6,0", "1,1,6,0"),
            ("bad_verdict", "review", "5,1,6,0", "5,2,6,0"),
            ("negative", "review", "5,1,6,0", "5,1,6,-1"),
            ("same_day", "resume", "2028-02-29", "2028-02-28"),
            ("late", "resume", "2028-02-29", "2028-03-01"),
            ("cost", "analysis", "2028-02-28,30,0.25", "2028-02-28,30,NaN"),
            ("digest", "plan", "workbench", "linked"),
        ]:
            path = root / (name + ".csv")
            data = path.read_bytes()
            path.write_bytes(
                data.replace(
                    (first + "," + old if name != "plan" else old).encode(),
                    (first + "," + new if name != "plan" else new).encode(),
                    1,
                )
            )
            try:
                evaluate(root, digest)
            except ValueError:
                print("RUN handoff_" + label)
            else:
                raise AssertionError(label)
            path.write_bytes(data)
        path = root / "resume.csv"
        saved = path.read_bytes()
        for name, modified in [
            ("missing", saved[: saved.index(b"\n") + 1]),
            ("duplicate", saved + saved.splitlines(keepends=True)[1]),
        ]:
            path.write_bytes(modified)
            try:
                evaluate(root, digest)
            except ValueError:
                print("RUN handoff_" + name)
            else:
                raise AssertionError(name)
        path.write_bytes(saved.replace(b"2028-02-29,15", b",", 1))
        partial = evaluate(root, digest)["cells"]
        assert partial[0]["resumed"] == 3 and partial[0]["paired_blocks"] == 3
        assert partial[-1]["paired_blocks"] == 4
        print("RUN handoff_partial")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--prepare", type=Path)
    action.add_argument("--report", type=Path)
    action.add_argument("--self-test", action="store_true")
    parser.add_argument("--blocks", type=int, default=len(ROUTES))
    parser.add_argument("--digest")
    args = parser.parse_args()
    try:
        if args.self_test:
            if not __debug__:
                parser.error("enable assertions")
            self_test()
        elif args.prepare:
            print(prepare(args.prepare, args.blocks))
        else:
            print(json.dumps(evaluate(args.report, args.digest), indent=2, default=str))
    except (OSError, ValueError, csv.Error) as error:
        parser.error(str(error))
