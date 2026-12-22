"""Anonymous independent review ledger for the two desktop task classes.

Generate a blank block with --template. Complete one block per participant,
rotate route order, use equivalent unseen variants and keep review blind.
Never put paths, questions, model output or participant identities here.
"""

import argparse
import csv
from datetime import date, timedelta
from decimal import Decimal, InvalidOperation
from itertools import product
from pathlib import Path
from statistics import median
import sys

SCOPES = ("single_function", "cross_object")
ROUTES = ("workbench", "embedded", "external", "linked")
FIELDS = ("block", "scope", "route", "day", "correct", "analysis_s", "review_s",
          "wrong_accepts", "resume_day", "resume_s", "model_usd")


def template(output):
    writer = csv.DictWriter(output, FIELDS, lineterminator="\n")
    writer.writeheader()
    for scope, route in product(SCOPES, ROUTES):
        writer.writerow(dict(block="1", scope=scope, route=route))


def measure(text):
    value = Decimal(text)
    if not value.is_finite() or value < 0:
        raise ValueError("measurements must be finite and nonnegative")
    return value


def summarize(source):
    rows = csv.DictReader(source)
    if rows.fieldnames != list(FIELDS):
        raise ValueError("use the --template header")
    results = {cell: [] for cell in product(SCOPES, ROUTES)}
    seen = set()
    for number, row in enumerate(rows, 2):
        cell = (row["scope"], row["route"])
        identifier = (row["block"], *cell)
        if (not row["block"] or cell not in results or identifier in seen
                or None in row or None in row.values()):
            raise ValueError(f"row {number}: invalid or duplicate study cell")
        seen.add(identifier)
        if not any(row[field] for field in FIELDS[3:]):
            continue
        try:
            correct = int(row["correct"])
            wrong = int(row["wrong_accepts"])
            if correct not in (0, 1) or wrong < 0:
                raise ValueError("correct must be 0 or 1 and wrong_accepts nonnegative")
            day = date.fromisoformat(row["day"])
            resume = None
            if row["resume_s"] or row["resume_day"]:
                if date.fromisoformat(row["resume_day"]) != day + timedelta(days=1):
                    raise ValueError("resumption must be measured the next day")
                resume = measure(row["resume_s"])
            elapsed = measure(row["analysis_s"]) + measure(row["review_s"])
            cost = measure(row["model_usd"]) if row["model_usd"] else None
        except (ValueError, InvalidOperation) as error:
            raise ValueError(f"row {number}: {error}") from error
        results[cell].append((correct, elapsed, wrong, resume, cost))
    yield "scope,route,n,correct,median_human_s,wrong_accepts,resumed_n,median_resume_s,cost_n,median_usd"
    for (scope, route), items in results.items():
        resumes = [item[3] for item in items if item[3] is not None]
        costs = [item[4] for item in items if item[4] is not None]
        yield ",".join(map(str, (scope, route, len(items),
            sum(item[0] for item in items) if items else "NA",
            median(item[1] for item in items) if items else "NA",
            sum(item[2] for item in items) if items else "NA",
            len(resumes), median(resumes) if resumes else "NA",
            len(costs), median(costs) if costs else "NA")))


def self_test():
    from io import StringIO

    blank = StringIO()
    template(blank)
    sheet = Path(__file__).parent / "fixtures" / "handoff-study-template.csv"
    assert sheet.read_text(encoding="utf-8") == blank.getvalue()
    empty = list(summarize(StringIO(blank.getvalue())))
    assert len(empty) == 9
    assert all(row.endswith(",0,NA,NA,NA,0,NA,0,NA") for row in empty[1:])
    header = ",".join(FIELDS) + "\n"
    one = "a,single_function,linked,2026-01-01,1,40,20,0,2026-01-02,15,0\n"
    two = "a,cross_object,linked,2026-01-01,0,12,3,1,,,\n"
    lines = list(summarize(StringIO(header + one + two)))
    assert len(lines) == len(empty)
    assert "single_function,linked,1,1,60,0,1,15,1,0" in lines
    assert "cross_object,linked,1,0,15,1,0,NA,0,NA" in lines
    assert "cross_object,workbench,0,NA,NA,NA,0,NA,0,NA" in lines
    for invalid in (one + one, one.replace("01-02", "01-01"), two.replace("12", "NaN")):
        try:
            list(summarize(StringIO(header + invalid)))
        except ValueError:
            continue
        raise AssertionError("invalid study record accepted")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--template", action="store_true")
    action.add_argument("--self-test", action="store_true")
    action.add_argument("--report", type=Path)
    args = parser.parse_args()
    if args.template:
        template(sys.stdout)
    elif args.self_test:
        self_test()
    else:
        try:
            with args.report.open(encoding="utf-8-sig", newline="") as ledger:
                print(*summarize(ledger), sep="\n")
        except (OSError, ValueError) as error:
            parser.error(str(error))
