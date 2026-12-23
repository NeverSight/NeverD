#!/usr/bin/env python3
"""Accounting and comparability are tested separately from the loopback CLI."""

import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena  # noqa: E402
import ChatLive as quality  # noqa: E402
import ChatScore as score  # noqa: E402


def trial(**options):
    info = dict(
        source="mock",
        suite="fixture",
        track="matched",
        model="deepseek-flash",
        currency="test-unit",
        cache="warm",
        language="mixed",
        length="long",
        product="one",
        version="1",
        route="chat",
        context=64000,
        output=4096,
        timeoutSeconds=10,
        effort="server-default",
        case="a",
        taskDigest=score.task_digest(
            options.get("publicPrompt", "Question"), [], "37", options.get("fault")
        ),
        passed=True,
        manual=False,
        correctionKept=True,
        draftConsistent=True,
        firstTextMs=40,
        elapsedMs=80,
        posts=[dict(fingerprint="p", cost=0.1)],
    )
    return dict(info, **options)


def cell(*samples):
    return score.scoreboard(samples)["overall"][0]["rows"][0]


def campaign(spec):
    """Synthetic proof records only; no credentials, adapter or network."""
    rows = []
    for name in quality.CASES:
        cap, last = quality.budget(name)
        _, _, wanted, digest = quality.task(name)
        posts, turns = [], {}
        stages = {"compaction": ("primary", "verification"), "reopen": ("setup", "primary")}
        for stage in stages.get(name, ("primary",)):
            compact = int(name == "compaction" and stage == "primary")
            answer = quality.answer_digest("OK" if stage == "setup" else wanted)
            turns[stage] = dict(
                status="succeeded",
                elapsedMs=50,
                firstTextMs=40,
                summaryWaitMs=10,
                answerDigest=answer,
                capacityStarts=compact,
                compacted=compact,
            )
            if compact:
                turns[stage]["compactionQuality"] = dict(
                    link="verified",
                    origin="foreground",
                    checkpointDigest="e" * 64,
                    summary="previous",
                    retained="both",
                    incoming="neither",
                    answer="current",
                    latestInQuestion=False,
                    answerCorrect=True,
                    answerRequests=1,
                )
            if last:
                turns[stage]["persistedDigest"] = answer
            kinds = ["summary"] * compact + ["answer"] + (["continuation"] if last else [])
            for kind in kinds:
                off = kind == "continuation"
                responses = spec["protocol"] == "responses"
                posts.append(
                    dict(
                        stage=stage,
                        kind=kind,
                        receipt=True,
                        cap=cap,
                        input=22,
                        output=13,
                        fingerprint="d" * 64,
                        cost=None,
                        limited=bool(last and not off),
                        toolCount=0,
                        providerStop=quality.replay.CHAT_STOPS[spec["protocol"]][
                            bool(last and not off)
                        ],
                        reportedModelHash="a" * 64,
                        reportedModelChanged=False,
                        requestedEffort="none" if off and responses else None,
                        requestedThinking=None if responses else "disabled" if off else "enabled",
                        thinkingOff=off,
                        reasoningEvidence="unknown",
                    )
                )
        n = len(posts)
        rows.append(
            trial(
                source="live",
                product="NeverD",
                suite=quality.SUITE,
                contract=quality.CONTRACT,
                version="c" * 64,
                repeat=1,
                taskDigest=digest,
                fault="cutoff" if last else name,
                case=name,
                posts=posts,
                turns=turns,
                context=quality.WINDOW,
                timeoutSeconds=quality.TIMEOUT,
                model=spec["model"],
                protocol=spec["protocol"],
                route=spec["endpoint"],
                output=cap,
                status="succeeded",
                draftRestored=False,
                summaryWaitMs=10,
                summaryKept=False if name == "compaction" else None,
                primaryElapsedMs=50,
                verificationMs=50 if name == "compaction" else None,
                elapsedMs=100,
                sessionReceipt=dict(requests=n, input=22 * n, output=13 * n, unknown=0),
            )
        )
    return rows


