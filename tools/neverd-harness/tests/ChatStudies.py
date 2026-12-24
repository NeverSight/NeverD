#!/usr/bin/env python3
"""Three pre-compaction policies on the same growing histories; no default changes."""

import argparse
from collections import Counter
from copy import deepcopy
import json
import math
from pathlib import Path
import signal
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena  # noqa: E402
import ChatCompaction as quality  # noqa: E402
import ChatHoldout as holdout  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatPreview as preview  # noqa: E402
import ChatScore as score  # noqa: E402

ARMS = ("foreground", "ready", "idle")
AUTOMATIC_POLICIES = ("foreground", "prepare")
JOIN_POLICIES = (*AUTOMATIC_POLICIES, "bounded")
POLICY_GRID = tuple(
    f"{route}/{policy}" for route in ("local", "auto") for policy in AUTOMATIC_POLICIES
)
IDLE_MS = 1000
# Synthetic, not estimates of traffic. Rotate position to distribute warm-cache effects.
TRACES = (("quick", 250, (135,)), ("reading", 2500, (155, 12)), ("pause", 10000, (175, 12, 16)))


def schedule(arms=ARMS):
    for i, (name, delay, sizes) in enumerate(TRACES):
        prompts = [
            (live.OLD + "\n" if not j else "")
            + live.STORY * size
            + ("\n" + live.UPDATE if j == len(sizes) - 1 else "")
            + "\nReply with exactly OK (no punctuation)."
            for j, size in enumerate(sizes)
        ]
        for arm in arms[i:] + arms[:i]:
            yield name, delay, prompts, arm


def sample(cli, pin, model, server, prices, name, delay, prompts, arm, *, service="morph", paced=False):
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
        server.plan = Replies(live.replay.protocol_reply(model["protocol"], text) for text in replies)
        server.requests, server.times = [], []
        print("RUN", f"policy_trace_{name}_{arm}", flush=True)

    adaptive = arm == "adaptive"
    with live.project(
        cli, model, service, pin["matched"]["output"], server, adaptive=adaptive
    ) as c:
        live.check(
            score.effort_policy(c.state["modelSettings"])
            == pin["matched"]["effort"]
        )
        posts, warm_ids, answers = [], set(), []
        for prompt in prompts:
            if answers and paced and not server:
                # Keep the prior reading interval identical across all arms.
                time.sleep(delay / 1000)
            warm, _, _, events = live.ask(c, prompt)
            live.check(warm["status"] == "succeeded" and c.usage["canPrepare"])
            posts.extend(live.posts(events, c.model, prices, c.protocol))
            warm_ids.add(warm["runId"])
            answers.append(warm["text"].strip())
        before = c.invoke("previewNextContext", False)
        forecast = c.context().get("previewForecast") if adaptive else None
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
        posts.extend(live.posts(manual, c.model, prices, c.protocol))
        offset = round((time.monotonic() - begin) * 1000)
        row, _, first, events = live.ask(c, live.QUESTION)
        elapsed = round((time.monotonic() - begin) * 1000)
        posts.extend(live.posts(events, c.model, prices, c.protocol))
        totals = c.usage.get("previewTotals", {})
        if totals.get("count"):
            live.check(adaptive or (totals["count"] == 1 and prepare))
            # The preview ledger aggregates a growing history. Never price
            # multiple candidates as one cache read or as one successful hit.
            if totals["count"] == 1:
                posts.append(preview.preview_post(totals, None if c.protocol == "messages" else prices))
            prepare = True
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
            forecast=forecast,
            previewCount=totals.get("count", 0),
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


def report(rows, arms=ARMS):
    return policy_report(rows, arms, [(case, arm) for case, _, _, arm in schedule(arms)])


def automatic_evidence(row):
    # Warmup exchanges precede automatic compaction. They are not attempts
    # at answering the final question, even when a preview was reused.
    warmups = 2 if row["case"] == "mismatch" else 1
    requests = sum(p.get("kind") == "answer" for p in row["posts"]) - warmups
    return quality.evidence(
        row.get("compactionQuality"),
        origin="prepared" if row["reused"] else "foreground",
        requests=requests,
        updated=row["case"] == "correction",
    )


