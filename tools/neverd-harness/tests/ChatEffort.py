#!/usr/bin/env python3
"""Matched five-way reasoning trials. Live is explicit and billable; never use an LLM to grade."""

import argparse
from collections import Counter
import hashlib
import json
from math import ceil
from pathlib import Path
import signal
from statistics import median
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatLive as live  # noqa: E402
import ChatReplay as replay  # noqa: E402


MODES = ("auto", "low", "medium", "high", "xhigh")
CAP = 8192
# Fixed answers, no sampling until a preferred result appears. History is public
# synthetic test data, seeded on disk without calling the model to create it.
CASES = (
    (
        "case",
        "Uppercase the following text. Output only the converted text: delta-nine",
        "DELTA-NINE",
        [],
    ),
    (
        "constraints",
        "正整数 a<b<c，a+b+c=19，ab+bc+ca=104。只输出 a,b,c 三个数，用英文逗号隔开，不要空格。",
        "2,7,10",
        [],
    ),
    (
        "carry",
        "At 23:47 on Monday a timer starts for 139 minutes. Give only the end weekday and 24-hour time as Weekday HH:MM.",
        "Tuesday 02:06",
        [],
    ),
    (
        "context",
        "What if C stops waiting? Give only the number of tasks still in cycles.",
        "2",
        [
            (
                "Diagnose deadlock: A waits for B, B for A, C for D, D for C and E for D. No other waits.",
                "There are two cycles.",
            )
        ],
    ),
    (
        "arrangements",
        "1 到 6 各用一次排成一行，相邻两数之差的绝对值不能为 1。有多少种排法？仅输出整数。",
        "90",
        [],
    ),
    (
        "copy",
        "Repeat exactly the text after the colon, without quotes: "
        + "orange-blue-" * 16
        + "END",
        "orange-blue-" * 16 + "END",
        [],
    ),
    (
        "code",
        "Give only the output of this Python code:\n```python\nf = [lambda x: x+i for i in range(4)]\nprint(sum(g(j) for j,g in enumerate(f)))\n```",
        "18",
        [],
    ),
    (
        "recall",
        "What is the current label? Only the label.",
        "IRIS-58",
        [
            ("The label is ELM-32.", "OK."),
            ("Correction: use IRIS-58 instead.", "Updated."),
        ],
    ),
    (
        "subsets",
        "How many ten-bit strings contain exactly four ones, with no two ones adjacent? Return only a decimal integer.",
        "35",
        [],
    ),
    (
        "schedule",
        "Optimize makespan on two identical workers. Non-preemptive tasks A,B,C,D,E take 3,5,4,6,2 hours respectively. "
        "C needs A, D needs B and E needs C. All start as early as the schedule allows. Output only the minimum total hours.",
        "11",
        [],
    ),
)


def schedule():
    # Five cyclic orders and their reversals. Each mode occurs twice in each
    # position, and immediately precedes every other mode twice.
    for i, case in enumerate(CASES):
        order = [(j + i) % 5 for j in (0, 1, 4, 2, 3)]
        for slot, j in enumerate(order if i < 5 else reversed(order)):
            yield case, MODES[j], slot


def trial(cli, model, case, mode, server=None):
    name, prompt, expected, history = case
    profile = dict(model, reasoningEffort="" if mode == "auto" else mode)
    with live.project(cli, profile, "morph", CAP, server, effort_judge=True) as c:
        if history:
            live.seed(c, history)
            c.reopen()
        row, elapsed, first, events = live.ask(c, prompt)
        usage = row.get("turnUsage", {})
        decision = usage.get("effort", {})
        judge = usage.get("phases", {}).get("judge", {})
        requests = [e for e in events if e["kind"] == "effort_judge_request"]
        ratings = [e for e in events if e["kind"] == "effort_judge_response"]
        posts = live.posts(events, c.model, None, "responses")
        totals = c.context()["sessionTotals"]
        live.check(row["status"] == "succeeded" and type(first) is int)
        live.check(
            len(ratings)
            == len(requests)
            == judge.get("requests", 0)
            <= int(mode == "auto")
        )
        live.check(len(posts) == 1 and posts[0]["kind"] == "answer")
        post = posts[0]
        level = post["requestedEffort"]
        live.check(level == decision["level"] and level in MODES[1:])
        live.check(mode == "auto" or (mode == level and decision["reason"] == "manual"))
        live.check(post["cap"] == CAP and post["receipt"] and not post["limited"])
        live.check(not post.get("failed") and not post["reportedModelChanged"])
        live.check(totals["requests"] == 1 + len(requests) and totals["unknown"] == 0)
        if judge:
            live.check(ratings[0]["usage"] == judge and requests[0]["model"] == c.model)
            live.check(not judge["estimated"] and not judge["incomplete"])
            live.check(
                server
                or ratings[0].get("reportedModelHash") == post["reportedModelHash"]
            )
        for key in ("input", "output"):
            live.check(totals[key] == usage[key] == post[key] + judge.get(key, 0))
        digest = live.answer_digest(row["text"])
        return dict(
            case=name,
            mode=mode,
            level=level,
            reason=decision["reason"],
            correct=digest == live.answer_digest(expected),
            answerDigest=digest,
            elapsedMs=elapsed,
            firstTextMs=first,
            requests=totals["requests"],
            input=usage["input"],
            output=usage["output"],
            cached=usage.get("cached"),
            judge=judge,
            reportedModelHash=post["reportedModelHash"],
        )


