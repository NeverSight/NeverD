#!/usr/bin/env python3
"""Measure a normal send crossing the context threshold, not an explicit cut."""

import json
from pathlib import Path
import signal
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena  # noqa: E402
import ChatCompaction as quality  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatPreview as preview  # noqa: E402
import ChatScore as score  # noqa: E402
import ChatStudies as studies  # noqa: E402

# Same measured history and output reserve in all arms. No artificial token
# receipts, edited state files, or manual compaction in live runs.
WARM = (
    live.OLD
    + "\nBackground measurements, for reference only:\n"
    + "1,6,2,7,3,8,4,9,5,0;" * 380
    + "\n"
    + live.STORY * 100
    + "\n"
    + live.UPDATE
    + "\nReply with exactly OK (no punctuation)."
)
CASES = {"arrival": 3000, "correction": 250, "cancel": 250, "idle": 30000}
FIXTURES = {"route": 0, "model": 0, "reserved": 0, "mismatch": 0}
REUSABLE = ("arrival", "idle", "reserved")
REVISION = "LOTUS-826"


def fixture(server, name, prepare, expected, started, release, warmups):
    # Hold the worker in flight for the correction and cancellation. This
    # controls ordering without relying on the speed of a CI host.
    class Replies(list):
        def __getitem__(self, index):
            # The optional routing POST has its own cap and ledger. Don't
            # advance the response/summary script when it appears.
            if server.requests[index].get("max_output_tokens", 0) == 128:
                self.insert(index, live.replay.protocol_reply("responses", "medium"))
                return super().__getitem__(index)
            if prepare and super().__getitem__(index) is self.preview and name in ("correction", "cancel"):
                started.set()
                release.wait(10)
            return super().__getitem__(index)

    summary = live.replay.SUMMARY.replace("BLUE-KITE", live.MARK)
    replies = ["OK"] * warmups
    if prepare:
        replies.append(summary)
    if not prepare or name not in REUSABLE:
        replies.append(summary)
        if name in FIXTURES:
            replies.append(summary)  # Large final input forces a second segment.
    replies.append(expected)
    server.plan = Replies(
        live.replay.protocol_reply("responses", text, tokens=8500 if i < warmups else 112)
        for i, text in enumerate(replies)
    )
    server.plan.preview = list.__getitem__(server.plan, warmups) if prepare else None
    server.requests, server.times = [], []