def policy_report(rows, policies, trials):
    # Do not mutate archived results or let a stored pass flag promote an
    # unverified row into the qualified count or its cost denominator.
    evidence = {}
    if tuple(policies) in (AUTOMATIC_POLICIES, JOIN_POLICIES, POLICY_GRID):
        links = [automatic_evidence(r) for r in rows]
        certified = [
            link == "verified"
            and r["compactionQuality"]["answerCorrect"]
            and r.get("suite") == "automatic-v1"
            and r.get("automatic") is True
            and r.get("correctionKept") is True
            and r["status"] == "succeeded"
            and r["manual"] is False
            and r["prepared"] is (r["product"].split("/")[-1] in ("prepare", "bounded"))
            and (not r["reused"] or r["prepared"])
            for r, link in zip(rows, links)
        ]
        evidence = dict(
            compactionEvidence=dict(Counter(links)),
            compactionVerified=bool(rows) and all(certified),
        )
        rows = [dict(r, passed=r["passed"] is True and ok) for r, ok in zip(rows, certified)]
    expected = Counter(trials)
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
            for case in {name for name, _ in expected}
        )
    )
    grid = tuple(policies) == POLICY_GRID
    if grid:
        # An identical set of questions in a different ordering is not the
        # frozen interleave. In particular, never fill gaps from a later run.
        paired &= [(r["case"], r["product"]) for r in rows] == list(trials)
    arms = {}
    for arm in policies:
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
        if arm == "adaptive":
            prepared = sum(r["previewCount"] for r in group)
            used = sum(r["previewUsed"] for r in group)
            metrics["previewHit"] = score.rate([True]*used + [False]*(prepared-used))
        if not measured:
            metrics["costPerQualified"] = metrics["totalCost"] = None
            metrics["pricedPostCoverage"] = None
            metrics["discardedSummaryCost"] = None
        cache_bands = {}
        for band in ("cold", "hit", "unknown"):
            bucket = [r for r in group if arena.cache_band(r) == band]
            attempts = [p for r in bucket for p in r["posts"]]
            counted = sum(
                p["input"] + p["output"] for p in attempts if p.get("receipt")
            )
            correct = sum(r["passed"] and not r["manual"] for r in bucket)
            complete = all(
                not r["unknown"] and not r["pending"] and r["requests"] == len(r["posts"])
                for r in bucket
            ) and all(p.get("receipt") for p in attempts)
            cache_bands[band] = dict(
                kinds=dict(Counter(p["kind"] for p in attempts)),
                failed=sum(bool(p.get("failed")) for p in attempts),
                knownTokens=counted,
                tokensPerQualified=counted / correct if correct and complete else None,
                trials=len(bucket),
                qualified=sum(r["passed"] for r in bucket),
                requests=sum(r["requests"] for r in bucket),
                cancelled=sum(r["cancelled"] for r in bucket),
                unused=sum(r["prepared"] and not r["reused"] for r in bucket),
                firstText=score.p95([r["firstTextMs"] for r in bucket]),
            )
        arms[arm] = dict(
            metrics,
            judgePosts=sum(p.get("kind") == "judge" for p in posts),
            retries=sum(r.get("retries", 0) for r in group),
            requested=sum(r["prepared"] for r in group),
            reused=sum(r["reused"] for r in group),
            cancelled=sum(r["cancelled"] for r in group),
            unused=sum(r["prepared"] and not r["reused"] for r in group),
            pending=sum(r["pending"] for r in group),
            cacheBands=cache_bands,
            unknownPreviews=sum(r["unknown"] for r in group),
            requests=sum(r["requests"] for r in group),
            usageComplete=bool(group) and measured,
            knownTokens=known,
            tokensPerQualified=known / passed if passed and measured else None,
        )
    if grid:
        evidence["routingObserved"] = all(
            (m["judgePosts"] > 0) == (arm.split("/")[0] == "auto")
            for arm, m in arms.items()
        )
        paired &= evidence["routingObserved"]
    return dict(
        paired=paired,
        **evidence,
        arms=arms,
        defaultEnabled=False,
        qualified=paired and all(r["passed"] and r["firstTextMs"] is not None for r in rows),
        reportedModelHashes=revisions,
    )


