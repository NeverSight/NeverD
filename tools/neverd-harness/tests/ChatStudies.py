#!/usr/bin/env python3
"""Three pre-compaction policies on the same growing histories; no default changes."""

import argparse
from collections import Counter
import json
import math
from pathlib import Path
import signal
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena  # noqa: E402
import ChatHoldout as holdout  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatPreview as preview  # noqa: E402
import ChatScore as score  # noqa: E402

ARMS = ("foreground", "ready", "idle")
IDLE_MS = 1000
# Synthetic, not estimates of traffic. Rotate position to distribute warm-cache effects.
TRACES = (("quick", 250, (135,)), ("reading", 2500, (155, 12)), ("pause", 10000, (175, 12, 16)))


def schedule():
    for i, (name, delay, sizes) in enumerate(TRACES):
        prompts = [
            (live.OLD + "\n" if not j else "")
            + live.STORY * size
            + ("\n" + live.UPDATE if j == len(sizes) - 1 else "")
            + "\nReply with exactly OK (no punctuation)."
            for j, size in enumerate(sizes)
        ]
        for arm in ARMS[i:] + ARMS[:i]:
            yield name, delay, prompts, arm


def sample(cli, pin, model, server, prices, name, delay, prompts, arm):
    prepare = arm == "ready" or (arm == "idle" and delay > IDLE_MS)
    arrived, release = threading.Event(), threading.Event()
    if server:
        # Exercise both outcomes without asking a loaded CI machine to win
        # a race against a timer. Only the live pilot sleeps between turns.
        pending = prepare and (name == "quick" or (name == "reading" and arm == "idle"))

        class Replies(list):
            def __getitem__(self, i):
                if pending and i == len(prompts):
                    arrived.set()
                    live.check(release.wait(5))
                return super().__getitem__(i)

        replies = ["OK"] * len(prompts) + [live.replay.SUMMARY] * (1 + int(pending)) + [live.MARK]
        server.plan = Replies(live.replay.protocol_reply("responses", text) for text in replies)
        server.requests, server.times = [], []
        print("RUN", f"policy_trace_{name}_{arm}", flush=True)

    with live.project(cli, model, "morph", pin["matched"]["output"], server) as c:
        live.check(
            (c.state["modelSettings"].get("reasoningEffort") or "server-default")
            == pin["matched"]["effort"]
        )
        posts, warm_ids, answers = [], set(), []
        for prompt in prompts:
            warm, _, _, events = live.ask(c, prompt)
            live.check(warm["status"] == "succeeded" and c.usage["canPrepare"])
            posts.extend(live.posts(events, c.model, prices, "responses"))
            warm_ids.add(warm["runId"])
            answers.append(warm["text"].strip())
        before = c.invoke("previewNextContext", False)
        live.check(not before["summary"] and before["turns"] == len(prompts))
        idle_start = time.monotonic()
        deadline = idle_start + delay / 1000
        if prepare:
            if not server and arm == "idle":
                time.sleep(IDLE_MS / 1000)
            live.check(c.manage("prepare"))
        try:
            if server:
                if prepare and pending:
                    live.check(arrived.wait(4))
                elif prepare:
                    c.wait_summary("ready")
            else:
                time.sleep(max(0, deadline - time.monotonic()))
            begin = time.monotonic()
            live.check(c.invoke("compactSession", False))
            c.idle()
        finally:
            release.set()
        wait = round((time.monotonic() - begin) * 1000)
        phases = c.usage.get("manualUsage", {})
        after = c.invoke("previewNextContext", False)
        manual = [e for e in c.events() if e.get("runId") not in warm_ids]
        posts.extend(live.posts(manual, c.model, prices, "responses"))
        offset = round((time.monotonic() - begin) * 1000)
        row, _, first, events = live.ask(c, live.QUESTION)
        elapsed = round((time.monotonic() - begin) * 1000)
        posts.extend(live.posts(events, c.model, prices, "responses"))
        totals = c.usage.get("previewTotals", {})
        if totals.get("count"):
            live.check(totals["count"] == 1 and prepare)
            posts.append(preview.preview_post(totals, prices))
        reused = bool(phases.get("prepared"))
        requests = c.usage["sessionTotals"]["requests"]
        if server:
            live.check(requests == len(server.requests) == len(server.plan) == len(posts))
            live.check(reused == (prepare and not pending))
        cut = after["through"]
        exact = row["status"] == "succeeded" and row["text"].strip() == live.MARK
        passed = (
            exact
            and all(a == "OK" for a in answers)
            and after["summary"]
            and cut > 0
            and all(
                p["cap"] == pin["matched"]["output"] and p.get("output", 0) <= p["cap"]
                for p in posts
                if p["fingerprint"] != "background"
            )
        )
        trial = dict(
            source="mock" if server else "live",
            suite="preview-growth-v1",
            track="matched",
            version=pin["version"],
            **pin["matched"],
            product=arm,
            case=name,
            repeat=1,
            language="en",
            length="long",
            fault="none",
            cache="observed",
            currency="USD" if prices else "unpriced",
            delayMs=delay,
            observedIdleMs=None if server else round((begin - idle_start) * 1000),
            turns=len(prompts),
            cut=cut,
            taskDigest=score.task_digest(live.QUESTION, [prompts, delay, IDLE_MS], live.MARK, None),
            historyDigest=score.task_digest(
                live.QUESTION, [prompts, answers, cut], live.MARK, None
            ),
            status=row["status"],
            passed=passed,
            manual=False,
            correctionKept=exact,
            draftConsistent=None,
            requests=requests,
            posts=posts,
            prepared=prepare,
            reused=reused,
            previewUsed=totals.get("used", 0),
            cancelled=totals.get("cancelled", 0),
            pending=totals.get("pending", 0),
            unknown=totals.get("unknown", 0),
            elapsedMs=elapsed,
            firstTextMs=None if first is None else offset + first,
            summaryWaitMs=wait,
        )
        score.validate(trial)
        return trial


