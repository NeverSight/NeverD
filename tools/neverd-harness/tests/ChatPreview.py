#!/usr/bin/env python3
"""Alternating, explicitly prepared DeepSeek summaries. Loopback or opt-in Morph."""

import argparse
from contextlib import nullcontext
import hashlib
import json
import math
from pathlib import Path
import signal
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatLive as live  # noqa: E402
import ChatScore as score  # noqa: E402

# Hold the idle interval fixed within each pair. Model/host latency may put
# the same interval before or after the preview completes. Never pick the
# successful pairs after the fact.
DELAYS = (100, 100, 1000, 1000, 3000, 3000)
PROMPT = live.OLD + "\n" + live.STORY * 165 + "\n" + live.UPDATE + "\nReply with only OK."


def preview_post(totals, prices):
    # The candidate has its own ledger, not an ordinary answer audit event.
    # A cancelled request can still have cost money; never invent a receipt.
    used = totals["used"] == 1
    kind = (
        "prepared-summary" if used else "failed-summary" if totals["failed"] else "unused-summary"
    )
    post = dict(
        kind=kind,
        fingerprint="background",
        cost=None,
        receipt=False,
        failed=bool(totals["failed"] or totals["cancelled"]),
    )
    if not totals["unknown"] and not totals["pending"]:
        post.update(receipt=True, input=totals["input"], output=totals["output"])
        if "cached" in totals:
            post["cached"] = hit = totals["cached"]
            if prices:
                post["cost"] = (
                    hit * prices[0] + (post["input"] - hit) * prices[1] + post["output"] * prices[2]
                ) / 1_000_000
    return post


def sample(cli, version, model, server, prices, repeat, delay, join):
    # Both arms confirm the same explicit cut, then ask the same question.
    # Automatic admission, mismatches and expiration are in ChatReplay.
    arm = "bounded" if join else "control"
    delivered = threading.Event()
    started = threading.Event()
    if server:

        class Plan(list):
            def __getitem__(self, i):
                if i == 1:
                    started.set()
                    delivered.wait(5)
                return super().__getitem__(i)

        answer = live.replay.protocol_reply
        replies = ["OK", live.replay.SUMMARY]
        if not join:
            replies.append(live.replay.SUMMARY)
        replies.append(live.MARK)
        server.plan = Plan([answer("responses", t) for t in replies])
        server.requests, server.times = [], []
        print(f"RUN preview_pair_{repeat}_{arm}", flush=True)

    with live.project(cli, model, "morph", 1024, server, join=join) as c:
        warm, _, _, warm_events = live.ask(c, PROMPT)
        live.check(warm["status"] == "succeeded" and c.usage["canPrepare"])
        before = c.invoke("previewNextContext", False)
        live.check(not before["summary"] and before["turns"] == 1)
        live.check(c.manage("prepare"))
        if server:
            live.check(started.wait(4))
        else:
            time.sleep(delay / 1000)
        begin = time.monotonic()
        try:
            live.check(c.invoke("compactSession", False))
            if server and join:
                while c.state["running"] and not c.usage.get("joiningPreview"):
                    c.read()
                live.check(c.usage.get("joiningPreview"))
                delivered.set()
            c.idle()
        finally:
            delivered.set()
        wait = round((time.monotonic() - begin) * 1000)
        phases = c.usage.get("manualUsage", {})
        after = c.invoke("previewNextContext", False)
        manual = [e for e in c.events() if e.get("runId") != warm["runId"]]
        answer_start = round((time.monotonic() - begin) * 1000)
        row, _, first, events = live.ask(c, live.QUESTION)
        elapsed = round((time.monotonic() - begin) * 1000)
        totals = c.usage["previewTotals"]
        live.check(totals["count"] == 1)
        background = preview_post(totals, prices)
        attempts = [background]
        for stage, log in (("warmup", warm_events), ("compact", manual), ("answer", events)):
            attempts.extend(
                dict(p, stage=stage) for p in live.posts(log, c.model, prices, "responses")
            )
        # One small, single-segment preview per session. The public
        # ledger aggregates worker retries, so do not mistake a multi-POST
        # preview for a single measured request.
        requests = c.usage["sessionTotals"]["requests"]
        if server:
            live.check(requests == len(attempts) == len(server.requests) == len(server.plan))
            live.check(bool(phases.get("prepared")) == join)
        valid = row["status"] == "succeeded" and row["text"].strip() == live.MARK
        revisions = score.reported_models(attempts)
        # The task identity includes the public warmup reply and observed cut,
        # never a receipt, private reasoning or a per-session UUID.
        cut = after["through"]
        passed = valid and after["summary"] and cut == 2 and not totals["pending"]
        return dict(
            source="mock" if server else "live",
            suite="preview-v1",
            track="matched",
            model=c.model,
            currency="USD" if prices else "unpriced",
            cache="observed",
            language="en",
            length="long",
            fault="none",
            product=arm,
            version=version,
            route=c.endpoint,
            context=live.WINDOW,
            output=1024,
            timeoutSeconds=live.TIMEOUT,
            effort=score.effort_policy(c.state["modelSettings"]),
            case=f"confirm-{delay}",
            repeat=repeat,
            delayMs=delay,
            cut=cut,
            taskDigest=score.task_digest(
                live.QUESTION, [PROMPT, warm["text"], cut], live.MARK, None
            ),
            status=row["status"],
            passed=bool(passed),
            manual=False,
            correctionKept=valid,
            draftConsistent=None,
            elapsedMs=elapsed,
            firstTextMs=None if first is None else answer_start + first,
            requests=requests,
            summaryWaitMs=wait,
            previewJoinMs=phases.get("previewJoinMs"),
            reused=bool(phases.get("prepared")),
            revisions=revisions,
            posts=attempts,
        )


