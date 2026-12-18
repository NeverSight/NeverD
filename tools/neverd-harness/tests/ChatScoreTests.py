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
                got = score.scoreboard([
                    trial(case="easy", track=track),
                    trial(case="easy", product="two", track=track),
                    dict(unsupported, track=track),
                ])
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
