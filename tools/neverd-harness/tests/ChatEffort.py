#!/usr/bin/env python3
"""Matched reasoning trials. Live is explicit and billable; never use an LLM to grade."""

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
from ChatEffortTasks import TASKS, Task, Turn  # noqa: E402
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


BASIC = tuple(Task(k, (Turn(q, a),), tuple(h)) for k, q, a, h in CASES)
STUDY_MODES = ("local", *MODES)
WORKSPACE_CAP = 4096  # Leave room for the read-only tool catalog and its results.


def schedule(study, baseline=False):
    # Each mode occurs twice in every position and precedes each other mode
    # twice. Optional old/new hybrid pairs alternate AB/BA, within each half.
    tasks, modes = (TASKS, STUDY_MODES) if study else (BASIC, MODES)
    order = (0, 1, 5, 2, 4, 3) if study else (0, 1, 4, 2, 3)
    for i, task in enumerate(tasks):
        sequence = order if study or i < 5 else reversed(order)
        for slot, j in enumerate(sequence):
            mode = modes[(i + j) % len(modes)]
            if baseline and mode == "auto" and not i % 2:
                yield task, "baseline", slot
            yield task, mode, slot
            if baseline and mode == "auto" and i % 2:
                yield task, "baseline", slot


def verify_reads(events, expected):
    # The answer alone could be a guess. Require a successful receipt of
    # the exact synthetic content and a new model step for each dependency.
    reads, results = [], {}
    step = extra = 0
    for e in events:
        if e["kind"] == "model_request":
            step += 1
        elif e["kind"] == "tool_request":
            if e["tool"] == "read_project_file":
                reads.append((step, e["callId"], e["arguments"].get("path")))
            elif e["tool"] != "submit_result":
                extra += 1
        elif e["kind"] == "tool_result" and e["tool"] == "read_project_file":
            results[e["callId"]] = e["result"]
    rounds = len({s for s, _, _ in reads})
    valid = rounds == len(reads) == len(expected) == len(results) and not extra
    for (_, key, path), (name, text) in zip(reads, expected):
        result = results.get(key, {})
        valid &= (
            path == result.get("path") == name
            and result.get("text") == text
            and not result.get("error")
            and not result.get("isError")
        )
    return dict(verified=valid, reads=len(reads), rounds=rounds, otherTools=extra)


def measure(c, task, turn, index, mode, cap, previous):
    row, elapsed, first, events = live.ask(c, turn.prompt)
    usage = row.get("turnUsage", {})
    decision = usage.get("effort", {})
    judge = usage.get("phases", {}).get("judge", {})
    requests = [e for e in events if e["kind"] == "effort_judge_request"]
    ratings = [e for e in events if e["kind"] == "effort_judge_response"]
    steps = [e["effort"] for e in events if e["kind"] == "model_request"]
    posts = live.posts(events, c.model, None, "responses", workspace=c.workspace)
    totals = c.context()["sessionTotals"]
    live.check(row["status"] == "succeeded" and type(first) is int)
    live.check(
        len(ratings)
        == len(requests)
        == judge.get("requests", 0)
        <= int(mode in ("auto", "baseline"))
    )
    live.check(len(posts) == len(steps) > 0 and (c.workspace or len(posts) == 1))
    live.check(steps[-1]["level"] == decision["level"])
    for post, step in zip(posts, steps):
        level = post["requestedEffort"]
        live.check(
            post["kind"] == "answer" and level == step["level"] and level in MODES[1:]
        )
        if mode in MODES[1:]:
            live.check(mode == level and step["reason"] == "manual")
        live.check(post["cap"] == cap and post["receipt"] and not post["limited"])
        live.check(not post.get("failed") and not post["reportedModelChanged"])
    if judge:
        live.check(ratings[0]["usage"] == judge and requests[0]["model"] == c.model)
        live.check(not judge["estimated"] and not judge["incomplete"])
        live.check(ratings[0].get("reportedModelHash") == posts[0]["reportedModelHash"])
    count = len(posts) + len(requests)
    live.check(
        totals["requests"] - previous.get("requests", 0) == count
        and totals["unknown"] == 0
    )
    for key in ("input", "output"):
        live.check(
            totals[key] - previous.get(key, 0)
            == usage[key]
            == sum(p[key] for p in posts) + judge.get(key, 0)
        )
    previous.update(totals)
    digest = live.answer_digest(row["text"])
    answer = digest == live.answer_digest(turn.answer)
    # Notes are shown to the user too. Distinguish a correct submitted
    # value with extra commentary from a correct visible reply, never
    # substituting the former for the latter in the score.
    delivery = next(
        (e["result"] for e in events if e["kind"] == "result_submitted"), {}
    )
    value = live.answer_digest(delivery.get("answer", row["text"]))
    evidence = verify_reads(events, turn.reads)
    # Export no provider bodies, tool text, paths, call IDs or project data.
    return dict(
        case=task.name if not index else f"{task.name}/{index + 1}",
        task=task.name,
        mode=mode,
        workspace=c.workspace,
        cap=cap,
        level=decision["level"],
        reason=decision["reason"],
        steps=steps,
        correct=answer and evidence["verified"],
        answerCorrect=answer,
        valueCorrect=value == live.answer_digest(turn.answer),
        notes=len(delivery.get("caveats", [])),
        gaps=len(delivery.get("unresolved", [])),
        answerDigest=digest,
        elapsedMs=elapsed,
        firstTextMs=first,
        requests=count,
        input=usage["input"],
        output=usage["output"],
        cached=usage.get("cached"),
        judge=judge,
        reportedModelHash=posts[0]["reportedModelHash"],
        **evidence,
    )