class Scores(unittest.TestCase):
    def test_incomplete_or_failed_receipts_are_not_savings(self):
        good = dict(input=100, cached=30, output=7, fingerprint="a", cost=0.2)
        row = trial(posts=[good, dict(good, kind="failed-summary", fingerprint="b")])
        stats = cell(row)
        self.assertEqual(stats["observedCacheHitRate"], 0.3)
        self.assertEqual(stats["wastedTokens"], 107)
        missing = trial(case="lost", passed=False, posts=[dict(fingerprint="c", cost=None)])
        stats = cell(row, missing)
        self.assertIsNone(stats["wastedTokens"])
        self.assertEqual(stats["knownWastedTokens"], 107)
        self.assertIsNone(stats["observedCacheHitRate"])
        self.assertIsNone(stats["costPerQualified"])
        self.assertEqual(cell(row, dict(missing, posts=[]))["costPerQualified"], "0.4")
        self.assertEqual(cell(dict(row, manual=True))["wastedTokens"], 214)
        self.assertIsNone(cell(trial(posts=[dict(good, receipt=False)]))["observedCacheHitRate"])

    def test_pinned_messages_profile(self):
        base = "https://api.deepseek.com/anthropic"
        model = dict(model="deepseek-v4-flash", protocol="messages", url=base)
        self.assertEqual(quality.route(model, "deepseek"), base + "/v1/messages")
        for url in ("https://api.deepseek.com", base + "/v1/responses", base + "?q=/v1/messages"):
            with self.assertRaises(ValueError):
                quality.route(dict(model, url=url), "deepseek")
        self.assertEqual(len(list(quality.capabilities())), 10)

    def test_release_checks_are_not_just_answer_checks(self):
        model = dict(
            model=quality.replay.MORPH_FLASH, protocol="responses", url="https://api.morphllm.com"
        )

        def gate(rows):
            return quality.release_gate(rows, model, "morph")

        rows = campaign(next(quality.capabilities()))
        report = gate(rows)
        self.assertTrue(report["passed"])
        self.assertIsNone(report["cacheHitRate"])
        self.assertEqual(report["missingReportedModel"], 0)
        self.assertEqual(report["thinkingOffEvidence"], dict(positive=0, zero=0, unknown=3))
        self.assertFalse(gate(rows[:-1])["passed"])
        self.assertEqual(report["compactionEvidence"], "verified")
        for change in (
            None,
            dict(link="unknown"),
            dict(link="mismatch"),
            dict(answerCorrect=False),
            dict(checkpointDigest=""),
            dict(checkpointDigest=7),
            dict(answerRequests=True),
            dict(answerRequests=2),
            dict(origin="prepared"),
            dict(answer="previous"),
            dict(summary="both"),
            dict(latestInQuestion=True),
            dict(retained="neither"),
        ):
            altered = campaign(next(quality.capabilities()))
            primary = next(r for r in altered if r["case"] == "compaction")["turns"]["primary"]
            if change is None:
                del primary["compactionQuality"]
            else:
                primary["compactionQuality"].update(change)
            outcome = gate(altered)
            self.assertTrue(outcome["checks"]["delivery"], change)
            self.assertFalse(outcome["checks"]["compactionQuality"], change)
            self.assertFalse(outcome["passed"], change)
            if change is None:
                self.assertEqual(outcome["compactionEvidence"], "unknown")
        for bad in (
            dict(manual=True),
            dict(passed=False),
            dict(source="mock"),
            dict(output=512),
            dict(route="other"),
            dict(effort="low"),
            dict(correctionKept=False),
            dict(firstTextMs=None),
            dict(draftConsistent=False),
            dict(posts=rows[-1]["posts"] * 3),
        ):
            self.assertFalse(gate([*rows[:-1], dict(rows[-1], **bad)])["passed"], bad)
        for bad in (
            dict(receipt=False),
            dict(cap=512),
            dict(output=129),
            dict(thinkingOff=False),
            dict(reasoningEvidence="positive"),
            dict(toolCount=1),
            dict(toolCount=False),
            dict(providerStop=None),
            dict(providerStop="stop"),
        ):
            replacement = campaign(next(quality.capabilities()))[-1]
            replacement["posts"][-1].update(bad)
            self.assertFalse(gate([*rows[:-1], replacement])["passed"], bad)
        rows[0]["posts"][0]["reportedModelHash"] = "a" * 64
        rows[-1]["posts"][0]["reportedModelHash"] = "b" * 64
        self.assertFalse(gate(rows)["checks"]["stableReportedModel"])

    def test_capability_evidence_is_scoped_and_fail_closed(self):
        specs = list(quality.capabilities())
        self.assertTrue(all(s["evidence"] == "unknown" and not s["campaign"] for s in specs))
        for spec in specs:
            rows = campaign(spec)
            interrupted = [*rows, dict(record=score.INTERRUPTION)]
            self.assertTrue(all(r["evidence"] == "unknown" for r in quality.capabilities(interrupted)))
            (measured,) = [s for s in quality.capabilities(rows) if s["evidence"] == "verified"]
            self.assertEqual(measured["scope"], "text-only")
            self.assertEqual(
                measured["revisionGroup"],
                spec["service"] + ":" + rows[0]["posts"][0]["reportedModelHash"],
            )
            self.assertIsNone(spec["revisionGroup"])
            self.assertEqual(measured["workspaceEvidence"], "unknown")
            for key in ("service", "protocol", "model", "endpoint"):
                self.assertEqual(measured[key], spec[key])
            observations = measured["campaign"]["observations"]
            self.assertEqual(
                {p["kind"] for p in observations}, {"summary", "answer", "continuation"}
            )
            self.assertTrue(
                all(
                    p["cached"] is p["reasoning"] is p["absoluteInputError"] is None
                    for p in observations
                )
            )
            for key, value in (("source", "mock"), ("contract", "older"), ("route", "elsewhere")):
                changed = [dict(r, **{key: value}) for r in rows]
                self.assertFalse(
                    any(s["evidence"] == "verified" for s in quality.capabilities(changed))
                )

    def test_removed_or_reordered_evidence_never_passes(self):
        spec = next(quality.capabilities())

        def accepted(rows):
            return next(quality.capabilities(rows))["campaign"]["passed"]

        for label in (
            "summary",
            "verification",
            "no-cut",
            "cut-last",
            "order",
            "unknown-stage",
            "task",
            "delivery",
            "persistence",
            "counter",
            "extra-summary",
            "missing-commit",
            "model-change",
            "no-model",
            "failed",
            "effort",
            "reasoning",
            "lost-setup",
        ):
            rows = campaign(spec)
            cut, reopen, compact = rows[1], rows[3], rows[4]
            if label == "summary":
                compact["posts"].pop(0)
            if label == "verification":
                compact["posts"].pop()
            if label == "order":
                compact["posts"].reverse()
            if label == "extra-summary":
                compact["posts"].append(compact["posts"][0])
            if label == "no-cut":
                cut["posts"][0]["limited"] = False
            if label == "cut-last":
                cut["posts"][-1]["limited"] = True
            if label == "unknown-stage":
                cut["posts"][-1]["stage"] = "unplanned"
            if label == "task":
                cut["taskDigest"] = compact["taskDigest"]
            if label == "delivery":
                compact["turns"]["verification"]["answerDigest"] = "e" * 64
            if label == "persistence":
                del cut["turns"]["primary"]["persistedDigest"]
            if label == "counter":
                cut["sessionReceipt"]["output"] += 1
            if label == "missing-commit":
                compact["turns"]["primary"]["compacted"] = 0
            if label == "lost-setup":
                del reopen["turns"]["setup"]
            if label == "model-change":
                cut["posts"][0]["reportedModelChanged"] = True
            if label == "no-model":
                cut["posts"][0]["reportedModelHash"] = None
            if label == "failed":
                cut["posts"][-1]["failed"] = True
            if label == "effort":
                cut["posts"][-1]["requestedEffort"] = "high"
            if label == "reasoning":
                cut["posts"][-1]["reasoning"] = 1
            # Even coherent totals cannot replace a missing phase.
            compact["sessionReceipt"] = dict(
                requests=len(compact["posts"]),
                input=22 * len(compact["posts"]),
                output=13 * len(compact["posts"]),
                unknown=0,
            )
            self.assertTrue(all(row["passed"] for row in rows))
            self.assertFalse(accepted(rows), label)

    def test_usage_must_belong_to_the_current_request(self):
        req = dict(kind="model_request", request=dict(model="fixture"))
        res = dict(kind="model_response", usage=dict(input_tokens=11, output_tokens=2))
        for events in ([res], [req, res, res], [req, dict(res, kind="context_summary_response")]):
            with self.assertRaises(ValueError):
                quality.posts(events, "fixture", None)

    def test_summary_spans_stop_on_terminal_event(self):
        def event(kind, ms):
            return dict(kind="context_" + kind, elapsedMs=ms)

        events = [
            event("compaction_started", 10),
            event("summary_request", 20),
            event("summary_request", 45),
            event("compaction_skipped", 64),
        ]
        self.assertEqual(quality.summary_wait(events), 54)
        events.append(event("compaction_started", 70))
        self.assertIsNone(quality.summary_wait(events))
        self.assertEqual(quality.summary_wait([*events, event("compacted", 100)]), 84)

    def test_summary_wait_includes_setup_before_first_request(self):
        # The initial estimate and selection ran for 260 ms before the
        # transcript was ready. A later summary attempt cannot reset the clock.
        events = [
            dict(kind="context_compaction_started", elapsedMs=300, preflightSetupMs=260),
            dict(kind="context_summary_request", elapsedMs=315),
            dict(kind="context_summary_request", elapsedMs=680),
            dict(kind="context_compaction_skipped", elapsedMs=1040, reason="preflight_deadline"),
        ]
        self.assertEqual(quality.summary_wait(events), 1000)

    def test_task_identity_must_match_automatic_and_blind_panels(self):
        task = ["Question", [{"a": 1, "b": 2}], "37", ["cutoff", 128]]
        digest = score.task_digest(*task)
        self.assertEqual(
            score.task_digest("Question", [{"b": 2, "a": 1}], "37", ["cutoff", 128]), digest
        )
        for track in ("matched", "defaults"):
            rows = [
                trial(
                    track=track,
                    product=p,
                    repeat=i,
                    publicPrompt="Question",
                    publicAnswer=p,
                    taskDigest=digest,
                )
                for p in ("one", "two")
                for i in (1, 2)
            ]
            self.assertEqual(len(score.blind_sheet(rows)[0]), 2)
            for index in range(4):
                changed = task.copy()
                changed[index] = "different"
                other = score.task_digest(*changed)
                # Vary a product or a whole repetition, even with matching IDs.
                for key, value in (("product", "two"), ("repeat", 2)):
                    different = [dict(r, taskDigest=other) if r[key] == value else r for r in rows]
                    report = score.scoreboard(different)
                    self.assertFalse(
                        any(
                            b["comparable"] or b["pairs"]
                            for b in report["boards"] + report["overall"]
                        )
                    )
                    with self.assertRaises(ValueError):
                        score.blind_sheet(different)
            rows[0]["publicPrompt"] = "stale digest"
            self.assertFalse(score.scoreboard(rows)["overall"][0]["comparable"])

    def test_legacy_task_is_descriptive_only(self):
        old = trial()
        del old["taskDigest"]
        board = score.scoreboard([old, dict(old, product="two")])["overall"][0]
        self.assertFalse(board["comparable"] or board["repeated"] or board["pairs"])
        self.assertEqual(len(board["rows"]), 2)
        for bad in ("z" * 64, None, "01", 1):
            with self.assertRaises(ValueError):
                score.scoreboard([trial(taskDigest=bad)])

    def test_different_revisions_behind_one_alias(self):
        rows = [
            trial(product=p, posts=[dict(fingerprint="x", cost=None, reportedModelHash=p * 64)])
            for p in ("a", "b")
        ]
        board = score.scoreboard(rows)["overall"][0]
        self.assertFalse(board["comparable"] or board["pairs"])
        self.assertEqual(len(board["reportedModelHashes"]), 2)

    def test_false_success_and_wasted_work(self):
        rows = [
            trial(status="succeeded", summaryWaitMs=40, verificationMs=18, primaryElapsedMs=60),
            trial(
                status="succeeded",
                case="wrong",
                passed=False,
                posts=[
                    dict(
                        kind="unused-summary",
                        fingerprint="a",
                        input=100,
                        cached=5,
                        output=7,
                        cost=0.2,
                    )
                ],
            ),
            trial(status="interrupted", case="lost", passed=False),
        ]
        got = cell(*rows)
        self.assertEqual(got["falseSuccess"]["rate"], 0.5)
        self.assertEqual(got["qualified"]["rate"], 1 / 3)
        self.assertEqual(got["summaryWaitP95"], {"n": 1, "ms": 40})
        self.assertEqual(got["verificationP95"], {"n": 1, "ms": 18})
        self.assertEqual(got["unusedSummaryTokens"], 107)
        self.assertEqual(got["unusedSummaryCost"], "0.2")
        self.assertEqual(got["costPerQualified"], "0.4")
        self.assertEqual(got["missingCache"], 2)
        rows[1]["posts"][0]["cost"] = None
        self.assertIsNone(cell(*rows)["unusedSummaryCost"])
        self.assertIsNone(cell(*rows)["costPerQualified"])

    def test_invalid_phase_and_cache_counters(self):
        for bad in (
            dict(summaryWaitMs=-1),
            dict(verificationMs=81),
            dict(primaryElapsedMs=True),
            dict(posts=[dict(fingerprint="a", cost=1, cached=12, input=10)]),
        ):
            with self.assertRaises(ValueError):
                cell(trial(**bad))

    def test_quality_route_never_substitutes_another_service(self):
        model = dict(
            protocol="responses",
            model=quality.replay.MORPH_FLASH,
            url="https://api.morphllm.com/v1",
        )
        self.assertEqual(quality.route(model, "morph"), model["url"] + "/responses")
        for wrong in (
            "http://api.morphllm.com",
            "https://api.morphllm.com.example",
            "https://api.deepseek.com",
            "https://api.morphllm.com/v1?override",
        ):
            with self.assertRaises(ValueError):
                quality.route(dict(model, url=wrong), "morph")
        with self.assertRaises(ValueError):
            quality.route(model, "deepseek")

    def test_chat_cache_aliases_match_the_workspace(self):
        request = dict(kind="model_request", request=dict(model="fixture", messages=[]))
        for name, usage, expected in quality.replay.cache_receipts():
            with self.subTest(name=name):
                response = dict(kind="model_response", usage=usage)
                (post,) = quality.posts(
                    [request, response], "fixture", (1, 10, 20), "chat-completions"
                )
                self.assertTrue(post["receipt"])
                self.assertEqual(post.get("cached"), expected)
                self.assertEqual(post["cost"] is None, expected is None)

    def test_live_accounting_omits_unverified_costs_and_content(self):
        request = dict(kind="model_request", request=dict(model="fixture", input="PRIVATE"))
        usage = dict(
            prompt_tokens=100,
            completion_tokens=22,
            prompt_cache_hit_tokens=75,
            prompt_cache_miss_tokens=25,
            completion_tokens_details=dict(reasoning_tokens=20),
        )
        response = dict(kind="model_response", output=["PRIVATE"], usage=usage)

        def post(answer, rates=(1, 10, 20)):
            (result,) = quality.posts([request, answer], "fixture", rates)
            self.assertNotIn("PRIVATE", str(result))
            return result

        self.assertEqual(post(response)["cost"], 0.000765)
        self.assertEqual(post(response)["reasoning"], 20)
        self.assertIsNone(post(response, None)["cost"])
        self.assertIsNone(
            post(dict(response, usage=dict(usage, prompt_cache_miss_tokens=10)))["cost"]
        )
        conflicting = dict(
            usage, prompt_tokens_details={"cached_tokens": 75}, prompt_cache_hit_tokens=10
        )
        self.assertIsNone(post(dict(response, usage=conflicting))["cost"])
        self.assertFalse(post(dict(response, usageIncomplete=True))["receipt"])
        self.assertFalse(post(dict(response, usage={}))["receipt"])

    def test_only_unassisted_answers_contribute_to_qualified_latency(self):
        got = cell(
            trial(),
            trial(case="aborted", passed=False, elapsedMs=900),
            trial(case="manual", manual=True, elapsedMs=800),
        )
        self.assertEqual(got["qualifiedElapsedP95"], {"n": 1, "ms": 80})
        self.assertEqual(got["elapsedP95"], {"n": 3, "ms": 900})
        self.assertEqual(cell(trial(passed=False))["qualifiedElapsedP95"], {"n": 0, "ms": None})

    def test_cost_includes_failed_manual_unused_and_retries(self):
        got = cell(
            trial(),
            trial(case="b", manual=True),
            trial(
                case="c",
                passed=False,
                posts=[
                    dict(kind="answer", fingerprint="a", cost=0.2),
                    dict(kind="retry", fingerprint="a", cost=0.2),
                    dict(kind="unused-summary", fingerprint="s", cost=0.05),
                ],
            ),
        )
        self.assertEqual((got["qualified"]["passed"], got["qualified"]["n"]), (1, 3))
        self.assertEqual(got["duplicatePosts"], 1)
        self.assertEqual(got["costPerQualified"], "0.65")

    def test_no_success_and_unknown_price_are_not_free(self):
        self.assertIsNone(cell(trial(passed=False))["costPerQualified"])
        got = cell(trial(posts=[dict(fingerprint="p", cost=None)]))
        self.assertEqual(got["missingCosts"], 1)
        self.assertIsNone(got["totalCost"])
        self.assertIsNone(got["costPerQualified"])

    def test_local_failure_stays_in_denominator(self):
        got = cell(trial(), trial(case="failed", passed=False, firstTextMs=None, posts=[]))
        self.assertEqual(got["qualified"]["rate"], 0.5)
        self.assertEqual(got["firstTextP95"]["n"], 1)
        self.assertEqual(got["costPerQualified"], "0.1")

    def test_matched_effort_timeout_and_prices_stay_separate(self):
        got = score.scoreboard(
            [
                trial(),
                trial(product="two", effort="high"),
                trial(product="three", timeoutSeconds=120),
                trial(product="four", currency="USD"),
            ]
        )
        self.assertEqual(len(got["overall"]), 4)
        self.assertFalse(any(x["comparable"] for x in got["overall"]))

    def test_percentile_and_ci(self):
        got = cell(
            *(
                trial(
                    case=str(n),
                    firstTextMs=n if n != 20 else None,
                    elapsedMs=n + 40,
                    correctionKept=n == 1,
                    draftConsistent=None,
                )
                for n in range(1, 21)
            )
        )
        self.assertEqual(got["firstTextP95"], {"n": 19, "ms": 19})
        self.assertEqual(got["elapsedP95"], {"n": 20, "ms": 59})
        self.assertAlmostEqual(got["qualified"]["ci95"][0], 0.838875, places=5)
        self.assertEqual(got["correction"]["rate"], 0.05)
        self.assertIsNone(got["consistency"]["ci95"])

    def test_clustered_delta_does_not_treat_copies_as_tasks(self):
        def difference(a, b):
            rows = [
                trial(case=case, publicPrompt=case, repeat=i + 1, product=p, passed=(p == case))
                for case, n in (("one", a), ("two", b))
                for i in range(n)
                for p in ("one", "two")
            ]
            return score.scoreboard(rows[::-1])["overall"][0]["pairs"][0]["taskDelta"]

        self.assertEqual(difference(1, 0), dict(tasks=1, mean=1, ci95=None))
        two = difference(1, 1)
        self.assertEqual(two, dict(tasks=2, mean=0, ci95=[-1, 1]))
        self.assertEqual(difference(50, 50), two)
        self.assertEqual(difference(50, 1), two)

    def test_clustered_preferences_include_manual_work_and_ties(self):
        rows = [
            trial(
                product=p,
                repeat=i,
                manual=(p == "one" and i == 1),
                publicPrompt="q",
                publicAnswer="37",
            )
            for p in ("one", "two")
            for i in (1, 2)
        ]
        sheet, key = score.blind_sheet(rows)
        votes = [dict(id=x["id"], winner="tie") for x in sheet]
        ratings = score.blind_ratings(rows, key, votes)
        pair = score.scoreboard(rows, ratings)["overall"][0]["pairs"][0]
        self.assertEqual(pair["taskDelta"]["mean"], -0.5)
        self.assertEqual(pair["preferenceByTask"], dict(tasks=1, mean=0, ci95=None))

    def test_equal_panels_rank_by_unassisted_acceptance(self):
        b = score.scoreboard([trial(manual=True), trial(product="two", elapsedMs=900)])["boards"][0]
        self.assertTrue(b["comparable"])
        self.assertEqual(b["rows"][0]["product"], "two")

    def test_defaults_do_not_compare_separate_services(self):
        rows = [trial(track="defaults"), trial(product="two", track="defaults", route="proxy")]
        self.assertFalse(any(b["comparable"] for b in score.scoreboard(rows)["overall"]))

    def test_repeats_pair_on_fault_and_number_not_input_order(self):
        rows = [
            trial(product=product, fault=fault, repeat=i, manual=product == "one" and i == 2)
            for product in ("one", "two")
            for i in (2, 1)
            for fault in ("empty", "limit")
        ]
        report = score.scoreboard(rows[::-1])
        self.assertEqual(len(report["boards"]), 2)
        total = report["overall"][0]
        self.assertTrue(total["comparable"] and total["repeated"])
        pair = total["pairs"][0]["qualified"]
        self.assertEqual((pair["leftWins"], pair["rightWins"], pair["ties"]), (0, 2, 2))
        self.assertIsNotNone(pair["leftShare"]["ci95"])
        self.assertFalse(score.scoreboard(rows[:-1])["overall"][0]["comparable"])
        self.assertFalse(
            score.scoreboard([*rows[:-1], dict(rows[-1], repeat=3)])["overall"][0]["comparable"]
        )
        for bad in [dict(repeat=True), dict(repeat=-1), dict(fault=" ")]:
            with self.assertRaises(ValueError):
                score.scoreboard([trial(**bad)])

    def test_blind_sheet_never_exports_profile_or_audit_fields(self):
        rows = [
            trial(product=p, repeat=i, publicPrompt="Question", publicAnswer=a, private="secret")
            for p, a in [("one", "Alpha"), ("two", "Beta")]
            for i in (1, 2)
        ]
        sheet, key = score.blind_sheet(rows)
        self.assertEqual(len(sheet), 2)
        self.assertTrue(all(set(x) == {"id", "prompt", "A", "B"} for x in sheet))
        votes = [dict(id=x["id"], winner="A" if x["A"] == "Alpha" else "B") for x in sheet]
        ratings = score.blind_ratings(rows, key, votes[::-1])
        pair = score.scoreboard(rows[::-1], ratings)["overall"][0]["pairs"][0]
        self.assertEqual(pair["preference"]["leftWins"], 2)
        self.assertEqual(pair["qualified"]["ties"], 2)
        for bad in (votes[:1], votes * 2, [*votes[:1], dict(votes[1], winner="other")]):
            with self.assertRaises(ValueError):
                score.blind_ratings(rows, key, bad)
        with self.assertRaises(ValueError):
            score.blind_ratings([dict(rows[0], publicAnswer="changed"), *rows[1:]], key, votes)
        for bad in (rows[:1], rows[:-1], [dict(rows[0], publicPrompt="different"), *rows[1:]]):
            with self.assertRaises(ValueError):
                score.blind_sheet(bad)

    def test_missing_case_is_not_a_win(self):
        b = score.scoreboard([trial(), trial(product="two", case="other")])
        self.assertFalse(b["boards"][0]["comparable"])

    def test_matched_and_default_are_separate(self):
        rows = [
            trial(),
            trial(product="two", output=8000),
            trial(product="three", route="other"),
            trial(track="defaults"),
            trial(track="defaults", product="other", output=9000),
        ]
        b = score.scoreboard(rows)["boards"]
        self.assertEqual(len(b), 4)
        self.assertEqual([x["track"] for x in b if x["comparable"]], ["defaults"])

    def test_different_models_and_evidence_never_compete(self):
        rows = [
            trial(),
            trial(product="two", model="other"),
            trial(source="live"),
            trial(product="none", unsupported=True),
        ]
        b = score.scoreboard(rows)
        self.assertEqual(len(b["unsupported"]), 1)
        self.assertEqual(len(b["overall"]), 3)
        self.assertFalse(any(x["comparable"] for x in b["boards"]))

    def test_separate_strata_and_aggregate(self):
        b = score.scoreboard(
            [trial(), trial(language="en"), trial(cache="cold"), trial(length="short")]
        )
        self.assertEqual(len(b["boards"]), 4)
        self.assertEqual(b["overall"][0]["rows"][0]["qualified"]["n"], 4)

    def test_unsupported_case_prevents_full_scope_ranking(self):
        unsupported = trial(case="hard", unsupported=True)
        for key in score.PROFILE[3:]:
            del unsupported[key]
        for track in ("matched", "defaults"):
            with self.subTest(track=track):
                got = score.scoreboard(
                    [
                        trial(case="easy", track=track),
                        trial(case="easy", product="two", track=track),
                        dict(unsupported, track=track),
                    ]
                )
                self.assertFalse(got["boards"][0]["comparable"])
                self.assertFalse(got["overall"][0]["comparable"])
                self.assertEqual([x["case"] for x in got["unsupported"]], ["hard"])

    def test_duplicate_support_claim_rejected_for_exact_profile(self):
        supported = trial()
        unsupported = dict(supported, unsupported=True)
        for rows in ([supported, unsupported], [unsupported, supported]):
            with self.assertRaisesRegex(ValueError, "duplicate trial"):
                score.scoreboard(rows)

    def test_bad_input(self):
        for rows in (
            [trial(), trial()],
            [trial(passed="no")],
            [trial(unsupported="no")],
            [trial(elapsedMs=-1)],
            [trial(posts=[])],
            [trial(posts=[dict(fingerprint="a", cost=float("nan"))])],
        ):
            with self.assertRaises(ValueError):
                score.scoreboard(rows)


