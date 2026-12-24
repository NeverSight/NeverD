#!/usr/bin/env python3
"""Public text only, with loopback receipts. No saved configuration is read."""

import json
import math
from pathlib import Path
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatReplay as replay  # noqa: E402
import ChatCalibration as calibration  # noqa: E402
import ChatScore as score  # noqa: E402


def rates():
    for protocol in replay.PROTOCOLS:
        plan = [replay.protocol_reply(protocol, s) for s in ("A", "B", "C")]
        with replay.case(
            f"rate_schedule_{protocol}",
            plan,
            protocol=protocol,
            model=replay.chat_model(protocol),
        ) as c:
            for s in ("A", "B", "C"):
                c.ask(s)
            (file,) = c.book.rglob("usage-receipts.jsonl")
            entries = list(map(json.loads, file.read_bytes().splitlines()))
            stamps = [
                "2001-01-01T07:59:59.999Z",
                "2001-01-01T08:00:00Z",
                "2001-01-01T09:00:00Z",
            ]
            for item in entries:
                if "post" in item:
                    item["utc"] = stamps[item["post"] - 1]
            file.write_text("".join(json.dumps(row) + "\n" for row in entries))
            route = c.invoke("usageReport", False, {})["active"]["route"]
            a = dict(
                route=route,
                revision="off",
                until=stamps[1],
                hit=1,
                miss=2,
                output=3,
                cacheWrite=5,
                **{"from": "2001-01-01T00:00:00Z"},
            )
            b = dict(a, revision="peak", until=stamps[2], **{"from": stamps[1], "hit": 2})

            def quote(*items):
                return c.invoke("usageReport", False, dict(version=2, rates=items))

            result = quote(b, a)
            assert [r.get("priceRevision") for r in result["posts"]] == [
                "off",
                "peak",
                None,
            ]
            assert result["session"]["unknown"] == 1 and result["session"]["priced"] == 2
            for row, hit in zip(result["posts"], (1, 2)):
                expected = hit * row["hit"] + 2 * row["miss"] + 3 * row["output"]
                expected += 5 * row.get("cacheWrite", 0)
                assert math.isclose(expected / 1e6, row["lowerUSD"])
            assert quote(dict(a, route="other"))["session"]["unknown"] == 3
            assert quote(a, dict(b, **{"from": stamps[0]})) == {"invalidTariff": True}
            for change in (
                dict(hit=-1),
                dict(cacheWrite="nan"),
                dict(revision=""),
                dict(until=stamps[0][:-1]),
                dict(until=a["from"]),
            ):
                assert quote(dict(a, **change)) == {"invalidTariff": True}
            if protocol == "messages":
                del a["cacheWrite"]
                assert quote(a, b)["session"]["unknown"] == 2


