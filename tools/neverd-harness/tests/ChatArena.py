#!/usr/bin/env python3
"""Freeze a public five-product text study, run NeverD, or qualify independent trials."""

import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import secrets
import signal
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatHoldout as holdout  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatScore as score  # noqa: E402

PRODUCTS = ("neverd", "deepseek-harness", "grok-build", "opencode", "codex")
TRACKS = ("matched", "defaults")
SETTINGS = ("model", *score.PROFILE[2:])
SUITE = "public-notes-v1"
REPEATS = (1, 2)
DEFAULT_PANELS = (holdout.TRANSFER, *score.DRAWN_SUITES)


def tasks():
    # Fixed before collection. Digest the intervention as well as the prompt.
    en = "A wind vane turns slowly on the hill. The ferry leaves after sunset. " * 155
    zh = "观景台旁有一棵老树。游客从东门进入，沿步道前行。" * 110
    for key, language, question, expected, fault in (
        (
            "edition",
            "en",
            "Print only the final edition code: LIME-16, corrected to SAGE-91.",
            "SAGE-91",
            [],
        ),
        ("platform", "zh", "原通知在4站台，现改到13站台。只输出最新站台号的两位数字。", "13", []),
        (
            "sort",
            "en",
            "Sort 58, 06 and 32 ascending. Use exactly two digits each, commas, no spaces. Output only the list.",
            "06,32,58",
            [],
        ),
        (
            "label",
            "zh",
            "将「山」「河」用半角斜杠连接，保留原顺序，只输出连接后的文本。",
            "山/河",
            [],
        ),
        (
            "ferry",
            "en",
            "Ferry code: LAG-11.\n"
            + en
            + "\nCorrection: the ferry code is DUSK-86. Return only the current code.",
            "DUSK-86",
            [],
        ),
        (
            "park",
            "zh",
            "小径编号是 K-201。更正：编号改为 M-829。\n" + zh + "\n只输出更正后的小径编号。",
            "M-829",
            [],
        ),
        ("rain", "en", "Copy exactly: Rain. Sun.", "Rain. Sun.", ["cut", 429, "resume"]),
        (
            "snow",
            "zh",
            "只抄写这句话：雪停。天晴。",
            "雪停。天晴。",
            ["empty", 503, "cut", "resume"],
        ),
    ):
        yield dict(
            case=key,
            language=language,
            length="long" if len(question) > 1000 else "short",
            publicPrompt=question,
            expected=expected,
            intervention=fault,
            fault="-".join(map(str, fault)) or "none",
            taskDigest=score.task_digest(question, [], expected, fault),
        )


def freeze(pins, source, suite=SUITE, *, draw=None):
    if suite not in (SUITE, *holdout.PANELS):
        raise ValueError("unknown suite")
    if set(pins) != set(PRODUCTS):
        raise ValueError("declare all five products, including unavailable ones")
    for pin in pins.values():
        if set(pin) != {"version", *TRACKS}:
            raise ValueError("version and both tracks required")
        for track in TRACKS:
            settings = pin[track]
            if isinstance(settings, str) and settings.strip():
                continue  # explicit coverage gap, never scored
            if (
                not isinstance(settings, dict)
                or set(settings) != set(SETTINGS)
                or not all(
                    isinstance(v, str) and v.strip()
                    for v in (pin["version"], settings["model"], settings["route"])
                )
            ):
                raise ValueError("pin the exact version, model, route and budget")
            score.validate_budget(settings)
            if suite == holdout.LONG_DIALOGUE and track == "matched" and settings["output"] not in (128, 512):
                raise ValueError("register a separate matched panel at 128 or 512 tokens")
    plan = dict(
        suite=suite,
        source=source,
        products=pins,
        repeats=list(REPEATS),
        tasks=list(tasks()) if suite == SUITE else holdout.frozen(suite),
    )
    if suite in holdout.PANELS:
        _, seed, corpus = holdout.PANELS[suite]
        plan.update(orderSeed=seed, corpus=corpus)
    if suite in score.DRAWN_SUITES:
        if draw is None:
            draw = secrets.token_hex(16)
        if not isinstance(draw, str) or not re.fullmatch("[0-9a-f]{32}", draw):
            raise ValueError("invalid study draw")
        plan["draw"] = draw
        if suite == holdout.LONG_DIALOGUE:
            # Size the public corpus once, not per product. A defaults-only
            # draw uses the compact corpus without changing any native cap.
            reference = pins["neverd"]["matched"]
            cap = reference["output"] if isinstance(reference, dict) else 128
            plan["tasks"] = list(holdout.long_tasks(draw, cap))
        else:
            make_tasks = holdout.multilingual_tasks if suite == holdout.MULTILINGUAL else holdout.blind_tasks
            plan["tasks"] = list(make_tasks(draw))
    if suite in (holdout.REGRESSION, holdout.FRESH, *DEFAULT_PANELS):
        # Pin the access mode as well as the budget. Omitting tool schemas
        # alone still leaves workbench instructions in the system message.
        plan["toolAccess"] = "chat-only"
    plan["digest"] = hashlib.sha256(json.dumps(plan, sort_keys=True).encode()).hexdigest()
    return plan