def trial(cli, model, task, mode, server=None):
    profile = dict(model, reasoningEffort=mode if mode in MODES[1:] else "")
    workspace = bool(task.turns[0].reads)
    cap = WORKSPACE_CAP if workspace else CAP
    with live.project(
        cli,
        profile,
        "morph",
        cap,
        server,
        workspace=workspace,
        effort_judge=mode != "local",
    ) as c:
        if task.history:
            live.seed(c, task.history)
            c.reopen()
        live.check(
            c.state["modelSettings"]["reasoningEffort"] == profile["reasoningEffort"]
        )
        if workspace:
            live.check(c.state["toolAccess"] == "read-only")
        previous = {}
        for i, turn in enumerate(task.turns):
            for name, text in turn.reads:
                with (c.book / name).open("x", encoding="utf-8") as f:
                    f.write(text)
            yield measure(c, task, turn, i, mode, cap, previous)


def summarize(rows, study, baseline=False):
    tasks, modes = (TASKS, STUDY_MODES) if study else (BASIC, MODES)
    if baseline:
        modes += ("baseline",)
    cases = Counter(t.name for t in tasks for _ in t.turns)
    live.check(len(rows) == sum(cases.values()) * len(modes))
    live.check(len({r["reportedModelHash"] for r in rows if not r["workspace"]}) == 1)
    summary = {}
    for mode in modes:
        group = [r for r in rows if r["mode"] == mode]
        live.check(Counter(r["task"] for r in group) == cases)
        live.check(len({r["case"] for r in group}) == len(group))
        times = sorted(r["elapsedMs"] for r in group)
        summary[mode] = dict(
            correct=sum(r["correct"] for r in group),
            cases=len(group),
            tasksCorrect=len(cases)
            - len({r["task"] for r in group if not r["correct"]}),
            answersCorrect=sum(r["answerCorrect"] for r in group),
            valuesCorrect=sum(r["valueCorrect"] for r in group),
            turnsWithNotes=sum(bool(r["notes"]) for r in group),
            turnsWithGaps=sum(bool(r["gaps"]) for r in group),
            verifiedChains=sum(r["workspace"] and r["verified"] for r in group),
            reads=sum(r["reads"] for r in group),
            medianMs=median(times),
            p90Ms=times[ceil(len(times) * 0.9) - 1],
            medianFirstTextMs=median(r["firstTextMs"] for r in group),
            input=sum(r["input"] for r in group),
            output=sum(r["output"] for r in group),
            requests=sum(r["requests"] for r in group),
            levels=Counter(r["level"] for r in group),
            judgeRequests=sum(bool(r["judge"]) for r in group),
            judgeTokens=sum(
                r["judge"].get(k, 0) for r in group for k in ("input", "output")
            ),
            judgeMs=sum(r["judge"].get("ms", 0) for r in group),
        )
    return summary


def mock_call(key, name, **args):
    return dict(
        status="completed",
        usage=dict(input_tokens=112, output_tokens=30),
        output=[
            dict(
                type="function_call",
                call_id=key,
                name=name,
                arguments=json.dumps(args),
            )
        ],
    )