def report(rows):
    expected = Counter((case, arm) for case, _, _, arm in schedule())
    actual = Counter((r["case"], r["product"]) for r in rows)
    profiles = {
        (r["source"], r["version"], r["currency"], *(r[k] for k in arena.SETTINGS)) for r in rows
    }
    revisions = score.reported_models(p for r in rows for p in r["posts"])
    paired = (
        actual == expected
        and len(profiles) == 1
        and len(revisions) <= 1
        and not any(p.get("reportedModelChanged") for r in rows for p in r["posts"])
        and all(
            len({(r["taskDigest"], r["historyDigest"]) for r in rows if r["case"] == case}) == 1
            for case, _, _ in TRACES
        )
    )
    arms = {}
    for arm in ARMS:
        group = [r for r in rows if r["product"] == arm]
        metrics = score.measure(group)
        posts = [p for r in group for p in r["posts"]]
        known = sum(p["input"] + p["output"] for p in posts if p.get("receipt"))
        passed = metrics["qualified"]["passed"]
        # One preview receipt can aggregate more than one request. Never count
        # that as one cheap POST, or infer zero cost when cancellation raced.
        accounted = all(
            r["requests"] == len(r["posts"])
            and r["previewUsed"] == int(r["reused"])
            and not r["pending"]
            and not r["unknown"]
            for r in group
        )
        measured = accounted and not metrics["missingUsage"]
        if not measured:
            metrics["costPerQualified"] = metrics["totalCost"] = None
        arms[arm] = dict(
            metrics,
            requested=sum(r["prepared"] for r in group),
            reused=sum(r["reused"] for r in group),
            cancelled=sum(r["cancelled"] for r in group),
            unknownPreviews=sum(r["unknown"] for r in group),
            requests=sum(r["requests"] for r in group),
            usageComplete=bool(group) and measured,
            knownTokens=known,
            tokensPerQualified=known / passed if passed and measured else None,
        )
    return dict(
        paired=paired,
        arms=arms,
        defaultEnabled=False,
        qualified=paired and all(r["passed"] and r["firstTextMs"] is not None for r in rows),
        reportedModelHashes=revisions,
    )


