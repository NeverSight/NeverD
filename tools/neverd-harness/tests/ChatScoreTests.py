#!/usr/bin/env python3
"""Accounting and comparability are tested separately from the loopback CLI."""

from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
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
        endpoint = quality.route(model, "morph")

        def make(name):
            cap, last = quality.budget(name)
            post = dict(
                kind="answer",
                receipt=True,
                input=22,
                output=13,
                cap=cap,
                cost=None,
                reportedModelHash=None,
                thinkingOff=False,
                reasoningEvidence="unknown",
            )
            attempts = [post]
            if last:
                attempts.append(dict(post, kind="continuation", thinkingOff=True))
            return trial(
                case=name,
                posts=attempts,
                context=quality.WINDOW,
                timeoutSeconds=quality.TIMEOUT,
                source="live",
                model=model["model"],
                protocol="responses",
                route=endpoint,
                output=cap,
                status="succeeded",
                summaryWaitMs=10,
                verificationMs=15,
            )

        def gate(rows):
            return quality.release_gate(rows, model, "morph")

        rows = [make(name) for name in quality.CASES]
        report = gate(rows)
        self.assertTrue(report["passed"])
        self.assertIsNone(report["cacheHitRate"])
        self.assertEqual(report["missingReportedModel"], report["posts"])
        self.assertEqual(report["thinkingOffEvidence"], dict(positive=0, zero=0, unknown=3))
        self.assertFalse(gate(rows[:-1])["passed"])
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
        ):
            replacement = make(quality.JOINT)
            replacement["posts"][-1].update(bad)
            self.assertFalse(gate([*rows[:-1], replacement])["passed"], bad)
        rows[0]["posts"][0]["reportedModelHash"] = "a" * 64
        rows[-1]["posts"][0]["reportedModelHash"] = "b" * 64
        self.assertFalse(gate(rows)["checks"]["stableReportedModel"])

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


if __name__ == "__main__":
    unittest.main()