def check_summary_segments():
    # A 128-token reasoning-only cutoff can be retried with the same
    # source or two smaller ranges. Compare overlaps, not just lengths.
    for language, prompt in (
        ("zh", "先记录蓝色🌿，再改为黄色。"),
        ("en", "Replace blue🌿 with yellow."),
    ):
        source = json.dumps(dict(role="user", content=prompt), ensure_ascii=False) + "\n"
        summary = live.replay.SUMMARY
        state = dict(groups=[], checkpoint=summary)
        expected = [("user", prompt)]

        def size(text):
            return len(text.encode("utf-16-le")) // 2

        for fault in ("whole", "repeat", "split", "conflict", "gap", "stale"):
            print(f"RUN summary_segments_{language}_{fault}", flush=True)
            log = [
                dict(
                    kind="context_compaction_started",
                    sourceCharacters=size(source),
                    retainedTurns=0,
                    preservedRequests=0,
                )
            ]

            def segment(start, text, limited):
                request = "Next ordered transcript segment (may continue a JSONL record):\n" + text
                log.append(
                    dict(
                        kind="context_summary_request",
                        offset=start,
                        end=start + size(text),
                        request=dict(input=[dict(role="user", content=request)]),
                    )
                )
                log.append(
                    dict(
                        kind="context_summary_response",
                        outputLimited=limited,
                        output=[]
                        if limited
                        else [live.replay.response_item("{}" if fault == "stale" else summary)],
                    )
                )

            if fault != "whole":
                segment(0, source, True)
            if fault in ("repeat", "whole"):
                segment(0, source, False)
            else:
                split = source.index("🌿") + 1
                segment(0, source[:split], False)
                right = source[split:]
                if fault == "conflict":
                    right = "X" + right[1:]
                segment(size(source[:split]) + int(fault == "gap"), right, False)
            _, checks = holdout.summary_checks(log, expected, state, {})
            assert len(checks) == len(log) // 2
            assert all(c["sourceValid"] and c["actual"] == c["expected"] for c in checks) == (
                fault in ("whole", "repeat", "split")
            )
            assert sum(c["retry"] for c in checks) == int(fault != "whole")