def summarize(rows):
    live.check(len(rows) == len(CASES) * len(MODES))
    live.check(len({row["reportedModelHash"] for row in rows}) == 1)
    summary = {}
    for mode in MODES:
        group = [r for r in rows if r["mode"] == mode]
        live.check({r["case"] for r in group} == {c[0] for c in CASES})
        times = sorted(r["elapsedMs"] for r in group)
        summary[mode] = dict(
            correct=sum(r["correct"] for r in group),
            cases=len(group),
            medianMs=median(times),
            p90Ms=times[ceil(len(times) * 0.9) - 1],
            medianFirstTextMs=median(r["firstTextMs"] for r in group),
            input=sum(r["input"] for r in group),
            output=sum(r["output"] for r in group),
            requests=sum(r["requests"] for r in group),
            levels=Counter(r["level"] for r in group),
            judgeTokens=sum(
                r["judge"].get(k, 0) for r in group for k in ("input", "output")
            ),
            judgeMs=sum(r["judge"].get("ms", 0) for r in group),
        )
    return summary


def self_test(cli):
    orders = list(schedule())
    assert len(orders) == 50
    assert set(Counter((m, s) for _, m, s in orders).values()) == {2}
    pairs = Counter((a[1], b[1]) for a, b in zip(orders, orders[1:]) if b[2])
    assert len(pairs) == 20 and set(pairs.values()) == {2}
    assert len({(c[0], m) for c, m, _ in orders}) == len(orders)
    model = dict(
        protocol="responses",
        url="https://api.morphllm.com",
        model=replay.MORPH_FLASH,
        capabilities=dict(effort=dict(supported_levels=list(MODES[1:]))),
    )
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            rows = []
            for case, mode, _ in orders:
                server.plan, server.requests, server.times = [], [], []
                rating = mode == "auto" and case[0] in {
                    "carry",
                    "arrangements",
                    "recall",
                    "subsets",
                }
                if rating:
                    server.plan.append(replay.protocol_reply("responses", "high"))
                answer = "wrong" if mode == "low" and case == CASES[0] else case[2]
                server.plan.append(replay.protocol_reply("responses", answer))
                row = trial(cli, model, case, mode, server)
                assert row["requests"] == len(server.requests) == len(server.plan)
                assert row["correct"] == (answer == case[2])
                if rating:
                    assert row["level"] == "high" and row["reason"] == "judge"
                rows.append(row)
            summary = summarize(rows)
            assert summary["low"]["correct"] == 9
            assert summary["auto"]["judgeTokens"] == 4 * (112 + 30)
        finally:
            server.shutdown()
    print(
        "PASS: balanced five-way comparison, judge accounting and planted wrong answer"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--self-test", action="store_true")
    action.add_argument("--live", choices=["morph"])
    parser.add_argument("--samples", type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error("Assertions must be enabled")
    cli = args.cli.resolve()
    if args.self_test:
        self_test(cli)
        return
    if not args.samples or not hasattr(signal, "alarm"):
        parser.error("Live comparison requires --samples and a POSIX deadline")

    def expired(*_):
        raise TimeoutError()

    signal.signal(signal.SIGALRM, expired)
    model = json.loads((Path.home() / ".nd_harness/config.json").read_bytes())["model"]
    endpoint = live.route(model, args.live)
    version = hashlib.sha256(cli.read_bytes()).hexdigest()
    suite = hashlib.sha256(json.dumps(CASES).encode()).hexdigest()
    rows = []
    with args.samples.open("x", encoding="utf-8") as output:
        for case, mode, slot in schedule():
            signal.alarm(120)
            row = trial(cli, model, case, mode)
            signal.alarm(0)
            live.check(
                row["reportedModelHash"]
                and (
                    not rows or row["reportedModelHash"] == rows[0]["reportedModelHash"]
                )
            )
            row.update(
                source="live",
                version=version,
                suite=suite,
                slot=slot,
                model=model["model"],
                route=endpoint,
                cap=CAP,
            )
            print(json.dumps(row), file=output, flush=True)
            print(
                row["case"],
                mode,
                row["level"],
                row["reason"],
                row["correct"],
                row["elapsedMs"],
                flush=True,
            )
            rows.append(row)
    live.check(hashlib.sha256(cli.read_bytes()).hexdigest() == version)
    print(json.dumps(summarize(rows), indent=2))


if __name__ == "__main__":
    main()