def check_holdout(cli, model, server):
    # Only NeverD runs here. Other slots test the scoring rules, not products.
    pin = arena.profile(cli, model)
    pins = {p: dict(pin, version="fixture", defaults=pin["matched"]) for p in arena.PRODUCTS}
    pins["neverd"] = pin
    plan = arena.freeze(pins, "mock", holdout.SUITE)
    reverse = arena.freeze(dict(reversed(list(pins.items()))), "mock", holdout.SUITE)
    assert list(arena.roster(plan)) == list(arena.roster(reverse))
    assert len({t["taskDigest"] for t in plan["tasks"]}) == 14
    live_plan = arena.freeze(pins, "live", holdout.SUITE)
    assert all(r["fault"] == "none" for r in arena.roster(live_plan))
    actual = list(arena.record(plan, cli, model, server))
    assert len(actual) == 28
    index = {(r["case"], r["repeat"]): r for r in actual}
    for language in ("en", "zh"):
        for repeat in arena.REPEATS:
            trace = index[f"ledger-{language}", repeat]["trace"]
            assert [step["history"]["messages"] for step in trace] == [1, 3, 5]
            assert all(step["history"]["matches"] for step in trace)
            assert len({step["history"]["digest"] for step in trace}) == 3
    samples = [dict(index[r["case"], r["repeat"]], **r) for r in arena.roster(plan)]
    results, _ = arena.evaluate(plan, samples)
    assert all(
        r["metrics"]["qualified"]["passed"] == 28 for r in results["coverage"] if "metrics" in r
    )
    pairs = results["comparison"]["overall"][0]["pairs"]
    assert len(pairs) == 10 and all(p["taskDelta"]["tasks"] == 14 for p in pairs)
    victim = next(r for r in samples if r["case"] == "ledger-en" and r["track"] == "matched")
    broken = dict(victim, trace=[dict(t) for t in victim["trace"]])
    broken["trace"][1]["answer"] = "wrong"
    assert not arena.qualify(plan, [broken])[1][arena.identifier(victim)]["passed"]
    # A delivered, plausible number still fails despite intact history.
    broken = dict(victim, trace=[dict(t) for t in victim["trace"]], publicAnswer="19")
    broken["trace"][-1]["answer"] = broken["publicAnswer"]
    assert not arena.qualify(plan, [broken])[1][arena.identifier(victim)]["passed"]
    assert not arena.evaluate(plan, [r for r in samples if r is not victim])[1]
    print("Holdout: 14 distinct tasks, 28 NeverD trials, ten mock pairs.")


def run(args, model, server=None, output=None):
    cli = args.cli.resolve()
    pin = arena.profile(cli, model)
    rows = []
    if server:
        check_holdout(cli, model, server)
    for trace in schedule():
        if not server:
            signal.alarm(180)
        row = sample(cli, pin, model, server, args.usd_per_million, *trace)
        if not server:
            signal.alarm(0)
            print(json.dumps(row), file=output, flush=True)
            print(row["case"], row["product"], row["status"], flush=True)
        rows.append(row)
    result = report(rows)
    if server:
        assert not report(rows[:-1])["paired"]
        assert not report(rows + [rows[0]])["paired"]
        assert [result["arms"][k]["reused"] for k in ARMS] == [0, 2, 1]
        assert result["arms"]["foreground"]["tokensPerQualified"] is not None
        assert result["arms"]["ready"]["tokensPerQualified"] is None
    print(json.dumps(result))
    return 0 if result["qualified"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--self-test", action="store_true")
    modes.add_argument("--live", choices=["morph"])
    parser.add_argument("cli", type=Path)
    parser.add_argument("--samples", type=Path)
    parser.add_argument("--usd-per-million", type=float, nargs=3)
    args = parser.parse_args()
    if not __debug__:
        parser.error("enable assertions")
    if args.usd_per_million and not all(math.isfinite(v) and v >= 0 for v in args.usd_per_million):
        parser.error("invalid prices")
    if args.self_test:
        model = dict(
            url="https://api.morphllm.com", model=live.replay.MORPH_FLASH, protocol="responses"
        )
        with live.replay.ThreadingHTTPServer(("127.0.0.1", 0), live.replay.Handler) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                return run(args, model, server)
            finally:
                server.shutdown()
    if not args.samples or not hasattr(signal, "alarm"):
        parser.error("live runs require --samples and a POSIX deadline")

    def expired(*_):
        raise TimeoutError()

    signal.signal(signal.SIGALRM, expired)
    try:
        model = json.loads((Path.home() / ".nd_harness/config.json").read_bytes())["model"]
        live.route(model, "morph")
        with args.samples.open("x", encoding="utf-8") as output:
            return run(args, model, output=output)
    except Exception as exc:
        print("Live study stopped:", type(exc).__name__, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