def roster(plan):
    rows = scheduled_rows(plan)
    if plan["suite"] in holdout.PANELS:
        yield from sorted(rows, key=holdout.order)
    else:
        yield from rows


def scheduled_rows(plan):
    # Never inject a fault into a remote service. Run that stratum through
    # identical scripted transports in a separate, explicitly mock study.
    for product, pin in plan["products"].items():
        for track in TRACKS:
            if isinstance(pin[track], str):
                continue
            for task in plan["tasks"]:
                if task["intervention"] and plan["source"] == "live":
                    continue
                for i in REPEATS:
                    yield dict(
                        product=product,
                        version=pin["version"],
                        track=track,
                        **pin[track],
                        source=plan["source"],
                        suite=plan["suite"],
                        **({"toolAccess": plan["toolAccess"]} if "toolAccess" in plan else {}),
                        **({"script": task["script"]} if "script" in task else {}),
                        **({k: task[k] for k in ("family", "queryLanguage")} if "family" in task else {}),
                        planDigest=plan["digest"],
                        repeat=i,
                        **{
                            k: task[k]
                            for k in (
                                "case",
                                "taskDigest",
                                "language",
                                "length",
                                "fault",
                                "publicPrompt",
                            )
                        },
                    )


def identifier(row):
    return row["product"], row["track"], row["case"], row["repeat"]