def self_test(cli):
    model = dict(
        protocol="responses",
        url="https://api.morphllm.com",
        model=replay.MORPH_FLASH,
        capabilities=dict(effort=dict(supported_levels=list(MODES[1:]))),
    )
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for study in (False, True):
                orders = list(schedule(study))
                assert len(orders) == (72 if study else 50)
                assert set(Counter((m, s) for _, m, s in orders).values()) == {2}
                pairs = Counter(
                    (a[1], b[1]) for a, b in zip(orders, orders[1:]) if b[2]
                )
                assert len(pairs) == (30 if study else 20) and set(pairs.values()) == {
                    2
                }
                rows = []
                for task, mode, _ in orders:
                    server.plan, server.requests, server.times = [], [], []
                    rating = mode == "auto" and task.name in {
                        "carry",
                        "arrangements",
                        "recall",
                        "subsets",
                        "orders",
                        "digits",
                        "change",
                        "matrix",
                        "weights",
                    }
                    if rating:
                        server.plan.append(replay.protocol_reply("responses", "high"))
                    wrong = mode == "low" and task == orders[0][0]
                    for i, turn in enumerate(task.turns):
                        for j, (path, _) in enumerate(turn.reads):
                            server.plan.append(
                                mock_call(f"id_{i}_{j}", "read_project_file", path=path)
                            )
                        server.plan.append(
                            replay.protocol_reply(
                                "responses", "wrong" if wrong else turn.answer
                            )
                        )
                    samples = list(trial(cli, model, task, mode, server))
                    assert (
                        sum(r["requests"] for r in samples)
                        == len(server.requests)
                        == len(server.plan)
                    )
                    assert all(r["verified"] and r["correct"] != wrong for r in samples)
                    if rating:
                        assert samples[0]["steps"][0] == dict(
                            level="high", reason="judge"
                        )
                    rows.extend(samples)
                summary = summarize(rows, study)
                assert summary["low"]["correct"] == (13 if study else 9)
                assert summary["auto"]["judgeTokens"] == (5 if study else 4) * (
                    112 + 30
                )
                if study:
                    assert summary["auto"]["reads"] == 16
                    assert summary["local"]["judgeTokens"] == 0
                    assert summary["local"]["verifiedChains"] == 8
            # A valid caveat remains visible, even for a literal task.
            # The answer field alone must not make the strict score pass.
            task = next(t for t in TASKS if t.name == "roster")
            turn = task.turns[0]
            server.requests, server.times = [], []
            server.plan = [
                mock_call(f"read{i}", "read_project_file", path=path)
                for i, (path, _) in enumerate(turn.reads)
            ] + [
                mock_call(
                    "done",
                    "submit_result",
                    result=dict(
                        answer=turn.answer,
                        findings=[],
                        unresolved=[],
                        caveats=["The end of the second shift is provisional."],
                    ),
                )
            ]
            (row,) = trial(cli, model, task, "auto", server)
            assert row["verified"] and row["valueCorrect"] and row["notes"] == 1
            assert not row["correct"] and not row["answerCorrect"]
            request = server.requests[-1]
            submit = next(t for t in request["tools"] if t["name"] == "submit_result")
            fields = submit["parameters"]["properties"]["result"]["properties"]
            assert "omit caveats" in request["instructions"]
            assert "shown to the user" in fields["caveats"]["description"]
            # Missing, stale, duplicate and parallel guesses aren't successful chains.
            events = []
            expected = (("a", "first"), ("b", "second"))
            for name, text in expected:
                events.extend(
                    [
                        dict(kind="model_request"),
                        dict(
                            kind="tool_request",
                            callId=name,
                            tool="read_project_file",
                            arguments=dict(path=name),
                        ),
                        dict(
                            kind="tool_result",
                            callId=name,
                            tool="read_project_file",
                            result=dict(path=name, text=text),
                        ),
                    ]
                )
            assert verify_reads(events, expected)["verified"]
            for bad in (
                events[:-1],
                events[:3] + events[4:],
                events + events[:3],
                events[3:] + events[:3],
            ):
                assert not verify_reads(bad, expected)["verified"]
            events[-1]["result"]["text"] = "stale"
            assert not verify_reads(events, expected)["verified"]
        finally:
            server.shutdown()
    print(
        "PASS: balanced five/six-way comparisons, judge costs, serial reads and planted errors"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--self-test", action="store_true")
    action.add_argument("--live", choices=["morph"])
    parser.add_argument("--samples", type=Path)
    parser.add_argument(
        "--study",
        action="store_true",
        help="billable six-way comparison including read-only tool chains",
    )
    parser.add_argument(
        "--baseline-cli",
        type=Path,
        help="also run the old hybrid policy with a trusted reference build",
    )
    args = parser.parse_args()
    if not __debug__:
        parser.error("Assertions must be enabled")
    cli = args.cli.resolve()
    if args.baseline_cli and not (args.live and args.study):
        parser.error("--baseline-cli requires --live and --study")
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
    baseline = args.baseline_cli.resolve() if args.baseline_cli else None
    versions = {
        f: hashlib.sha256(f.read_bytes()).hexdigest() for f in (cli, baseline) if f
    }
    suite = hashlib.sha256(
        json.dumps(TASKS if args.study else CASES).encode()
    ).hexdigest()
    rows = []
    with args.samples.open("x", encoding="utf-8") as output:
        for task, mode, slot in schedule(args.study, bool(baseline)):
            exe = baseline if mode == "baseline" else cli
            signal.alarm(120)
            for row in trial(exe, model, task, mode):
                # The runtime only exposes provider identity hashes on text-only trials.
                if not row["workspace"]:
                    live.check(
                        row["reportedModelHash"]
                        and (
                            not rows
                            or row["reportedModelHash"] == rows[0]["reportedModelHash"]
                        )
                    )
                row.update(
                    source="live",
                    version=versions[exe],
                    suite=suite,
                    slot=slot,
                    model=model["model"],
                    route=endpoint,
                )
                print(json.dumps(row), file=output, flush=True)
                print(
                    row["case"],
                    mode,
                    row["level"],
                    row["reason"],
                    row["correct"],
                    row["elapsedMs"],
                    row["requests"],
                    flush=True,
                )
                rows.append(row)
            signal.alarm(0)
    for f, version in versions.items():
        live.check(hashlib.sha256(f.read_bytes()).hexdigest() == version)
    print(json.dumps(summarize(rows, args.study, bool(baseline)), indent=2))


if __name__ == "__main__":
    main()
