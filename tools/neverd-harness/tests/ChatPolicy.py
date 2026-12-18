#!/usr/bin/env python3
"""Paired DeepSeek chat policy experiments. Only a loopback server, never a saved account."""

import argparse
import hashlib
import itertools
import json
from pathlib import Path
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatLive as live  # noqa: E402
import ChatReplay as replay  # noqa: E402
import ChatScore as score  # noqa: E402

ARMS = ("fragment", "prefix", "sparse")
TASKS = {
    "en": (
        "Correction: 37 blue kites, not 42.",
        "Read the autumn notes.",
        "How many blue kites?",
        "Spring. ",
        "Autumn. ",
    ),
    "zh": (
        "更正：蓝风筝有 37 只，不是 42 只。",
        "请阅读秋天的笔记。",
        "蓝风筝有几只？",
        "春天。",
        "秋天。",
    ),
    "mixed": (
        "蓝风筝 Blue Kite: 37, not 42.",
        "Read the autumn notes.",
        "How many? 请确认。",
        "Spring. ",
        "Autumn. ",
    ),
}


def trial(version, model, cache, language, pressure, fault, repeat, arm):
    correction, note, question, spring, autumn = TASKS[language]
    long = pressure != 0
    due = pressure == 49500
    prepare = arm == "sparse" and long
    eligible = cache == "warm" and due

    def reply(text, tokens=112, stop="stop"):
        # Hold receipts fixed across arms; matching wire prefixes are not cache receipts.
        return replay.chat(
            text, stop, tokens=tokens, cached=max(90, tokens - 128) if cache == "warm" else 0
        )

    history = [(correction, spring * 11500 if long else "OK")]
    plan = [reply(history[0][1], 22000 if long else 112)]
    if long:
        history.append((note, autumn * 6100))
        plan.append(reply(history[-1][1], pressure))
    if prepare or due:
        plan.append(reply(replay.SUMMARY, 22000))
    draft = replay.DRAFT if fault == "cutoff" else ""
    plan.extend([reply(draft, stop="length" if draft else "stop"), reply("37")])
    label = f"paired_{model}_{cache}_{language}_{pressure}_{fault}_{repeat}_{arm}"
    prefix = "reuse" if arm == "prefix" else "control"
    with replay.case(label, plan, model=model, prefix_test=prefix, policy_test="control") as c:
        start = time.monotonic()
        for prompt, _ in history:
            c.ask(prompt)
        if prepare:
            assert c.manage("prepare")
            c.wait_summary("ready")
        primary = time.monotonic()
        row = c.ask(question)
        end = time.monotonic()
        usage = c.usage
        totals = usage["sessionTotals"]
        phases = row["turnUsage"]["phases"]
        assert usage["compactions"] == int(due)
        assert bool(phases.get("prepared")) == (prepare and due)
        if prepare:
            assert usage["previewTotals"]["unused"] == int(not due)
        evidence = phases.get("prefixExperiment")
        assert bool(evidence) == (eligible and not prepare), phases
        if evidence:
            assert evidence["eligible"] and evidence["mode"] == prefix
            n = evidence["messages"]
            prior, summary = c.requests[len(history) - 1 : len(history) + 1]
            assert n > 1 and (prior["messages"][:n] == summary["messages"][:n]) == (arm == "prefix")
        if due or prepare:
            assert spring in str(c.requests[len(history)]) and autumn not in str(
                c.requests[len(history)]
            )
        wires = [str(body) for body in c.requests[-2:]]
        kept = all(correction in wire for wire in wires)
        if long:
            assert all(autumn in wire and (spring in wire) != due for wire in wires)
        # Include background POSTs even when there is no foreground audit for them.
        kinds = ["setup"] * len(history)
        if prepare:
            kinds.append("prepared-summary" if due else "unused-summary")
        elif due:
            kinds.append("summary")
        posts = score.mock_posts([*kinds, "answer", "recovery"], c.requests, plan)
        assert len(posts) == totals["requests"] and not totals["unknown"], totals
        for key in ("input", "output"):
            assert sum(p[key] for p in posts) == totals[key]
        settings = c.state["modelSettings"]
        expected = draft + "37"
        exact = row["text"] == expected
        consistent = (
            row["text"].startswith(draft) and row["text"].count(draft) == 1 if draft else None
        )
        assert kept and exact and consistent is not False
        sample = dict(
            source="mock",
            suite="paired-policy-v1",
            track="matched",
            model=model,
            currency="test-unit",
            cache=cache,
            language=language,
            length="long" if long else "short",
            product=arm,
            version=version,
            route="loopback-chat",
            context=settings["contextTokens"],
            output=settings["outputTokens"],
            timeoutSeconds=settings["timeoutSeconds"],
            effort=settings.get("reasoningEffort") or "server-default",
            case=f"correct-{pressure}",
            repeat=repeat,
            fault=fault,
            taskDigest=score.task_digest(
                question, history, expected, [pressure, cache, fault, draft]
            ),
            status=row["status"],
            passed=kept and exact,
            manual=False,
            correctionKept=kept,
            draftConsistent=consistent,
            firstTextMs=phases["firstTextMs"],
            primaryElapsedMs=round((end - primary) * 1000),
            elapsedMs=round((end - start) * 1000),
            summaryWaitMs=live.summary_wait(
                [e for e in c.events() if e.get("runId") == row["runId"]]
            ),
            posts=posts,
        )
        # No notebook content in samples. Verify both the shared inputs and
        # the final exact compaction cut before treating this as a pair.
        wire = [p["fingerprint"] for p in posts if "summary" not in p["kind"]]
        cut = (evidence["head"], evidence["cut"], evidence["messages"]) if evidence else None
        return sample, wire, cut


def fixture(cli):
    replay.args = argparse.Namespace(cli=cli)
    replay.passed = set()
    version = hashlib.sha256(cli.read_bytes()).hexdigest()
    samples = []
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        replay.server = server
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for cell in itertools.product(
                ("deepseek-flash", "deepseek-v4-pro"),
                ("warm", "cold"),
                TASKS,
                (49500, 44000, 0),
                ("cutoff", "empty"),
                (1, 2),
            ):
                wires, cuts = [], []
                for arm in ARMS if cell[-1] == 1 else reversed(ARMS):
                    sample, wire, cut = trial(version, *cell, arm)
                    samples.append(sample)
                    wires.append(wire)
                    if cut:
                        cuts.append(cut)
                assert wires[0] == wires[1] == wires[2], cell
                assert not cuts or len(cuts) == 2 and cuts[0] == cuts[1]
        finally:
            server.shutdown()
    return samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    parser.add_argument("--samples", type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error("policy trials require assertions")
    samples = fixture(args.cli.resolve())
    report = score.scoreboard(samples)
    assert len(samples) == len(replay.passed) == 432
    assert len(report["boards"]) == 48 and len(report["overall"]) == 2
    for board in report["boards"] + report["overall"]:
        assert board["comparable"] and board["repeated"] and len(board["pairs"]) == 3
        for row in board["rows"]:
            assert row["qualified"]["rate"] == row["correction"]["rate"] == 1
            assert row["falseSuccess"]["rate"] == 0 and not row["missingCosts"]
    for board in report["overall"]:
        for row in board["rows"]:
            assert row["unusedSummaryPosts"] == (24 if row["product"] == "sparse" else 0)
        print("PAIRED", json.dumps(board))
    if args.samples:
        with args.samples.open("x", encoding="utf-8") as out:
            for sample in samples:
                print(json.dumps(sample), file=out)
    print("Passed", len(samples), "paired policy replays")


if __name__ == "__main__":
    main()