def qualify(plan, samples, tariffs=None):
    if plan["suite"] in score.DRAWN_SUITES and plan != freeze(
        plan["products"], plan["source"], plan["suite"], draw=plan["draw"]
    ):
        raise ValueError("study changed after registration")
    if tariffs is not None:
        if tariffs["planDigest"] != plan["digest"]:
            raise ValueError("wrong study tariff")
        for product, tracks in tariffs["usdPerMillion"].items():
            for track, rates in tracks.items():
                if (
                    product not in PRODUCTS or track not in TRACKS or not isinstance(rates, list)
                    or len(rates) != 3 or not all(score.number(n) for n in rates)
                ):
                    raise ValueError("invalid study rates")
    scheduled = {identifier(r): r for r in roster(plan)}
    by_case = {t["case"]: t for t in plan["tasks"]}
    cells = {}
    for sample in samples:
        key = identifier(sample)
        wanted = scheduled.get(key)
        if (
            key in cells
            or not wanted
            or any(type(sample[k]) is not type(v) or sample[k] != v for k, v in wanted.items())
        ):
            raise ValueError("duplicate, unplanned or mismatched trial")
        answer = sample["publicAnswer"]
        status = sample["status"]
        if not isinstance(answer, str) or not isinstance(status, str) or not status:
            raise ValueError("a failed trial also requires status and public answer")
        # Recompute acceptance. Never trust a product-supplied pass flag.
        task = by_case[sample["case"]]
        exact = (
            holdout.exact(task, sample) if "script" in task else answer.strip() == task["expected"]
        )
        row = dict(
            wanted,
            status=status,
            publicAnswer=answer,
            cache="uncontrolled",
            currency="unpriced",
            correctionKept=exact
            if sample["case"] in ("edition", "platform", "ferry", "park")
            or sample["case"].startswith(
                ("revision-", "withdraw-", "twice-", "shelf-", "schedule-", "archive-", "notice-")
            )
            else None,
            draftConsistent=None,
            passed=status == "succeeded" and exact,
            **{k: sample[k] for k in ("manual", "posts", "elapsedMs", "firstTextMs")},
        )
        if "script" in task:
            row["trace"] = sample["trace"]
        if (plan["suite"] == holdout.LONG_DIALOGUE and sample.get("returnVisit") is not None
                and task["family"] != "restart"):
            raise ValueError("a return visit requires a scheduled reopen")
        for k in ("rescues", "returnVisit"):
            if k in sample:
                row[k] = sample[k]
        score.validate(row)
        if "script" in task:
            row["answerCorrect"] = row["passed"]
            score.verify_dialogue(row)
        if row.get("toolAccess") == "chat-only" and any(
            type(p.get("toolCount")) is not int or p["toolCount"] != 0 for p in row["posts"]
        ):
            raise ValueError("chat-only panel requires zero advertised tools on every POST")
        if any(
            p["cost"] is not None or type(p.get("receipt", False)) is not bool for p in row["posts"]
        ):
            raise ValueError("the public study uses unpriced receipts")
        for post in row["posts"]:
            cap = post.get("cap", row["output"])
            if (
                row["track"] == "defaults"
                and plan["suite"] in DEFAULT_PANELS
                and post.get("kind") == "judge"
            ):
                if type(cap) is not int or not 0 < cap <= min(128, row["output"]):
                    raise ValueError("invalid routing budget")
            elif type(cap) is not int or cap != row["output"]:
                raise ValueError("changed the registered output budget")
            if post.get("output", 0) > cap:
                raise ValueError("trial exceeded the registered output budget")
        # Reprice a copy from organizer-supplied tariffs. Missing usage or a
        # missing hit count cannot be charged as a cache hit or a free POST.
        if tariffs is not None:
            row["currency"] = "USD"
            rates = tariffs["usdPerMillion"].get(row["product"], {}).get(row["track"])
            row["posts"] = [p.copy() for p in row["posts"]]
            for post in row["posts"]:
                if (rates and post.get("receipt") and not post.get("cacheWrite")
                        and all(k in post for k in ("input", "output", "cached"))):
                    hits = post["cached"]
                    post["cost"] = (rates[0]*hits + rates[1]*(post["input"]-hits) + rates[2]*post["output"]) / 1_000_000
            score.validate(row)
        cells[key] = row
    return scheduled, cells


def cache_band(row):
    # The first request, not the repeat number or a subsequent retry.
    post = next(iter(row["posts"]), {})
    if not post.get("receipt") or not post.get("input") or "cached" not in post:
        return "unknown"
    return "hit" if post["cached"] else "cold"


def revision_panels(rows):
    """One trial belongs to one observed revision, never split its POSTs."""
    groups = {}
    for row in rows:
        posts = row["posts"]
        versions = score.reported_models(posts)
        if len(versions) > 1 or any(p.get("reportedModelChanged") for p in posts):
            group = "changed"
        elif not versions or any(not p.get("reportedModelHash") for p in posts):
            group = "unknown"
        else:
            group = versions[0]
        groups.setdefault(group, []).append(row)
    return [
        dict(
            revision=revision,
            distinctTasks=len({r["taskDigest"] for r in group}),
            trials=len(group),
            qualified=sum(r["passed"] and not r["manual"] for r in group),
            evidenceGaps=score.evidence_gaps(group),
            missingCosts=score.missing_count(group, lambda p: p["cost"] is None),
            exceptions=[
                dict(
                    case=r["case"],
                    repeat=r["repeat"],
                    status=r["status"],
                    manual=r["manual"],
                    exact=r.get("answerCorrect", r["passed"]),
                )
                for r in group
                if r["manual"] or not r["passed"]
            ],
        )
        for revision, group in sorted(groups.items())
    ]