def report(rows):
    # A single unmatched run invalidates a promotion, not the denominator.
    result = score.scoreboard(rows)
    overall = result["overall"]
    paired = len(overall) == 1 and overall[0]["comparable"] and len(rows) == 2 * len(DELAYS)
    metrics = {
        k: score.measure([r for r in rows if r["product"] == k]) for k in ("control", "bounded")
    }
    x, y = metrics["control"], metrics["bounded"]
    accounted = all(r["requests"] == len(r["posts"]) for r in rows)
    complete = (
        paired and accounted and all(r["passed"] and r["firstTextMs"] is not None for r in rows)
    )
    cheaper = all(t["costPerQualified"] is not None for t in (x, y)) and float(
        y["costPerQualified"]
    ) < float(x["costPerQualified"])
    lower = all(
        y[k]["ms"] is not None and x[k]["ms"] is not None and y[k]["ms"] < x[k]["ms"]
        for k in ("firstTextP95", "elapsedP95")
    )
    # This pilot uses one public task. No result here enables a default.
    return dict(
        paired=paired,
        complete=complete,
        arms=metrics,
        accounted=accounted,
        lowerCost=cheaper
        if complete and all(t["costPerQualified"] is not None for t in (x, y))
        else None,
        lowerLatency=lower if complete else None,
        defaultEnabled=False,
        joined=sum(r["previewJoinMs"] is not None for r in rows),
        reused={k: sum(r["reused"] for r in rows if r["product"] == k) for k in metrics},
    )


def run(args, model, server=None):
    with args.samples.open("x", encoding="utf-8") if args.samples else nullcontext() as output:
        return experiment(args, model, server, output)


def experiment(args, model, server, output):
    cli = args.cli.resolve()
    version = hashlib.sha256(cli.read_bytes()).hexdigest()
    rows = []
    for i, delay in enumerate(DELAYS, 1):
        for join in (False, True) if i % 2 else (True, False):
            with live.attempt(None if server else output, f"preview_{i}_{join}", 180) as save:
                row = sample(cli, version, model, server, args.usd_per_million, i, delay, join)
                score.validate(row)
                if save:
                    save(row)
            rows.append(row)
            if output and server:
                print(json.dumps(row), file=output, flush=True)
    result = report(rows)
    print(json.dumps(result))
    if server:
        live.check(result["paired"] and result["reused"] == {"control": 0, "bounded": 6})
    return 0 if result["complete"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument("--self-test", action="store_true")
    modes.add_argument("--live", choices=["morph"])
    parser.add_argument("--samples", type=Path)
    parser.add_argument("--usd-per-million", nargs=3, type=float)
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
        parser.error("live pilot requires --samples and a POSIX deadline")

    def expired(*_):
        raise TimeoutError()

    signal.signal(signal.SIGALRM, expired)
    try:
        model = json.loads((Path.home() / ".nd_harness/config.json").read_bytes())["model"]
        live.route(model, args.live)
        return run(args, model)
    except Exception as exc:
        print("Live pilot stopped:", type(exc).__name__, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