class Arena(unittest.TestCase):
    def setUp(self):
        reference = {k: trial()[k] for k in arena.SETTINGS}
        self.pins = {
            p: dict(version="fixed-1", matched=reference, defaults="not measured")
            for p in arena.PRODUCTS
        }
        self.pins["opencode"]["matched"] = dict(reference, output=128)
        self.pins["grok-build"]["matched"] = "other gateway"
        self.pins["codex"]["matched"] = "not connected"
        self.pins["codex"]["defaults"] = dict(reference, route="separate")
        self.plan = arena.freeze(self.pins, "live")
        answers = {t["case"]: t["expected"] for t in self.plan["tasks"]}
        self.rows = [
            dict(
                row,
                publicAnswer=answers[row["case"]],
                status="succeeded",
                manual=False,
                firstTextMs=2,
                elapsedMs=5,
                posts=[
                    dict(
                        fingerprint="a",
                        cost=None,
                        cap=row["output"],
                        input=99,
                        cached=30,
                        receipt=True,
                        output=10,
                        reportedModelHash="a" * 64,
                    )
                ],
            )
            for row in arena.roster(self.plan)
        ]

    def test_unavailable_and_defaults_are_not_losses(self):
        report, matched = arena.evaluate(self.plan, self.rows)
        self.assertEqual({r["product"] for r in matched}, {"deepseek-harness", "neverd"})
        self.assertEqual({r["track"] for r in matched}, {"matched"})
        self.assertEqual(len(report["comparison"]["overall"][0]["pairs"]), 1)
        arms = {(r["product"], r["track"]): r for r in report["coverage"]}
        self.assertNotIn("metrics", arms["grok-build", "matched"])
        self.assertNotIn("metrics", arms["opencode", "matched"])
        self.assertEqual(arms["codex", "defaults"]["metrics"]["qualified"]["n"], 12)
        self.assertEqual(set(report["offlineOnly"]), {"rain", "snow"})
        self.assertFalse(any(r["fault"] != "none" for r in matched))

    def test_failure_wrong_success_and_assistance_are_not_dropped(self):
        self.rows[0].update(publicAnswer="bad", passed=True)
        self.rows[1].update(status="timeout", posts=[], publicAnswer="", firstTextMs=None)
        self.rows[2].update(manual=True)
        report, matched = arena.evaluate(self.plan, self.rows)
        arm = report["coverage"][0]
        self.assertEqual(arm["metrics"]["qualified"]["n"], 12)
        self.assertEqual(arm["metrics"]["qualified"]["passed"], 9)
        self.assertEqual(arm["metrics"]["falseSuccess"]["passed"], 1)
        self.assertEqual(arm["manual"], 1)
        self.assertIsNone(arm["metrics"]["totalCost"])
        self.assertEqual(report["comparisonBlocked"], "incomplete-accounting")
        self.assertFalse(matched or report["comparison"])
        # Only a known pre-send failure permits a zero-cost observation.
        self.rows[1].update(status="not_sent")
        report, matched = arena.evaluate(self.plan, self.rows)
        self.assertEqual(len(matched), 24)
        self.assertEqual(report["comparison"]["overall"][0]["pairs"][0]["taskDelta"]["mean"], 0.25)

    def test_incomplete_product_never_contests_a_smaller_panel(self):
        for drop in (0, 13):
            report, matched = arena.evaluate(self.plan, self.rows[:drop] + self.rows[drop + 1 :])
            self.assertFalse(matched or report["comparison"])
            self.assertTrue(any(r["state"] == "incomplete" for r in report["coverage"]))

    def test_trial_cannot_change_pins_or_repeat_identity(self):
        for option in (
            dict(version="unpinned"),
            dict(route="another"),
            dict(output=123),
            dict(planDigest="unused"),
            dict(taskDigest="a" * 64),
            dict(repeat=True),
            dict(publicPrompt="other"),
            dict(track="defaults"),
        ):
            with self.assertRaises(ValueError):
                arena.evaluate(self.plan, [dict(self.rows[0], **option)])
        with self.assertRaises(ValueError):
            arena.evaluate(self.plan, [*self.rows, self.rows[1]])
        del self.pins["opencode"]
        with self.assertRaises(ValueError):
            arena.freeze(self.pins, "mock")

    def test_live_revision_conflicts_and_unverified_success_block_review(self):
        for key in (None, "f" * 64):
            self.rows[0]["posts"][0].update(reportedModelHash=key, receipt=False)
            report, matched = arena.evaluate(self.plan, self.rows)
            self.assertFalse(matched or report["comparison"])

    def test_budget_evidence_is_not_imputed_from_pins(self):
        for missing in (
            ("cap",),
            ("output",),
            ("cap", "output"),
            ("receipt",),
            ("reportedModelHash",),
        ):
            post = self.rows[0]["posts"][0].copy()
            for key in missing:
                del post[key]
            report, matched = arena.evaluate(
                self.plan, [dict(self.rows[0], posts=[post]), *self.rows[1:]]
            )
            self.assertFalse(matched or report["comparison"])
            arm = report["coverage"][0]
            self.assertEqual(arm["metrics"]["qualified"]["n"], 12)
            self.assertTrue(arm["evidenceGaps"])
            self.assertEqual(
                arm["evidence"],
                "budget-verified" if "reportedModelHash" in missing else "descriptive",
            )

    def test_missing_failure_receipt_does_not_shrink_the_denominator(self):
        self.rows[0].update(
            status="timeout",
            publicAnswer="",
            firstTextMs=None,
            posts=[dict(fingerprint="x", cost=None, receipt=False, failed=True)],
        )
        report, matched = arena.evaluate(self.plan, self.rows)
        self.assertFalse(matched or report["comparison"])
        metrics = report["coverage"][0]["metrics"]
        self.assertEqual(metrics["qualified"]["n"], 12)
        self.assertEqual(metrics["qualified"]["passed"], 11)
        self.assertEqual(metrics["missingUsage"], 1)
        self.assertIsNone(metrics["wastedTokens"])

    def test_live_scoreboard_and_blind_review_share_the_import_guard(self):
        _, rows = arena.evaluate(self.plan, self.rows)
        self.assertTrue(score.scoreboard(rows)["overall"][0]["comparable"])
        for bad in (dict(failed=True), dict(reportedModelChanged=True), dict(receipt=False)):
            trial = dict(rows[0], posts=[dict(rows[0]["posts"][0], **bad)])
            trials = [trial, *rows[1:]]
            self.assertFalse(score.scoreboard(trials)["overall"][0]["comparable"])
            with self.assertRaises(ValueError):
                score.blind_sheet(trials)

    def test_cache_strata_come_from_receipts_not_run_order(self):
        self.rows[0]["posts"][0]["cached"] = 0
        self.rows[1]["posts"][0].pop("cached")
        self.rows[2]["posts"][0].update(receipt=False)
        report, _ = arena.evaluate(self.plan, self.rows)
        observed = report["coverage"][0]["observedCache"]
        self.assertEqual(
            {k: v["qualified"]["n"] for k, v in observed.items()},
            {"cold": 1, "hit": 9, "unknown": 2},
        )