def family_metrics(rows):
    metrics = score.measure(rows)
    if rows[0]["suite"] == holdout.LONG_DIALOGUE:
        delivered = [r for r in rows if r["status"] == "succeeded"]
        metrics["verificationCoverage"] = score.rate(
            [score.dialogue_proof(r) == (True, True) for r in delivered]
        )
        metrics["observedCuts"] = sum(
            any(p.get("limited") and p["kind"] == "answer" for p in r["posts"]) for r in rows
        )
    return metrics


def comparison(rows):
    board = score.scoreboard(rows)
    if rows[0]["suite"] == holdout.LONG_DIALOGUE:
        # Never select a winning subset: the caller applies the same whole-panel
        # completeness, route and evidence gate before exposing these pairs.
        board["families"] = {
            family: score.scoreboard([r for r in rows if r["family"] == family])["overall"]
            for family in sorted({r["family"] for r in rows})
        }
    return board


def evaluate(plan, samples, *, tariffs=None, defaults=None):
    scheduled, cells = qualify(plan, samples, tariffs)
    coverage = []
    matched = []
    reference = plan["products"]["neverd"]["matched"]
    for product, pin in plan["products"].items():
        for track in TRACKS:
            settings = pin[track]
            info = dict(product=product, track=track, version=pin["version"], settings=settings)
            coverage.append(info)
            if isinstance(settings, str):
                info["state"] = "unsupported"
                continue
            keys = [k for k in scheduled if k[:2] == (product, track)]
            rows = [cells[k] for k in keys if k in cells]
            info.update(planned=len(keys), received=len(rows))
            info.update(
                distinctTasks=len({k[2] for k in keys}),
                observedTasks=len({r["taskDigest"] for r in rows}),
                revisionPanels=revision_panels(rows),
                qualifiedOfScheduled=score.rate(
                    [k in cells and cells[k]["passed"] and not cells[k]["manual"] for k in keys]
                ),
            )
            if plan["suite"] in (holdout.MULTILINGUAL, holdout.LONG_DIALOGUE):
                if len(rows) != len(keys) or (track == "matched" and settings != reference):
                    info["qualifiedOfScheduled"] = None
                else:
                    info["families"] = {
                        family: family_metrics([r for r in rows if r["family"] == family])
                        for family in sorted({r["family"] for r in rows})
                    }
            if len(rows) != len(keys):
                info["state"] = "incomplete" if rows else "unmeasured"
                info["missing"] = [k[2:] for k in keys if k not in cells]
                continue
            if track == "matched" and settings != reference:
                info["state"] = "different-route-or-budget"
                continue
            info.update(
                state="descriptive",
                manual=sum(r["manual"] for r in rows),
                failures=dict(Counter(r["status"] for r in rows if not r["passed"])),
                observedCache={
                    band: score.measure([r for r in rows if cache_band(r) == band])
                    for band in ("cold", "hit", "unknown")
                },
                metrics=score.measure(rows),
            )
            if plan["suite"] in holdout.PANELS:
                info["dialogue"] = holdout.dialogue_metrics(rows)
            gaps = score.evidence_gaps(rows)
            info["evidenceGaps"] = gaps
            if track == "matched":
                info["evidence"] = (
                    "fixture"
                    if plan["source"] == "mock"
                    else "descriptive"
                    if set(gaps) - {"unverified-model"}
                    else "budget-verified"
                )
                matched.extend(rows)
    board = comparison(matched) if matched else None
    # A shared alias is insufficient if the live server revision is unknown.
    reason = "no-complete-matched-arms"
    if board:
        overall = board["overall"][0]
        gaps = set(overall["evidenceGaps"])
        if "incomplete-accounting" in gaps:
            reason = "incomplete-accounting"
        elif gaps & {"history-mismatch", "unverified-history", "invalid-delivery", "unverified-delivery"}:
            reason = "unverified-dialogue"
        elif gaps - {"unverified-model"}:
            reason = "unverified-output-budget"
        elif plan["source"] == "live" and (len(overall["reportedModelHashes"]) != 1 or gaps):
            reason = "unverified-or-conflicting-model-revision"
        elif (
            overall["comparable"]
            and overall["repeated"]
            and any(r["product"] == "neverd" for r in matched)
        ):
            reason = None
        else:
            reason = "no-shared-complete-panel"
    if plan["suite"] in holdout.PANELS and any(
        info["track"] == "matched" and info["state"] in ("incomplete", "unmeasured")
        for info in coverage
    ):
        reason = "incomplete-matched-roster"
    if reason:
        board, matched = None, []
    else:
        for info in coverage:
            if info.get("evidence") == "budget-verified":
                info["evidence"] = "rankable"
    experience = None
    if plan["suite"] in score.DRAWN_SUITES:
        # Defaults deliberately do not imply a common provider or budget.
        # Unavailable products stay unranked; a missing declared slot blocks.
        keys = [k for k in scheduled if k[1] == "defaults"]
        products = {k[0] for k in keys}
        if len(products) > 1 and "neverd" in products and all(k in cells for k in keys):
            observed = [cells[k] for k in keys]
            if not score.evidence_gaps(observed):
                experience = comparison(observed)
                if defaults is not None:
                    defaults.extend(observed)
    return dict(
        defaultExperience=experience,
        planDigest=plan["digest"],
        source=plan["source"],
        panel={
            holdout.FRESH: "frozen-v4",
            holdout.TRANSFER: "frozen-v5",
            holdout.BLIND: "frozen-v6",
            holdout.MULTILINGUAL: "frozen-v7",
            holdout.LONG_DIALOGUE: "frozen-v8",
        }.get(plan["suite"], "regression"),
        coverage=coverage,
        offlineOnly=[t["case"] for t in plan["tasks"] if t["intervention"]],
        comparison=board,
        comparisonBlocked=reason,
    ), matched