def trial(cli, pin, model, server, prices, name, delay, policy):
    live.check(policy in (*studies.JOIN_POLICIES, *studies.POLICY_GRID))
    routing, _, summary_policy = policy.rpartition("/")
    prepare = summary_policy != "foreground"
    started, release = threading.Event(), threading.Event()
    wanted = REVISION if name == "correction" else live.MARK
    prompt = live.STORY * (145 if name in FIXTURES else 48)
    if name == "correction":
        prompt += f"\nFinal correction: the current park name is {REVISION}.\n"
    prompt += "\n" + live.QUESTION
    warmups = [WARM]
    # The reserved user share keeps the same excerpt for a single large
    # turn. A short second exchange fits in the preview, but not alongside
    # the large incoming question. This changes the actual retained cut.
    if name == "mismatch":
        warmups.append("Keep the current park name. Reply with exactly OK.")
    if server:
        print("RUN", f"automatic_{name}_{policy}", flush=True)
        fixture(server, name, prepare, wanted, started, release, len(warmups))

    budget = pin["matched"]
    with live.project(
        cli, model, "morph", budget["output"], server, join=policy == "bounded",
        effort_judge=(routing == "auto") if routing else None,
    ) as c:
        live.check(score.effort_policy(c.state["modelSettings"]) == budget["effort"])
        posts, history = [], []
        retries = 0
        for question in warmups:
            warm, _, _, events = live.ask(c, question)
            live.check(warm["status"] == "succeeded")
            history.extend([question, warm["text"]])
            posts.extend(live.judge_posts(events, prices))
            posts.extend(live.posts(events, c.model, prices, "responses"))
            retries += sum(e["kind"] == "model_retry" for e in events)
        live.check(c.usage["canPrepare"] and not c.usage.get("compactions"))
        live.check(sum(p["kind"] == "answer" for p in posts) == len(warmups))
        idle = time.monotonic()
        try:
            if prepare:
                live.check(c.manage("prepare"))
                if server:
                    if name in ("correction", "cancel"):
                        live.check(started.wait(5))
                    else:
                        c.wait_summary("ready")
            if not server:
                time.sleep(max(0, idle + delay / 1000 - time.monotonic()))
            # While the client was idle, status updates could queue on stdio.
            # Drain through a read-only reply on both arms, without waiting
            # for preparation to finish or treating a ready preview as used.
            c.invoke("previewNextContext", False)
            state = c.usage.get("backgroundSummary")
            if prepare and name == "cancel":
                live.check(c.manage("cancel"))
            if name in ("route", "model"):
                # Never give an alternative route the configured credential.
                live.check(server is not None)
                settings = dict(c.state["modelSettings"])
                if name == "route":
                    settings["url"] = (
                        f"http://127.0.0.1:{server.server_port}/alternate/v1/responses"
                    )
                else:
                    settings["model"] = "deepseek-flash"
                live.check(c.invoke("updateModelSettings", settings, "", False, ""))
                live.check(c.state["modelSettings"]["url"] == settings["url"])
            observed = round((time.monotonic() - idle) * 1000)
            row, elapsed, first, log = live.ask(c, prompt)
        finally:
            release.set()

        posts.extend(live.judge_posts(log, prices))
        posts.extend(live.posts(log, c.state["modelSettings"]["model"], prices, "responses"))
        retries += sum(e["kind"] == "model_retry" for e in log)
        phases = row.get("turnUsage", {}).get("phases", {})
        reused = bool(phases.get("prepared"))
        totals = c.usage.get("previewTotals", {})
        if totals.get("count"):
            live.check(prepare and totals["count"] == 1)
            posts.append(preview.preview_post(totals, prices))
        session = c.usage["sessionTotals"]
        view = c.invoke("previewNextContext", False)
        triggers = [e.get("trigger") for e in log if e["kind"] == "context_compaction_started"]
        # A hit commits directly without a second foreground summary request.
        automatic = (
            triggers == ([] if reused else ["capacity"])
            and sum(e["kind"] == "context_compacted" for e in log) == 1
            and view["summary"]
            and view["through"] == len(history)
        )
        exact = row["status"] == "succeeded" and row["text"].strip() == wanted
        budget_ok = all(
            (0 < p["cap"] <= min(128, budget["output"])
             if p["kind"] == "judge" else p["cap"] == budget["output"])
            and p.get("output", 0) <= p["cap"]
            for p in posts
            if p["fingerprint"] != "background"
        )
        if server:
            assert session["requests"] == len(server.requests) == len(posts) == len(server.plan)
            if prepare:
                assert state == ("preparing" if name in ("correction", "cancel") else "ready")
            assert reused == (prepare and name in REUSABLE)
            if prepare and name == "mismatch":
                assert view["recoveries"][-1]["previewMismatch"]
            if prepare and name == "cancel":
                assert totals["cancelled"] and totals["unknown"]
            assert automatic and exact and budget_ok
        checkpoint = None
        if view["summary"]:
            checkpoint = json.loads(next(c.book.rglob("context.json")).read_bytes()).get(
                "checkpoint"
            )
        observation = quality.observe(
            log, checkpoint, prompt, row, wanted, live.OLD_NAME, live.MARK, update=wanted
        )
        if server:
            assert observation["link"] == "verified"
            assert observation["origin"] == ("prepared" if reused else "foreground")
            assert observation["summary"] == "current" and observation["answerCorrect"]
        sample = dict(
            compactionQuality=observation,
            source="mock" if server else "live",
            suite="automatic-v1",
            track="matched",
            version=pin["version"],
            **budget,
            product=policy,
            case=name,
            repeat=1,
            language="en",
            length="long",
            fault=name if name in FIXTURES else "none",
            cache="observed",
            currency="USD" if prices else "unpriced",
            delayMs=delay,
            observedIdleMs=None if server else observed,
            stateAtArrival=state,
            taskDigest=score.task_digest(prompt, [*warmups, delay], wanted, name),
            historyDigest=score.task_digest(prompt, [*history, view["through"]], wanted, None),
            status=row["status"],
            manual=False,
            automatic=automatic,
            passed=automatic
            and observation["link"] == "verified"
            and observation["origin"] == ("prepared" if reused else "foreground")
            and exact
            and all(answer.strip() == "OK" for answer in history[1::2])
            and budget_ok
            and not totals.get("pending")
            and totals.get("used", 0) == int(reused)
            # A real correction can arrive after preparation has finished.
            # It remains valid only if the corrected value was returned.
            and (not reused or prepare and (name in REUSABLE or name == "correction")),
            correctionKept=exact,
            draftConsistent=None,
            requests=session["requests"],
            posts=posts,
            prepared=prepare,
            reused=reused,
            previewUsed=totals.get("used", 0),
            cancelled=totals.get("cancelled", 0),
            pending=totals.get("pending", 0),
            retries=retries,
            unknown=totals.get("unknown", 0),
            elapsedMs=elapsed,
            firstTextMs=first,
            summaryWaitMs=live.summary_wait(log),
            preflightTimeouts=live.preflight_trace(log),
            draftRestored=c.state.get("draft") == prompt,
            answerRequested=any(e["kind"] == "model_request" for e in log),
            joinMs=phases.get("previewJoinMs"),
        )
        score.validate(sample)
        return sample