class DialogueReceipts(unittest.TestCase):
    def observation(self, **changes):
        check = dict(kind="answer", expected="1" * 64, actual="1" * 64, sourceValid=True)
        post = dict(kind="answer", fingerprint="f", input=10, output=5, cost=None, cap=128,
                    reportedModelHash="d" * 64, receipt=True, limited=False, providerStop="completed")
        step = dict(action="ask", status="succeeded", observed=True, answer="a", posts=1,
                    historyChecks=[check.copy()])
        row = trial(
            suite=score.MULTILINGUAL, source="live", planDigest="1" * 64, output=128,
            script=[dict(action="ask", prompt="x"), dict(action="reopen", prompt="y")],
            trace=[step, dict(step, action="reopen", historyChecks=[check])],
            posts=[post.copy(), dict(post, **changes)], status="succeeded", passed=True,
        )
        return row

    def check_score(self, row, qualified, gap=None):
        # Even a direct scoreboard import must not accept a claimed pass.
        board = score.scoreboard([row])["overall"][0]
        self.assertEqual(board["rows"][0]["qualified"]["passed"], qualified)
        self.assertEqual(board["rows"][0]["firstAttempt"]["passed"], qualified)
        if gap:
            self.assertIn(gap, board["evidenceGaps"])
        else:
            self.assertEqual(board["evidenceGaps"], [])
        self.assertTrue(row["passed"])

    def test_terminal_evidence_is_per_step(self):
        self.check_score(self.observation(), 1)
        for index in (0, 1):
            for change in (
                dict(limited=True, providerStop="max_output_tokens"),
                dict(limited=False, providerStop="length"),
                dict(limited=True, providerStop="completed"),
                dict(kind="continuation"),
            ):
                row = self.observation()
                row["posts"][index].update(change)
                self.check_score(row, 0, "invalid-delivery")
        row = self.observation()
        del row["posts"][-1]["providerStop"]
        self.check_score(row, 0, "unverified-delivery")

    def test_history_mismatch_and_absence_are_distinct(self):
        row = self.observation()
        row["trace"][0]["historyChecks"][0]["actual"] = "2" * 64
        self.check_score(row, 0, "history-mismatch")
        row["trace"][0].pop("historyChecks")
        self.check_score(row, 0, "unverified-history")

    def test_organizer_preserves_answer_without_qualifying_a_wrong_history(self):
        import ChatPanelTests as panel

        pin = dict(matched=dict(model="test", route="https://example.org", context=12288,
                                output=128, timeoutSeconds=45, effort="auto"),
                   version="fixture", defaults="not measured")
        plan = panel.plan_for(pin)
        plan = arena.freeze(plan["products"], "live", plan["suite"], draw=plan["draw"])
        slot = next(s for s in arena.roster(plan) if s["family"] == "assistant")
        sample = panel.sample(slot, ["02193485"] * 2)
        proof = self.observation()
        for result, step, post in zip(sample["trace"], proof["trace"], sample["posts"]):
            result["historyChecks"] = step["historyChecks"]
            post.update(limited=False, providerStop="completed")
        sample["trace"][0]["historyChecks"][0]["sourceValid"] = False
        _, cells = arena.qualify(plan, [sample])
        row = cells[arena.identifier(sample)]
        self.assertTrue(row["answerCorrect"])
        self.assertFalse(row["passed"])
        metrics = arena.holdout.dialogue_metrics([row])
        self.assertEqual(metrics["history"]["passed"], 0)
        self.assertEqual(metrics["correct"]["passed"], 1)
        self.assertEqual(metrics["verifiedDelivery"]["passed"], 1)

    def test_verified_continuation_and_rejected_boundary(self):
        row = self.observation(limited=True, providerStop="max_output_tokens")
        step = row["trace"][-1]
        for i in (2, 3):
            step["posts"] = i
            row["posts"].append(dict(row["posts"][0], kind="continuation", fingerprint=str(i)))
            step["historyChecks"].append(dict(step["historyChecks"][0], kind="continuation"))
            if i == 3:
                self.check_score(row, 0, "invalid-delivery")
                row["posts"][-2]["boundaryRetry"] = 2
            self.check_score(row, 1)
        row["posts"][-1]["fingerprint"] = "2"
        self.check_score(row, 0, "invalid-delivery")