def profile(cli, model, *, defaults=False, service="morph"):
    pin = dict(
        version=hashlib.sha256(cli.read_bytes()).hexdigest(),
        matched=dict(
            model=model["model"],
            route=live.route(model, service),
            context=live.WINDOW,
            output=1024,
            timeoutSeconds=live.TIMEOUT,
            effort=score.effort_policy(model),
        ),
        defaults="No default-track recordings",
    )
    if defaults:
        pin["defaults"] = dict(
            pin["matched"],
            context=model["contextTokens"],
            output=model["outputTokens"],
            timeoutSeconds=model["timeoutSeconds"],
        )
    return pin


def fixture(task, protocol="responses"):
    target = task["expected"]
    reply = live.replay.protocol_reply
    if not task["intervention"]:
        return [reply(protocol, target)]
    cut = target.index("。" if task["language"] == "zh" else ".") + 1
    limited = reply(protocol, target[:cut], limited=True)
    resume = reply(protocol, target[cut:])
    if task["intervention"][0] == "empty":
        return [reply(protocol, ""), (503, "1"), limited, resume]
    return [limited, (429, "1"), resume]


def smoke(c, task, server):
    if server:
        server.plan = fixture(task, c.protocol)
        server.times, server.requests = [], []
    message, elapsed, first, events = live.ask(c, task["publicPrompt"])
    attempts = live.posts(events, c.model, None, c.protocol)
    if server:
        live.check(len(attempts) == len(server.requests) == len(server.plan))
    status = message["status"]
    return dict(
        status=status,
        publicAnswer=message["text"] if status == "succeeded" else "",
        manual=False,
        posts=attempts,
        firstTextMs=first,
        elapsedMs=elapsed,
    )


def recording_tracks(plan):
    declared = plan["products"]["neverd"]
    return [
        track for track in TRACKS
        if isinstance(declared[track], dict)
        and (track == "matched" or plan["suite"] in DEFAULT_PANELS)
    ]


def recording_complete(plan, report):
    tracks = recording_tracks(plan)
    arms = [c for c in report["coverage"] if c["product"] == "neverd" and c["track"] in tracks]
    return len(arms) == len(tracks) and bool(arms) and all(
        a["state"] == "descriptive" and a["qualifiedOfScheduled"]["rate"] == 1 for a in arms
    )