def check_history(plan, index):
    # Re-score the same delivered answers with damaged or absent receipts.
    # A missing observation is not a lost message, and neither changes
    # whether the model returned the right answer.
    for language in ("en", "zh"):
        for case, fault in (
            ("twice", "summary"),
            ("twice", "replacement"),
            ("twice", "timeline"),
            ("reopen", "missing"),
            ("cancel", "stale"),
            ("seam", "suffix"),
            ("ledger", "wrong"),
            ("ledger", "undelivered"),
        ):
            print(f"RUN dialogue_history_{language}_{fault}", flush=True)
            sample = deepcopy(index[f"{case}-{language}", 1])
            last = sample["trace"][-1]
            checks = last["historyChecks"]
            if fault == "summary":
                assert [c["kind"] for c in checks] == ["summary", "answer"]
                checks[0]["actual"] = "0" * 64
            elif fault == "replacement":
                assert checks[0]["excerpts"] == 2
                checks[0]["sourceValid"] = False
            elif fault == "missing":
                del last["historyChecks"]
            elif fault == "suffix":
                assert checks[-1]["kind"] == "continuation"
                checks[-1]["sourceValid"] = False
            elif fault in ("stale", "timeline"):
                checks[-1]["actual"] = "0" * 64
            else:
                last["answer"] = sample["publicAnswer"] = "19" if fault == "wrong" else ""
            row = arena.qualify(plan, [sample])[1][arena.identifier(sample)]
            metrics = holdout.dialogue_metrics([row])
            assert metrics["delivered"]["passed"] == int(fault != "undelivered")
            assert metrics["unknownHistory"] == int(fault == "missing")
            assert metrics["history"]["passed"] == int(fault in ("wrong", "undelivered"))
            assert metrics["correct"]["passed"] == int(fault not in ("wrong", "undelivered"))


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
    metrics = results["coverage"][0]["dialogue"]
    assert all(metrics[k]["passed"] == 28 for k in ("delivered", "history", "correct")), metrics
    assert all(row["passed"] == row["n"] > 0 for row in metrics["byPhase"].values())
    check_history(plan, index)
    check_summary_segments()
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
    service = args.live or "morph"
    pin = arena.profile(cli, model, service=service)
    rows = []
    if server:
        check_holdout(cli, model, server)
    arms = (*ARMS, "adaptive") if args.include_adaptive else ARMS
    for trace in schedule(arms):
        with live.attempt(output, f"{trace[0]}_{trace[-1]}", 180) as save:
            row = sample(
                cli, pin, model, server, args.usd_per_million, *trace,
                service=service, paced=args.include_adaptive,
            )
            if save:
                save(row)
        if not server:
            print(row["case"], row["product"], row["status"], flush=True)
        rows.append(row)
    result = report(rows, arms)
    if server:
        assert not report(rows[:-1], arms)["paired"]
        assert not report(rows + [rows[0]], arms)["paired"]
        assert [result["arms"][k]["reused"] for k in ARMS] == [0, 2, 1]
        assert result["arms"]["foreground"]["tokensPerQualified"] is not None
        assert result["arms"]["ready"]["tokensPerQualified"] is None
    print(json.dumps(result))
    return 0 if result["qualified"] else 1


def main(runner=run, description=__doc__, *, join_study=False, shards=(), native=False):
    parser = argparse.ArgumentParser(description=description)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--self-test", action="store_true")
    # Custom studies must opt in after auditing all wire projections.
    services = ("morph", "deepseek") if native or runner is run else ("morph",)
    modes.add_argument("--live", choices=services)
    parser.add_argument("cli", type=Path)
    parser.add_argument("--samples", type=Path)
    if shards:
        parser.add_argument("--shard", choices=shards, help="one offline replay partition")
    if runner is run:
        parser.add_argument("--include-adaptive", action="store_true")
    if join_study:
        comparison = parser.add_mutually_exclusive_group()
        comparison.add_argument("--include-bounded", action="store_true")
        comparison.add_argument("--policy-grid", action="store_true")
    parser.add_argument("--usd-per-million", type=float, nargs=3)
    args = parser.parse_args()
    if not __debug__:
        parser.error("enable assertions")
    if args.usd_per_million and not all(math.isfinite(v) and v >= 0 for v in args.usd_per_million):
        parser.error("invalid prices")
    if shards and args.shard and not args.self_test:
        parser.error("--shard only applies to --self-test")
    if args.self_test:
        model = dict(
            url="https://api.morphllm.com", model=live.replay.MORPH_FLASH, protocol="responses"
        )
        with live.replay.ThreadingHTTPServer(("127.0.0.1", 0), live.replay.Handler) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                return runner(args, model, server)
            finally:
                server.shutdown()
    if not args.samples or not hasattr(signal, "alarm"):
        parser.error("live runs require --samples and a POSIX deadline")

    def expired(*_):
        raise TimeoutError()

    signal.signal(signal.SIGALRM, expired)
    try:
        model = json.loads((Path.home() / ".nd_harness/config.json").read_bytes())["model"]
        live.route(model, args.live)
        with args.samples.open("x", encoding="utf-8") as output:
            return runner(args, model, output=output)
    except Exception as exc:
        print("Live study stopped:", type(exc).__name__, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