def schedule():
    for protocol in replay.PROTOCOLS:
        for mode in ("off", "steady", "ready", "failed", "side", "reopen"):
            side = mode == "side"

            def reply(text, tokens=112):
                return replay.protocol_reply(protocol, text, tokens=tokens)

            plan = [
                reply("Green valley. " * 800, 18000),
                reply("Blue lake. " * 800, 19000 if mode == "steady" else 35000),
            ]
            active = mode in ("ready", "failed", "side")
            if active:
                plan.append((401, "unauthorized") if mode == "failed" else reply(replay.SUMMARY))
                if mode == "failed":
                    plan.append(reply(replay.SUMMARY))
                plan.append(reply("Restored"))
            with replay.case(
                f"schedule_{protocol}_{mode}",
                plan,
                protocol=protocol,
                model=replay.chat_model(protocol),
                adaptive_test=mode != "off",
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.ask("First", side)
                assert len(c.requests) == 1
                if mode == "reopen":
                    c.reopen()
                # A synthetic reading pause; no host deadline is extended.
                time.sleep(0.25)
                c.ask("Second", side)
                c.invoke("previewNextContext", side)
                decision = c.context(side).get("previewForecast", {})
                assert bool(decision.get("due")) == active, (decision, c.context(side))
                if not active:
                    assert not c.context(side).get("backgroundSummary")
                    continue
                if mode != "failed":
                    assert not c.manage("prepare", side)
                c.wait_summary("failed" if mode == "failed" else "ready", side)
                assert c.invoke("compactSession", side)
                c.idle(side)
                assert c.ask("What now?", side)["text"] == "Restored"
                totals = c.context(side)["previewTotals"]
                assert totals["count"] == 1 and totals["used"] == int(mode != "failed")
                assert totals["failed"] == int(mode == "failed")


def record(name):
    assert name not in replay.passed
    replay.passed.add(name)
    print("RUN", name)


def calibration_tests():
    for protocol in replay.PROTOCOLS:
        for name, body in [
            ("plain", "只是一段文字。"),
            ("json", '[{"a":1}]'),
            ("table", "1,X\n2,Z"),
            ("multiline", "[x\na"),
        ]:
            wire = [
                dict(role="system", content="x" * 1024),
                dict(role="user", content=[dict(type="text", text=body)]),
            ]
            key = "input" if protocol == "responses" else "messages"
            assert calibration.structure({key: wire}) == name
            record(f"budget_layout_{protocol}_{name}")

        def sample(key, error=10, reduced=False):
            data = dict(
                fullHash=f"{key:064x}",
                fullEstimate=110,
                trigger=101,
                window=200,
                reserved=80,
                envelope=20,
                reduced=reduced,
            )
            return dict(
                estimatedInput=110,
                input=110 - error,
                coldContext=data,
                reportedModelHash="a" * 64,
                receipt=True,
                providerStop="done",
                textShape="latin",
                structure="plain",
            )

        def row(*posts):
            return dict(
                posts=posts,
                source="mock",
                version="v",
                route="local",
                protocol=protocol,
                model="a",
            )

        a, b, c = sample(1), sample(2, 20), sample(3, 30)
        cut = sample(1, reduced=True)
        overflow = dict(sample(4), contextExceeded=True, receipt=False)
        result = calibration.report([row(a, b, c, cut, overflow)])["buckets"][0]
        assert result["reservePairs"] == 1 and result["fitBeforeReductionRate"] == 1
        assert result["earlyClipRate"] == 1 and result["overflowRate"] == 0.2
        assert result["calibration"] == dict(
            controls=3, biasTokens=20, rawMAE=20, leaveOneOutMAE=10
        )
        record(f"budget_holdout_{protocol}")
        for key, value in [("model", "b"), ("route", "other"), ("version", "next")]:
            buckets = calibration.report([row(a), dict(row(cut), **{key: value})])["buckets"]
            assert len(buckets) == 2 and all(not d["reservePairs"] for d in buckets)
        r = calibration.report([row(a, dict(cut, reportedModelHash="c" * 64))])
        assert len(r["buckets"]) == 2 and not any(b["paired"] for b in r["buckets"])
        r = calibration.report([row(a, a, cut, dict(a, reportedModelChanged=True))])
        assert r["unversioned"] == 1 and r["buckets"][0]["calibration"]["biasTokens"] is None
        assert r["buckets"][0]["earlyClipRate"] is None
        record(f"budget_no_pooling_{protocol}")


def economics():
    def trial(kind, cost, correct, receipt=True):
        post = dict(
            fingerprint=kind,
            kind=kind,
            cost=cost,
            receipt=receipt,
            input=100,
            cached=80,
            output=50,
            reasoning=10,
        )
        return dict(
            passed=correct,
            manual=False,
            posts=[post],
            elapsedMs=250,
            firstTextMs=150,
            correctionKept=None,
            draftConsistent=None,
        )

    good = trial("prepared-summary", 2, True)
    failed = trial("failed-summary", 5, False)
    rows = [good, failed, trial("unused-summary", 3, False)]
    report = score.measure(rows)
    assert report["costPerQualified"] == "10" and report["discardedSummaryCost"] == "8"
    assert report["previewHit"]["rate"] == 1 / 3 and report["firstTextP95"] == dict(n=3, ms=150)
    assert report["pricedPostCoverage"] == 1 and report["discardedSummaryPosts"] == 2
    record("budget_denominator")
    for receipt in (True, False):
        result = score.measure([good, trial("unused-summary", None, False, receipt)])
        assert result["costPerQualified"] is None and result["discardedSummaryCost"] is None
        assert result["missingPrices"] == int(receipt) and result["missingUsage"] == int(
            not receipt
        )
        assert result["pricedPostCoverage"] == 0.5
        record(f"budget_unknown_{receipt}")
    assert score.measure([failed])["costPerQualified"] is None
    assert score.measure([dict(good, status="timeout", passed=False)])["pricedPostCoverage"] is None
    record("budget_unsettled")


def main():
    replay.args = type("Args", (), {"cli": Path(sys.argv[1]).resolve()})
    replay.passed = set()
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        replay.server = server
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            schedule()
            rates()
        finally:
            server.shutdown()
    calibration_tests()
    economics()
    print("PASS", len(replay.passed))


if __name__ == "__main__":
    main()