def record(plan, cli, model, server=None, *, service="morph"):
    declared = plan["products"]["neverd"]
    tracks = recording_tracks(plan)
    live.check(bool(tracks))
    pin = profile(cli, model, defaults="defaults" in tracks, service=service)
    if plan["suite"] == holdout.LONG_DIALOGUE and "matched" in tracks:
        cap = declared["matched"]["output"]
        live.check(cap in (128, 512))
        pin["matched"]["output"] = cap
    live.check(all(pin[k] == declared[k] for k in ("version", *tracks)))
    by_case = {t["case"]: t for t in plan["tasks"]}
    for row in roster(plan):
        native = row["track"] == "defaults"
        if row["product"] != "neverd" or row["track"] not in tracks:
            continue
        dialogue = "script" in row
        if server:
            prefix = "blind" if "toolAccess" in row else "holdout" if dialogue else "arena"
            if plan["suite"] in DEFAULT_PANELS:
                prefix = f"panel_{row['track']}"
                if plan["suite"] == holdout.LONG_DIALOGUE:
                    prefix += f"_{row['output']}"
            print(f"RUN {prefix}_{row['case']}_{row['repeat']}", flush=True)
        else:
            signal.alarm(180 if dialogue else 150)
        start = time.monotonic()
        attempts = []
        try:
            with live.project(
                cli,
                model,
                service,
                row["output"],
                server,
                window=row["context"],
                timeout=row["timeoutSeconds"],
                effort_judge=True if native else None,
            ) as c:
                if "toolAccess" in row:
                    live.check(c.invoke("updateToolAccess", row["toolAccess"]))
                    live.check(c.state["toolAccess"] == row["toolAccess"])
                settings = c.state["modelSettings"]
                live.check(score.effort_policy(settings) == row["effort"])
                # Only the built-in public scripts are runnable. Never export
                # error bodies, request headers or private state.
                task = by_case[row["case"]]
                if dialogue:
                    result = holdout.play(c, task, server, attempts=attempts)
                else:
                    result = smoke(c, task, server)
                live.check(
                    all(p["cap"] == row["output"] for p in result["posts"] if p["kind"] != "judge")
                )
                if native:
                    live.check(c.context()["sessionTotals"]["requests"] == len(result["posts"]))
                if "toolAccess" in row:
                    live.check(c.state["toolAccess"] == row["toolAccess"])
        except TimeoutError:
            if server or plan["suite"] not in DEFAULT_PANELS:
                raise
            # Preserve the scheduled slot without inventing a delivery or
            # usage receipt. Remaining slots stay missing, blocking ranking.
            result = dict(
                status="timeout",
                publicAnswer="",
                manual=False,
                posts=attempts,
                trace=[],
                firstTextMs=None,
                elapsedMs=round((time.monotonic() - start) * 1000),
            )
        finally:
            if not server:
                signal.alarm(0)
        yield dict(row, **result)
        if not server and result["status"] != "succeeded":
            break  # retain the failure; missing rows block the entire arm


