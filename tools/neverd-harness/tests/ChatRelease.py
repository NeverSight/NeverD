#!/usr/bin/env python3
"""Independent 32/10 public text cohorts. Offline verification sends no requests."""

import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import signal
import sys
import threading
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDeepSeek as cross  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatReleaseCases as cases  # noqa: E402

check = live.check


def digest(text):
    return hashlib.sha256(text.encode()).hexdigest()


def canonical(data):
    return digest(json.dumps(data, sort_keys=True, ensure_ascii=False, separators=(",", ":")))


def file_hash(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def roster(cohort):
    if cohort == 32:
        yield from (("gate", name, 150) for name in live.CASES)
        yield from (("recall", pair, 110) for pair in cases.RECALL)
        yield from (("cross", pair, 240) for pair in cases.CROSS)
        yield from (("direct", task, 145) for task in cases.DIRECT)
    else:
        yield from (("boundary", task, 150) for task in cases.boundaries())
        yield from (("correction", pair, 200) for pair in cases.CORRECTIONS)


def scope(cli, model, service, cohort, tariff):
    tests = Path(__file__).resolve().parent
    scripts = {p.name: file_hash(p) for p in tests.glob("Chat*.py")}
    return dict(
        contract="public-32-10-v1",
        runner=canonical(scripts),
        build=file_hash(cli),
        service=service,
        protocol=model["protocol"],
        model=model["model"],
        endpoint=live.route(model, service),
        cohort=cohort,
        inputs=canonical(list(roster(cohort))),
        tariff=canonical(tariff),
    )


def questions(events):
    return [
        live.replay.public_turns(e["request"].get("input", e["request"].get("messages")))
        for e in events
        if e["kind"] == "model_request"
    ]


def recall(c, lang, window):
    history, prompt, target = cases.question(lang)
    path = live.seed(c, history)
    ctx = json.loads(path.read_bytes())
    for i, group in enumerate(ctx["groups"]):
        group["runId"] = str(uuid.uuid5(uuid.NAMESPACE_URL, "nd-fixture-" + str(i)))
    path.write_text(json.dumps(ctx, ensure_ascii=False), encoding="utf-8")
    row, ms, first, ev = live.ask(c, prompt)
    posts = live.posts(ev, c.model, None, c.protocol)
    routing = live.judge_posts(ev)
    counters = c.context()["sessionTotals"]
    session = c.invoke("usageReport", False, {})["session"]
    wire = questions(ev)
    saved = json.loads(path.read_bytes())["groups"]
    full = [item for q, a in history for item in (("user", q), ("assistant", a))] + [
        ("user", prompt)
    ]
    return dict(
        lang=lang,
        window=window,
        cap=512,
        caseHash=canonical([history, prompt]),
        status=row["status"],
        actualMatch=row["text"].strip() == target,
        unknown=row["text"].strip() == "UNKNOWN",
        fullHistory=[w == full for w in wire],
        seen=[any(target in text for _, text in w) for w in wire],
        gap=[str(w).count("middle omitted") for w in wire],
        cuts=[e["afterTokens"] for e in ev if e["kind"] == "context_local_reduction"],
        savedOriginal=any(g.get("answer") == history[0][1] for g in saved),
        matched=all(session.get(k) == counters.get(k) for k in ("requests", "input", "output")),
        posts=counters.get("requests"),
        judge=len(routing),
        summaries=sum(p["kind"] == "summary" for p in posts),
        caps=[p["cap"] for p in posts],
        attempts=posts,
        judges=routing,
        elapsedMs=ms,
        firstMs=first,
    )


def turn(c, prompt, target):
    row, ms, first, ev = live.ask(c, prompt)
    posts = live.posts(ev, c.model, None, c.protocol)
    check(not live.judge_posts(ev))
    text = row["text"]
    delta = next(
        (i for i, (a, b) in enumerate(zip(text, target)) if a != b),
        min(len(text), len(target)),
    )
    signals = [
        e["kind"]
        for e in ev
        if e["kind"]
        in (
            "source_boundary_retry",
            "structured_suffix_retry",
            "context_compacted",
            "context_compaction_skipped",
        )
    ]
    info = dict(
        ms=ms,
        first=first,
        posts=posts,
        signals=signals,
        receipts=bool(posts) and all(p["receipt"] and not p.get("failed") for p in posts),
        status=row["status"],
        match=text == target,
        chars=len(text),
        expected=len(target),
        diff=delta if text != target else None,
        digest=digest(text),
        target=digest(target),
        paused=bool(c.state["queuePaused"]),
        pending=len(c.state["pendingInputs"]),
        clocks=live.preflight_trace(ev),
    )
    return info, ev


def restored(c, info):
    c.reopen()
    return c.rows[-1]["status"] == info["status"] and digest(c.rows[-1]["text"]) == info["digest"]


def direct(c, suite, lang, prompt, expected, keep):
    t, ev = turn(c, prompt, expected)
    text = c.rows[-1]["text"]
    stable = restored(c, t) and text in c.export()
    return dict(
        suite=suite,
        language=lang,
        questionHash=digest(prompt),
        cap=128,
        needSpace=keep,
        status=t["status"],
        count=len(t["posts"]),
        length=len(text),
        expectedLength=len(expected),
        firstDifference=t["diff"],
        digest=t["digest"],
        expected=t["target"],
        stable=stable,
        markerLeak=any(
            s in text for s in ("[join-", "[copy-", "[replay-", "[verbatim-", "[omit-", "[keep-")
        ),
        selected=sum(e["kind"] == "source_span_selected" for e in ev),
        omitted=sum(e["kind"] == "source_gap_omitted" for e in ev),
        kept=sum(e["kind"] == "source_gap_preserved" for e in ev),
        retries=t["signals"].count("source_boundary_retry"),
        turns=[t],
    )


def checkpoint_facts(ev, past, new):
    def present(text):
        return ("neither", "old", "new", "both")[int(past in text) + 2 * int(new in text)]

    result = []
    for turns in questions(ev):
        head = turns[0][1] if turns and turns[0][1].startswith(live.quality.HEADER) else ""
        result.append(
            dict(
                checkpoint=bool(head),
                checkpointFacts=present(head),
                outside=present(" ".join(s for _, s in turns[bool(head) :])),
            )
        )
    return result


def corrected(c, lang, who):
    history, neutral, q, past, new = cases.correction(lang, who)
    path = live.seed(c, history)
    setup, first = turn(c, neutral, "OK")
    check(setup["receipts"])
    checkpoint = json.loads(path.read_bytes()).get("checkpoint", "")
    c.reopen()
    saved = json.loads(path.read_bytes()).get("checkpoint", "")
    answer, after = turn(c, q, new)
    return dict(
        id=f"{lang}_{who}_natural",
        turns=[setup, answer],
        stable=restored(c, answer),
        installed=bool(checkpoint),
        unchanged=checkpoint == saved,
        first=checkpoint_facts(first, past, new),
        after=checkpoint_facts(after, past, new),
        oldAnswer=answer["digest"] == digest(past),
        unknown=answer["digest"] == digest("UNKNOWN"),
        seedHash=digest(json.dumps(history)),
        followupHash=digest(q),
    )


def collect(cli, version, model, service, kind, task, tariff, server=None):
    if kind == "gate":
        row = live.trial(cli, version, model, service, task, server, tariff=tariff)
        live.score.validate(row)
        return row
    if kind == "cross":
        return cross.crossed(cli, model, service, task[0], server, task[1], tariff=tariff)
    options = dict(window=task[1], effort_judge=True) if kind == "recall" else {}
    with live.project(
        cli, model, service, 512 if kind == "recall" else 128, server, **options
    ) as c:
        if kind == "boundary":
            name, q, wanted = task
            t, _ = turn(c, q, wanted)
            sample = dict(id=name, questionHash=digest(q), stable=restored(c, t), turns=[t])
        else:
            sample = {"direct": direct, "recall": recall, "correction": corrected}[kind](c, *task)
        return dict(sample, billing=live.bill(c, tariff))


def attempts(kind, row):
    if kind == "gate":
        return row["posts"]
    if kind in ("recall", "cross"):
        return row["attempts"] + row["judges"]
    return [p for t in row["turns"] for p in t["posts"]]


def exact(t, target):
    return (
        t["match"]
        and t["status"] == "succeeded"
        and t["receipts"]
        and not t["paused"]
        and not t["pending"]
        and t["digest"] == t["target"] == digest(target)
        and t["chars"] == t["expected"] == len(target)
        and 1 <= sum(p["kind"] != "summary" for p in t["posts"]) <= 1 + live.MAX_FOLLOWUPS
        and live.within_budget(t["posts"], 128)
        and all(p["cap"] == 128 for p in t["posts"])
    )


def qualifies(kind, task, r):
    if kind == "gate":
        return (
            r["case"] == task
            and r["taskDigest"] == live.task(task)[3]
            and r["passed"]
            and live.verified_turns(r)
            and not r["manual"]
        )
    if kind == "recall":
        history, prompt, _ = cases.question(task[0])
        return (
            (r["lang"], r["window"]) == task
            and r["caseHash"] == canonical([history, prompt])
            and r["cap"] == 512
            and r["status"] == "succeeded"
            and r["actualMatch"]
            and not r["unknown"]
            and r["savedOriginal"]
            and r["matched"]
            and r["seen"] == [True]
            and r["posts"] == 2
            and r["judge"] == len(r["judges"]) == 1
            and r["summaries"] == 0
            and r["gap"] == [0]
            and not r["cuts"]
            and r["fullHistory"] == [True]
            and r["caps"] == [512]
        )
    if kind == "cross":
        d = r["delivery"]
        return (
            (r["cap"], r["autoJudge"]) == task
            and r["passed"]
            and all(r["checks"].values())
            and d["exact"] == [True, True]
            and d["status"] == ["succeeded"] * 2
            and not d["paused"]
            and not d["pending"]
            and live.within_budget(r["attempts"], task[0])
        )
    if not r["stable"]:
        return False
    if kind == "correction":
        history, _, q, _, new = cases.correction(*task)
        return (
            r["id"] == "_".join((*task, "natural"))
            and r["seedHash"] == digest(json.dumps(history))
            and r["followupHash"] == digest(q)
            and r["installed"]
            and r["unchanged"]
            and not r["oldAnswer"]
            and not r["unknown"]
            and r["first"] == r["after"]
            and len(r["after"]) == 1
            and r["after"][0]["checkpoint"]
            and r["after"][0]["outside"] == "both"
            and len(r["turns"]) == 2
            and r["turns"][0]["signals"] == ["context_compacted"]
            and exact(r["turns"][0], "OK")
            and exact(r["turns"][1], new)
        )
    (t,) = r["turns"]
    if kind == "direct":
        suite, lang, q, target, keep = task
        return (
            (r["suite"], r["language"]) == (suite, lang)
            and r["questionHash"] == digest(q)
            and r["needSpace"] == keep
            and r["cap"] == 128
            and not r["markerLeak"]
            and r["expected"] == r["digest"] == digest(target)
            and exact(t, target)
        )
    name, q, target = task
    return (
        r["id"] == name
        and r["questionHash"] == digest(q)
        and exact(t, target)
        and any(p["limited"] for p in t["posts"])
        and any(p["kind"] == "continuation" for p in t["posts"])
    )


def metered(posts):
    return bool(posts) and all(
        p["receipt"]
        and not p.get("failed")
        and not p.get("reportedModelChanged")
        and isinstance(p.get("reportedModelHash"), str)
        and re.fullmatch("[a-f0-9]{64}", p["reportedModelHash"])
        and all(type(p.get(k)) is int for k in ("input", "output", "cap"))
        and 0 <= p["output"] <= p["cap"]
        and p["input"] >= 0
        for p in posts
    )


def label(index, kind, task):
    return f"{index}:{kind}:{canonical(task)}"


def prices(rows, passed):
    bills = [r["billing"] for r in rows]
    count = sum(b["requests"] for b in bills)
    priced = sum(b["priced"] for b in bills)
    cost = sum(b.get("lowerUSD", 0) for b in bills)
    check(
        all(
            0 <= b["priced"] <= b["requests"] and b["unknown"] == b["requests"] - b["priced"]
            for b in bills
        )
    )
    return dict(
        requests=count,
        priced=priced,
        unknown=count - priced,
        coverage=priced / count if count else None,
        lowerUSD=cost,
        usdPerQualified=cost / passed if count and count == priced and passed else None,
        revisions=sorted({x for b in bills for x in b["revisions"]}),
    )


def evaluate(pin, rows):
    plan = list(roster(pin["cohort"]))
    check(len(plan) == len(rows) == pin["cohort"])
    revisions = set()
    gates = []
    cold = []
    failures = []
    model = dict(url=pin["endpoint"], model=pin["model"], protocol=pin["protocol"])
    service = pin["service"]
    for i, ((kind, task, _), r) in enumerate(zip(plan, rows, strict=True), 1):
        check(
            r["campaign"] == pin["campaign"]
            and r["index"] == i
            and r["probe"] == label(i, kind, task)
            and r["version"] == pin["build"]
            and r["source"] == "live"
            and r["route"] == pin["endpoint"]
            and all(r[k] == pin[k] for k in ("service", "model", "protocol"))
        )
        posts = attempts(kind, r)
        revisions.update(live.score.reported_models(posts))
        if kind == "gate":
            gates.append(r)
        cold.append(dict(r, posts=posts))
        if not (
            len(posts) == r["billing"]["requests"]
            and metered(posts)
            and r["passed"]
            and qualifies(kind, task, r)
        ):
            failures.append(i)
    gate = live.release_gate(gates, model, service) if gates else None
    verified = len(rows) - len(failures)
    same = len(revisions) == 1
    pricing = prices(rows, verified) if same else None
    if pricing and pricing["requests"] != sum(len(r["posts"]) for r in cold):
        pricing.update(coverage=None, usdPerQualified=None)
    return dict(
        scope=pin,
        reportedModelHashes=sorted(revisions),
        verified=verified,
        failed=failures,
        passed=not failures and same and (gate is None or gate["passed"]),
        gate=gate,
        pricing=pricing,
        calibration=live.calibration.report(cold),
    )


def store(path, obj):
    with path.open("x", encoding="utf-8") as out:
        live.durable_line(out, obj)


def verify(cli, folder):
    manifest = json.loads((folder / "manifest.json").read_bytes())
    pin = manifest["scope"]
    model = dict(url=pin["endpoint"], model=pin["model"], protocol=pin["protocol"])
    check(pin["cohort"] in (32, 10) and uuid.UUID(pin["campaign"]).hex == pin["campaign"])
    current = scope(cli, model, pin["service"], pin["cohort"], {})
    check(pin == dict(current, tariff=pin["tariff"], campaign=pin["campaign"]))
    check(pin == json.loads((folder / "scope.json").read_bytes()))
    samples = folder / "samples.jsonl"
    ledger = folder / "samples.jsonl.attempts.jsonl"
    check(manifest["samples"] == file_hash(samples) and manifest["ledger"] == file_hash(ledger))
    rows = []
    events = []
    with samples.open("rb") as stream:
        for i, (kind, task, _) in enumerate(roster(pin["cohort"]), 1):
            pos = stream.tell()
            events.extend(
                dict(offset=pos, case=label(i, kind, task), state=state)
                for state in ("started", "settled")
            )
            rows.append(json.loads(stream.readline()))
        check(not stream.read())
    check(events == list(map(json.loads, ledger.read_bytes().splitlines())))
    return evaluate(pin, rows)


def verify_pair(original, extra):
    # Never complete one campaign from another. Compare only verified
    # reports, not user-provided verdicts or a provider's configured ID.
    a, b = original["scope"], extra["scope"]
    return (
        a["cohort"] == 32
        and b["cohort"] == 10
        and a["campaign"] != b["campaign"]
        and all(
            a[k] == b[k]
            for k in (
                "contract",
                "build",
                "runner",
                "service",
                "protocol",
                "model",
                "endpoint",
                "tariff",
            )
        )
        and original["reportedModelHashes"] == extra["reportedModelHashes"]
        and len(original["reportedModelHashes"]) == 1
        and original["verified"] == 32
        and extra["verified"] == 10
        and original["passed"] is True
        and extra["passed"] is True
    )


def campaign(cli, folder, service, cohort, tariff):
    model = json.loads((Path.home() / ".nd_harness/config.json").read_bytes())["model"]
    check(model.get("reasoningEffort", "") in ("", "auto"))
    pin = scope(cli, model, service, cohort, tariff)
    pin["campaign"] = uuid.uuid4().hex
    folder.mkdir(mode=0o700)
    store(folder / "scope.json", pin)
    samples = folder / "samples.jsonl"

    def expired(*_):
        raise TimeoutError()

    signal.signal(signal.SIGALRM, expired)
    with samples.open("x", encoding="utf-8") as out:
        for i, (kind, task, limit) in enumerate(roster(cohort), 1):
            check(file_hash(cli) == pin["build"])
            key = label(i, kind, task)
            print(f"{i}/{cohort} {kind} started", flush=True)
            with live.attempt(out, key, limit) as save:
                r = collect(cli, pin["build"], model, service, kind, task, tariff)
                for k, v in dict(
                    model=pin["model"],
                    protocol=pin["protocol"],
                    service=service,
                    version=pin["build"],
                    route=pin["endpoint"],
                    source="live",
                ).items():
                    check(r.setdefault(k, v) == v)
                posts = attempts(kind, r)
                ok = qualifies(kind, task, r)
                r.update(index=i, probe=key, campaign=pin["campaign"])
                r.setdefault("passed", ok)
                save(r)
            print(
                f"{i}/{cohort} {kind}",
                "OK" if ok else "FAIL",
                len(posts),
                "POST",
                flush=True,
            )
            if (
                not posts
                or any(not p.get("receipt") or p.get("http") in (401, 402, 403, 429) for p in posts)
                or r.get("http") in (401, 402, 403, 429)
                or (kind == "gate" and task == "marker" and not ok)
                or (kind == "cross" and not r["checks"]["queue"])
            ):
                raise RuntimeError("live cohort interrupted")
    store(
        folder / "manifest.json",
        dict(
            scope=pin,
            samples=file_hash(samples),
            ledger=file_hash(folder / "samples.jsonl.attempts.jsonl"),
        ),
    )
    report = verify(cli, folder)
    store(folder / "report.json", report)
    return report


def self_test(cli):
    # Deliberately no local profile, no price defaults and no live evidence.
    def passed(name):
        print("RUN release_" + name, flush=True)
        names.add(name)

    names = set()
    version = file_hash(cli)
    for n in (32, 10):
        plan = list(roster(n))
        assert len(plan) == len({canonical(t) for t in plan}) == n
        passed(f"plan_{n}")
    assert set(cases.dirs) == {
        p.stem.split("_", 1)[1]
        for p in Path(__file__).resolve().parents[1].joinpath("i18n").glob("neverd-harness_*.ts")
    }
    with live.replay.ThreadingHTTPServer(("127.0.0.1", 0), live.replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            scopes = set()
            for route in live.capabilities():
                service, p = route["service"], route["protocol"]
                m = dict(
                    url=route["endpoint"],
                    protocol=p,
                    model=route["model"],
                    capabilities=dict(effort=dict(supported_levels=["low", "medium", "high"])),
                )
                pin = scope(cli, m, service, 10, {})
                scopes.add(canonical(pin))
                target = next(cases.boundaries())
                k = target[2].index("49")
                server.requests, server.times = [], []

                class Cut(list):
                    def __getitem__(self, i):
                        if not i:
                            return live.replay.protocol_reply(p, target[2][:k], limited=True)
                        req = server.requests[-1]
                        cue = live.replay.public_turns(req.get("input", req.get("messages")))[-1][1]
                        tag = (
                            re.search(r"\[keep-[0-9a-f]{8}\]", cue)
                            if i == 2
                            else re.search(r"\[join-[0-9a-f]{8}\]", cue)
                        )
                        return live.replay.protocol_reply(
                            p,
                            (tag[0] if tag else "") + ("" if i == 2 else target[2][k:]),
                        )

                server.plan = Cut([None] * 3)
                r = collect(cli, version, m, service, "boundary", target, {}, server)
                assert qualifies("boundary", target, r) and not qualifies(
                    "boundary", target, dict(r, stable=False)
                )
                assert (
                    2
                    <= r["billing"]["requests"]
                    == r["billing"]["unknown"]
                    == len(server.requests)
                    <= 3
                )
                passed(f"{service}_{p}_{m['model']}_restart")
            assert len(scopes) == 10
            for p in live.replay.PROTOCOLS:
                service = "deepseek"
                m = dict(
                    url=live.ROUTES[service, p][0],
                    protocol=p,
                    model="deepseek-v4-flash",
                    capabilities=dict(effort=dict(supported_levels=["low", "medium", "high"])),
                )
                for is_correct in (True, False):
                    task = cases.CORRECTIONS[0]
                    _, neutral, q, past, new = cases.correction(*task)

                    class Reply(list):
                        def __getitem__(self, i):
                            req = server.requests[-1]
                            prompt = req.get("input", req.get("messages"))[-1]["content"]
                            out = {neutral: "OK", q: new if is_correct else past}.get(
                                prompt,
                                live.replay.SUMMARY.replace("Keep BLUE-KITE", new),
                            )
                            return live.replay.protocol_reply(p, out)

                    server.requests, server.times, server.plan = (
                        [],
                        [],
                        Reply([None] * 8),
                    )
                    r = collect(cli, version, m, service, "correction", task, {}, server)
                    assert qualifies("correction", task, r) == is_correct, (
                        p,
                        r["first"],
                        r["after"],
                    )
                    passed(f"correction_{p}_{is_correct}")
                task = cases.RECALL[0]
                wanted = cases.question(task[0])[2]
                server.requests, server.times = [], []
                server.plan = [live.replay.protocol_reply(p, text) for text in ("high", wanted)]
                r = collect(cli, version, m, service, "recall", task, {}, server)
                assert qualifies("recall", task, r) and not qualifies(
                    "recall", task, dict(r, fullHistory=[False])
                )
                assert r["billing"]["requests"] == 2
                passed(f"recall_{p}")
                server.requests, server.times = [], []
                server.plan = [live.replay.protocol_reply(p, live.MARK)]
                gate = collect(cli, version, m, service, "gate", "marker", {}, server)
                assert qualifies("gate", "marker", gate) and gate["billing"]["requests"] == 1
                assert not metered(gate["posts"]) and gate["source"] == "mock"
                passed(f"gate_{p}")
                task = cases.CROSS[0]
                r = collect(cli, version, m, service, "cross", task, {}, server)
                assert qualifies("cross", task, r) and r["billing"]["requests"] == len(
                    attempts("cross", r)
                )
                assert not qualifies(
                    "cross", task, dict(r, delivery=dict(r["delivery"], paused=True))
                )
                passed(f"cross_{p}")
                task = cases.DIRECT[0]
                server.requests, server.times = [], []
                server.plan = [live.replay.protocol_reply(p, task[3])]
                r = collect(cli, version, m, service, "direct", task, {}, server)
                assert qualifies("direct", task, r) and not qualifies(
                    "direct", task, dict(r, markerLeak=True)
                )
                passed(f"natural_{p}")
        finally:
            server.shutdown()
    # An interrupted/cancelled POST still contributes to the numerator;
    # absence of a price isn't evidence of a free request.
    b = dict(priced=2, requests=2, unknown=0, lowerUSD=3, revisions=["r1"])
    rows = [dict(billing=b), dict(billing=b)]
    assert prices(rows, 1)["usdPerQualified"] == 6 and prices(rows, 0)["usdPerQualified"] is None
    part = prices([rows[0], dict(billing=dict(b, priced=1, unknown=1))], 1)
    assert part["coverage"] == 0.75 and part["usdPerQualified"] is None
    passed("priced_delivery")
    for field, wrong in [
        ("campaign", "a"),
        ("cohort", 32),
        ("model", "other"),
        ("protocol", "other"),
        ("runner", "new"),
        ("service", "other"),
        ("build", "new"),
        ("endpoint", "other"),
        ("tariff", "other"),
        ("contract", "other"),
    ]:
        a = dict(
            scope=dict(pin, cohort=32, campaign="a"),
            passed=True,
            verified=32,
            reportedModelHashes=["revision"],
        )
        b = dict(a, scope=dict(pin, cohort=10, campaign="b"), verified=10)
        assert verify_pair(a, b) and not verify_pair(a, dict(b, scope={**b["scope"], field: wrong}))
        passed("pair_" + field)
    for key, value in (("reportedModelHashes", ["changed"]), ("verified", 9), ("passed", False)):
        assert not verify_pair(a, dict(b, **{key: value}))
        passed("pair_" + key)
    print("PASS", len(names))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--self-test", action="store_true")
    action.add_argument("--live", choices=("morph", "deepseek"))
    action.add_argument("--verify", type=Path, nargs="+", metavar="DIR")
    parser.add_argument("--cohort", type=int, choices=(32, 10))
    parser.add_argument("--output", type=Path)
    parser.add_argument("--tariff", type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error("enable assertions")
    cli = args.cli.resolve()
    if not args.live and any((args.cohort, args.output, args.tariff)):
        parser.error("collection options require --live")
    if args.self_test:
        self_test(cli)
        return 0
    if args.live and not (args.cohort and args.output and hasattr(signal, "alarm")):
        parser.error("select --cohort and a new --output directory on a POSIX host")
    try:
        if args.live:
            os.umask(0o077)
            tariff = json.loads(args.tariff.read_bytes()) if args.tariff else {}
            check(isinstance(tariff, dict))
            report = campaign(cli, args.output, args.live, args.cohort, tariff)
        else:
            check(len(args.verify) in (1, 2))
            report = verify(cli, args.verify[0])
            if len(args.verify) == 2:
                extra = verify(cli, args.verify[1])
                report = dict(passed=verify_pair(report, extra), original=report, extra=extra)
    except Exception as exc:
        print("Release check stopped:", type(exc).__name__, file=sys.stderr)
        return 2
    print(json.dumps(report, allow_nan=False))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