def run(args, model, server=None, output=None):
    policies = studies.JOIN_POLICIES if args.include_bounded else studies.AUTOMATIC_POLICIES
    if args.policy_grid:
        policies = studies.POLICY_GRID
        if server:
            model = dict(model, capabilities=dict(effort=dict(supported_levels=["low", "medium", "high"])))
    cli = args.cli.resolve()
    pin = arena.profile(cli, model)
    cases = {**CASES, **FIXTURES} if server and not args.policy_grid else CASES
    trials = [
        (name, policy)
        for i, name in enumerate(cases)
        for policy in (
            policies[i:] + policies[:i] if args.policy_grid else policies[::-1] if i % 2 else policies
        )
    ]
    rows = []
    for name, policy in trials:
        if not server:
            signal.alarm(210)
        row = trial(cli, pin, model, server, args.usd_per_million, name, cases[name], policy)
        if not server:
            signal.alarm(0)
            print(json.dumps(row), file=output, flush=True)
            print(name, policy, row["status"], row["automatic"], row["passed"], flush=True)
        rows.append(row)
    result = studies.policy_report(rows, policies, trials)
    result["compactionQuality"] = quality.report(r["compactionQuality"] for r in rows)
    if server:
        prepared = "local/prepare" if args.policy_grid else "prepare"
        assert result["qualified"] and result["arms"][prepared]["tokensPerQualified"] is None
        for arm in result["arms"].values():
            assert sum(v["trials"] for v in arm["cacheBands"].values()) == len(cases)
        if args.policy_grid:
            assert result["routingObserved"]
            assert not studies.policy_report(rows[::-1], policies, trials)["paired"]
        if args.include_bounded:
            bounded = result["arms"]["bounded"]
            assert bounded["cancelled"] >= 1 and bounded["unused"] >= bounded["cancelled"]
            assert bounded["totalCost"] is None and not bounded["usageComplete"]
        assert not studies.policy_report(rows[:-1], policies, trials)["paired"]
        assert result["compactionVerified"]
        for change in (
            None,
            dict(link="unknown"),
            dict(link="mismatch"),
            dict(answerCorrect=False),
            dict(checkpointDigest="x" * 64),
            dict(origin="manual"),
            dict(answerRequests=0),
        ):
            first = dict(rows[0])
            observation = first.pop("compactionQuality")
            if change is not None:
                first["compactionQuality"] = dict(observation, **change)
            rated = studies.policy_report([first, *rows[1:]], policies, trials)
            assert rated["paired"] and not rated["compactionVerified"] and not rated["qualified"]
            assert first["passed"] and rows[0]["compactionQuality"] == observation
            if change is None:
                assert rated["compactionEvidence"]["unknown"] == 1
    print(json.dumps(result))
    return 0 if result["qualified"] else 1


if __name__ == "__main__":
    sys.exit(studies.main(run, __doc__, join_study=True))