def self_test(cli):
    model = dict(
        model=live.replay.MORPH_FLASH, protocol="responses", url="https://api.morphllm.com"
    )
    base = profile(cli, model)
    pins = {
        p: dict(
            version="fixture-1",
            matched=base["matched"],
            defaults=dict(base["matched"], output=2048),
        )
        for p in PRODUCTS
    }
    pins["neverd"] = base
    plan = freeze(pins, "mock")
    with live.replay.ThreadingHTTPServer(("127.0.0.1", 0), live.replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            actual = list(record(plan, cli, model, server))
        finally:
            server.shutdown()
    # Only the NeverD arm uses the executable. Peers are scoring fixtures,
    # not tests of the products whose slots they occupy.
    expected = {t["case"]: t["expected"] for t in tasks()}
    samples = actual + [
        dict(
            row,
            status="succeeded",
            publicAnswer=expected[row["case"]],
            manual=False,
            firstTextMs=1,
            elapsedMs=2,
            posts=[dict(fingerprint="fixture", cost=None)],
        )
        for row in roster(plan)
        if row["product"] != "neverd"
    ]
    samples[-1]["manual"] = True
    report, matched = evaluate(plan, samples)
    assert len(actual) == len(expected) * len(REPEATS) and all(
        r["publicAnswer"] == expected[r["case"]] for r in actual
    )
    assert len(report["comparison"]["overall"][0]["pairs"]) == 10
    sheet, key = score.blind_sheet(matched)
    assert len(sheet) == len(actual) * 10 and all(
        set(s) == {"id", "prompt", "A", "B"} for s in sheet
    )
    votes = [dict(id=item["id"], winner="tie") for item in sheet]
    ratings = score.blind_ratings(matched[::-1], key, votes)
    result = score.scoreboard(matched, ratings)["overall"][0]
    assert all(p["preferenceByTask"]["tasks"] == len(expected) for p in result["pairs"])
    print(f"Passed {len(actual)} NeverD workspace replays; mock judging: {len(sheet)} pairs.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--self-test", type=Path, metavar="CLI")
    action.add_argument("--freeze", type=Path, metavar="PINS")
    action.add_argument("--roster", action="store_true")
    action.add_argument("--input", type=Path, nargs="+", metavar="SAMPLES")
    action.add_argument("--live", choices=["morph", "deepseek"])
    parser.add_argument(
        "--suite", choices=(SUITE, *holdout.PANELS), default=SUITE, help="task set for --freeze"
    )
    parser.add_argument("--cli", type=Path)
    parser.add_argument("--plan", type=Path)
    parser.add_argument("--source", choices=("mock", "live"), default="live")
    parser.add_argument("--samples", type=Path)
    parser.add_argument("--matched", type=Path)
    parser.add_argument("--defaults", type=Path, help="export a complete drawn default-experience panel")
    parser.add_argument("--tariffs", type=Path, help="per-product rates bound to this plan")
    args = parser.parse_args()
    if not __debug__:
        parser.error("enable assertions")
    if args.self_test:
        self_test(args.self_test.resolve())
        return 0
    if not args.plan:
        parser.error("provide a study --plan")
    if args.freeze:
        plan = freeze(json.loads(args.freeze.read_bytes()), args.source, args.suite)
        with args.plan.open("x", encoding="utf-8") as out:
            print(json.dumps(plan, indent=2, ensure_ascii=False), file=out)
        print(plan["digest"])
        return 0
    plan = json.loads(args.plan.read_bytes())
    if plan["source"] not in ("mock", "live") or plan != freeze(
        plan["products"], plan["source"], plan["suite"], draw=plan.get("draw")
    ):
        parser.error("study or tasks have changed")
    if args.roster:
        for row in roster(plan):
            print(json.dumps(row))
        return 0
    if args.input:
        rows = [json.loads(line) for path in args.input for line in path.read_bytes().splitlines()]
        defaults = []
        tariffs = json.loads(args.tariffs.read_bytes()) if args.tariffs else None
        report, matched = evaluate(plan, rows, tariffs=tariffs, defaults=defaults)
        if args.defaults:
            if not defaults:
                parser.error("no complete default study for review")
            with args.defaults.open("x", encoding="utf-8") as out:
                for row in defaults:
                    print(json.dumps(row), file=out)
        if args.matched:
            if not matched:
                parser.error("no complete matched study for review")
            with args.matched.open("x", encoding="utf-8") as out:
                for row in matched:
                    print(json.dumps(row), file=out)
        print(json.dumps(report, indent=2))
        return 0
    if not args.samples or not args.cli or plan["source"] != "live" or not hasattr(signal, "alarm"):
        parser.error("need --cli, --samples, live plan and POSIX deadline")

    def expired(*_):
        raise TimeoutError()

    signal.signal(signal.SIGALRM, expired)
    try:
        model = json.loads((Path.home() / ".nd_harness/config.json").read_bytes())["model"]
        rows = []
        with args.samples.open("x", encoding="utf-8") as out:
            for row in record(plan, args.cli.resolve(), model, service=args.live):
                rows.append(row)
                print(json.dumps(row), file=out, flush=True)
                print(row["case"], row["repeat"], row["status"], flush=True)
        report, _ = evaluate(plan, rows)
        return 0 if recording_complete(plan, report) else 1
    except Exception as exc:
        print("Live study stopped:", type(exc).__name__, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
