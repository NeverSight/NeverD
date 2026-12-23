#!/usr/bin/env python3
"""Public panel boundary checks. No local profile, credentials or remote requests."""

from contextlib import nullcontext, redirect_stdout
from copy import deepcopy
from io import StringIO
import json
from pathlib import Path
import sys
import threading
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena  # noqa: E402
import ChatHoldout as holdout  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatScore as score  # noqa: E402


MODEL = dict(
    url="https://api.morphllm.com", protocol="responses", model=live.replay.MORPH_FLASH,
    contextTokens=16384, outputTokens=128, timeoutSeconds=live.TIMEOUT,
)


def passed(name):
    print("RUN panel_contract_" + name, flush=True)


def reject(name, run):
    try:
        run()
    except ValueError:
        passed(name)
        return
    raise AssertionError(name)


def plan_for(pin, *, peers=False, suite=holdout.MULTILINGUAL):
    pins = {p: dict(version=None, matched="absent", defaults="absent") for p in arena.PRODUCTS}
    pins["neverd"] = pin
    if peers:
        pins["deepseek-harness"] = dict(pin, version="synthetic")
    return arena.freeze(pins, "mock", suite, draw="ab" * 16)


def only_defaults(cli, pin):
    native = dict(pin, matched="absent")
    plan = plan_for(native)
    with patch.object(live, "project", side_effect=AssertionError("opened a project")):
        for name, changed in (
            ("absent", dict(native, defaults="absent")),
            ("version", dict(native, version="another")),
            ("cap", dict(native, defaults=dict(native["defaults"], output=512))),
            ("route", dict(native, defaults=dict(native["defaults"], route="another"))),
            ("both", dict(pin, matched=dict(pin["matched"], context=16384))),
        ):
            reject("pin_" + name, lambda: list(arena.record(plan_for(changed), cli, MODEL, True)))
    with live.replay.ThreadingHTTPServer(("127.0.0.1", 0), live.replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            # Standalone native track: distinct cases from the two-track run.
            with redirect_stdout(StringIO()):
                own = list(arena.record(plan, cli, MODEL, server))
        finally:
            server.shutdown()
    assert len(own) == 132
    report, matched = arena.evaluate(plan, own)
    assert not matched and not report["defaultExperience"] and arena.recording_complete(plan, report)
    assert not arena.recording_complete(plan, arena.evaluate(plan, own[:-1])[0])
    for row in own:
        assert row["track"] == "defaults" and row["output"] == 128 and row["context"] == 16384
        assert len(row["trace"]) == 2 and all(p["cap"] <= 128 for p in row["posts"])
        passed(f"defaults_{row['case']}_{row['repeat']}")


def timeout(cli, pin):
    # Exercise the collector, including the boundary between completed and
    # interrupted turns. Replace transport and deadline on all platforms.
    plan = plan_for(dict(pin, matched="absent"))
    c = Mock(model=MODEL["model"], state=dict(modelSettings=MODEL, toolAccess="chat-only"), rows=[])
    body = dict(model=c.model, input=[], max_output_tokens=128)
    prefix = [
        dict(kind="model_request", runId="first", request=body),
        dict(kind="model_response", runId="first", usage=dict(input_tokens=27, output_tokens=4)),
    ]
    first = (dict(status="succeeded", text="OK", runId="first"), 1, None, prefix)
    pending = [
        dict(kind="effort_judge_request", runId="private", cap=128),
        dict(kind="effort_judge_response", runId="private",
             usage=dict(requests=1, estimated=False, incomplete=False, input=8, output=3)),
        dict(kind="model_request", runId="private", request=body),
    ]
    for name, replies, audit, kinds, tokens in (
        ("empty", [TimeoutError()], [], [], 0),
        ("torn", [first, TimeoutError()], ValueError("private"), ["answer"], 31),
        ("pending", [first, TimeoutError()], prefix + pending, ["answer", "judge", "answer"], 42),
    ):
        c.events.side_effect = audit if isinstance(audit, Exception) else None
        c.events.return_value = audit
        with (
            patch.object(arena.signal, "alarm", create=True),
            patch.object(live, "project", return_value=nullcontext(c)) as setup,
            patch.object(live, "ask", side_effect=replies) as ask,
        ):
            row, = arena.record(plan, cli, MODEL)
        assert setup.call_count == 1 and ask.call_count == len(replies)
        assert row["status"] == "timeout" and not row["trace"] and "private" not in json.dumps(row)
        assert [p["kind"] for p in row["posts"]] == kinds
        _, cells = arena.qualify(plan, [row])
        metrics = score.measure(list(cells.values()))
        assert metrics["knownWastedTokens"] == tokens and metrics["missingUsage"] == 1
        assert metrics["totalCost"] is None and metrics["wastedTokens"] is None
        passed("timeout_" + name)


def sample(slot, answers):
    trace = [
        dict(action=step["action"], answer=answer, observed=True, status="succeeded", posts=1)
        for step, answer in zip(slot["script"], answers, strict=True)
    ]
    post = dict(kind="answer", input=10, output=5, cached=2, cost=None, receipt=True,
                fingerprint="private", reportedModelHash="f" * 64, toolCount=0, cap=slot["output"])
    return dict(slot, publicAnswer=answers[-1], manual=False, status="succeeded",
                trace=trace, posts=[post.copy() for _ in trace], firstTextMs=1, elapsedMs=2)


def accounting(pin):
    plan = plan_for(pin, peers=True, suite=holdout.BLIND)
    answers = {t["case"]: t["answers"] for t in plan["tasks"]}
    rows = [sample(s, answers[s["case"]]) for s in arena.roster(plan)]
    rates = dict(planDigest=plan["digest"], usdPerMillion={
        p: {t: [1, 2, 4] for t in arena.TRACKS} for p in arena.PRODUCTS
    })
    for track in arena.TRACKS:
        for n in (0, 1):
            changed = deepcopy(rows)
            last = next(r for r in reversed(changed) if r["track"] == track)
            last.update(status="timeout", publicAnswer="", trace=[], posts=last["posts"][:n])
            defaults = []
            report, matched = arena.evaluate(plan, changed, tariffs=rates, defaults=defaults)
            assert bool(report["comparison"]) == bool(matched) == (track == "defaults")
            assert bool(report["defaultExperience"]) == bool(defaults) == (track == "matched")
            arm = next(c for c in report["coverage"]
                       if c["track"] == track and c["product"] == last["product"])
            m = arm["metrics"]
            assert m["qualified"]["n"] == 22 and m["qualified"]["passed"] == 21
            assert m["posts"] == 42 + n and m["knownWastedTokens"] == n * 15
            assert m["missingUsage"] == m["missingCosts"] == m["missingCache"] == 1
            assert m["timedOutTrials"] == sum(p["missingCosts"] for p in arm["revisionPanels"]) == 1
            assert all(m[k] is None for k in (
                "totalCost", "costPerQualified", "wastedTokens", "observedCacheHitRate",
            ))
            assert "incomplete-accounting" in arm["evidenceGaps"]
            _, cells = arena.qualify(plan, changed, rates)
            trials = [r for r in cells.values() if r["track"] == track]
            assert not score.scoreboard(trials)["overall"][0]["comparable"]
            reject(f"last_{track}_{n}", lambda: score.blind_sheet(trials))


def review(pin):
    plan = plan_for(dict(pin, defaults="absent"), peers=True)
    good, bad = "00123456", "٠١٢٣٤٥٦٧"
    samples = [
        sample(s, [good if s["product"] == "neverd" else bad, good])
        for s in arena.roster(plan) if s["family"] == "assistant"
    ]
    _, cells = arena.qualify(plan, samples)
    rows = list(cells.values())
    for row in rows:
        assert row["passed"] == (row["product"] == "neverd")
        row["trace"][0].update(reasoning="private", history={"raw": "private"})
    for flip in (0, 1):
        with patch.object(score.secrets, "randbits", return_value=flip):
            sheet, key = score.blind_sheet(rows)
        assert len(sheet) == 22 and "private" not in json.dumps(sheet)
        assert len({item["prompt"] for item in sheet}) == 11
        votes = []
        for item in sheet:
            assert set(item) == {"id", "prompt", "A", "B"}
            assert {item[k][0]["answer"] for k in "AB"} == {good, bad}
            for k in "AB":
                turns = item[k]
                assert len(turns) == 2 and turns[-1]["answer"] == good
                assert all(set(t) == {"prompt", "answer"} for t in turns)
                assert all(t["prompt"] in item["prompt"] for t in turns)
            votes.append(dict(id=item["id"], winner="A" if item["A"][0]["answer"] == good else "B"))
        ratings = score.blind_ratings(rows[::-1], key, votes)
        assert set(ratings.values()) == {-1}  # alphabetical pair order
        passed(f"review_flip_{flip}")
    for name in ("script", "action", "answer", "short", "stale"):
        changed = deepcopy(rows)
        row = next(r for r in changed if r["passed"])
        if name == "script":
            del row["script"]
        elif name == "action":
            row["trace"][0]["action"] = "reopen"
        elif name == "answer":
            row["trace"][-1]["answer"] = bad
        elif name == "short":
            row["trace"].pop()
        else:
            row["trace"][0]["answer"] = bad
            reject(name, lambda: score.blind_ratings(changed, key, votes))
            continue
        reject("review_" + name, lambda: score.blind_sheet(changed))


if __name__ == "__main__":
    assert __debug__
    cli = Path(sys.argv[1]).resolve()
    pin = arena.profile(cli, MODEL, defaults=True)
    timeout(cli, pin)
    accounting(pin)
    review(pin)
    only_defaults(cli, pin)