class LiveAttemptJournal(unittest.TestCase):
    def setUp(self):
        root = TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.path = Path(root.name) / "samples.jsonl"
        self.ledger = Path(str(self.path) + ".attempts.jsonl")
        patcher = patch.object(quality.signal, "alarm", create=True)
        self.alarm = patcher.start()
        self.addCleanup(patcher.stop)

    @staticmethod
    def read(path):
        return [json.loads(line) for line in path.read_bytes().splitlines()]

    def test_final_timeout_is_not_a_score_or_retry(self):
        with self.path.open("x") as stream:
            with quality.attempt(stream, "first", 150) as save:
                self.assertEqual(self.read(self.ledger)[0]["state"], "started")
                save(dict(passed=True))
            with self.assertRaises(TimeoutError), quality.attempt(stream, "last", 240):
                raise TimeoutError("private message")
        first, last = self.read(self.path)
        self.assertEqual(first, dict(passed=True))
        self.assertEqual(last["case"], "last")
        self.assertEqual(last["dispatch"], "unknown")
        self.assertEqual(last["status"], "timeout")
        self.assertIsNone(last["cost"])
        self.assertFalse(last["passed"])
        self.assertNotIn("private", self.path.read_text() + self.ledger.read_text())
        self.assertEqual([r["state"] for r in self.read(self.ledger)],
                         ["started", "settled", "started", "interrupted_unknown"])
        self.assertEqual([c.args[0] for c in self.alarm.call_args_list], [150, 0, 240, 0])
        with self.assertRaisesRegex(ValueError, "interrupted campaign"):
            score.scoreboard([last])

    def test_known_dispatch_survives_torn_receipt(self):
        import ChatPanelTests as panel

        model = dict(panel.MODEL, credentialId="private")

        def prepare(c):
            c.state = dict(modelSettings=model)

        with (
            self.path.open("x") as stream,
            patch.object(quality.TextChat, "open", prepare),
            patch.object(quality.TextChat, "invoke", return_value=True),
            self.assertRaises(TimeoutError),
            quality.attempt(stream, "last", 240),
            quality.project(None, model, "morph", 128, None, window=16384) as c,
        ):
            c.book.mkdir(exist_ok=True)
            (c.book / "usage-receipts.jsonl").write_bytes(
                b'{"post":1,"model":"private"}\n{"settled":1,"complete":true}\n'
                b'{"post":2}\n{"settled":'
            )
            raise TimeoutError()
        marker, = self.read(self.path)
        self.assertEqual(marker["dispatch"], "posted")
        self.assertEqual((marker["observedPosts"], marker["completeReceipts"]), (2, 1))
        self.assertEqual([r["state"] for r in self.read(self.ledger)],
                         ["started", "dispatched", "interrupted_unknown"])
        self.assertNotIn("private", self.path.read_text() + self.ledger.read_text())

    def test_credential_deadline_precedes_first_submission(self):
        import ChatPanelTests as panel

        model = dict(panel.MODEL, credentialId="private")
        with (
            self.path.open("x") as stream,
            patch.object(quality.TextChat, "open", side_effect=TimeoutError()),
            self.assertRaises(TimeoutError),
            quality.attempt(stream, "first", 150),
            quality.project(None, model, "morph", 128, None),
        ):
            self.fail("unexpected submission")
        marker, = self.read(self.path)
        self.assertEqual(marker["state"], "not_sent")
        self.assertNotIn("posts", marker)

    def test_unmatched_start_and_no_overwrite(self):
        # An abrupt process exit may leave no final sample. Never truncate
        # the old journal or enter another attempt on that path.
        with self.path.open("x") as stream:
            with self.assertRaises(SystemExit), quality.attempt(stream, "first", 150):
                raise SystemExit(1)
            with self.assertRaises(FileExistsError), quality.attempt(stream, "second", 150):
                self.fail("journal reused")
        self.assertEqual(self.read(self.path), [])
        start, = self.read(self.ledger)
        self.assertEqual(start["state"], "started")


if __name__ == "__main__":
    unittest.main()
