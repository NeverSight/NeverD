#!/usr/bin/env python3
"""Public, tool-free manual selection and receipt checks. Live only by explicit opt-in."""

import hashlib
import json
import math
from pathlib import Path
import signal
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDeepSeek as deepseek  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatReplay as replay  # noqa: E402
import ChatStudies as studies  # noqa: E402

FOCUS = "🪁 Horaires — المواعيد — 时刻表"
LONG = ("The sky is blue. " * 650).strip()


def selection(c, side, passage):
    preview = c.invoke("previewNextContext", side)
    first = preview["sources"][0]
    assert first["role"] == "user" and first["kind"] == "full"
    assert all("pinKey" not in s for s in preview["sources"] if s["role"] == "assistant")
    return dict(
        revision=preview["revision"],
        session=preview["session"],
        focus=FOCUS,
        pins={first["pinKey"]: passage},
    )


def quote(c, side=False, **changes):
    active = c.invoke("usageReport", side, {})["active"]
    tariff = {"route": active["route"], "from": "2000-01-01", "hit": 1, "miss": 2, "output": 3}
    return c.invoke("usageReport", side, dict(tariff, **changes))


def manual():
    for side in (False, True):
        for i, (language, text) in enumerate(deepseek.REVISIONS.items()):
            p = replay.PROTOCOLS[i % len(replay.PROTOCOLS)]
            plan = [replay.protocol_reply(p, s) for s in ("OK", replay.SUMMARY, "Again")]
            with replay.case(
                f"selected_{language}_{side}", plan, protocol=p, model=replay.chat_model(p)
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                original = LONG + "🪁 " + text + "\n" + LONG
                c.ask(original, side)
                options = selection(c, side, text)
                assert c.invoke("compactSelected", side, options)
                c.idle(side)
                assert c.context(side)["compactions"] == 1
                body = c.requests[1]
                assert FOCUS in str(body)
                assert FOCUS not in str(body.get("instructions", body.get("system", "")))
                for message in body.get("messages", []):
                    if message["role"] != "user":
                        assert FOCUS not in str(message)
                c.reopen()
                preview = c.invoke("previewNextContext", side)
                item = preview["sources"][0]
                assert item["kind"] == "excerpt" and "pinKey" not in item
                assert (c.side_rows if side else c.rows)[0]["text"] == original
                assert not c.invoke("compactSelected", side, options)
                c.ask("Again?", side)
                body = c.requests[-1]
                assert text in str(body) and LONG not in str(body) and FOCUS not in str(body)
                report = quote(c, side)
                assert [r["phase"] for r in report["posts"]] == ["answer", "summary", "answer"]
                assert len(report["turns"]) == 3 and report["session"]["requests"] == 3
                assert report["session"]["input"] == 336 and report["session"]["hit"] == 270
                assert report["session"]["unknown"] == (3 if p == "messages" else 0)
                if p == "messages":
                    assert report["session"]["cacheWrite"] == 6
                assert text not in str(report) and FOCUS not in str(report)
                if side:
                    assert not quote(c)["posts"]
                c.reopen()
                assert quote(c, side) == report

        for kind in (
            "stale",
            "invented",
            "assistant",
            "limit",
            "oversize",
            "confirm",
            "wrong_chat",
        ):
            with replay.case(f"pin_reject_{kind}_{side}", [replay.chat("OK")]) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.ask(LONG, side)
                options = selection(c, side, LONG)
                if kind == "stale":
                    options["revision"] = "old"
                if kind == "invented":
                    options["pins"] = dict.fromkeys(options["pins"], "not present")
                if kind == "assistant":
                    options["pins"] = {(c.side_rows if side else c.rows)[1]["id"]: "OK"}
                if kind == "limit":
                    options["focus"] = "x" * (
                        c.invoke("previewNextContext", side)["focusLimit"] + 1
                    )
                if kind == "confirm":
                    options["confirm"] = "old-run"
                if kind == "wrong_chat":
                    options["session"] = "another"
                path = next(c.book.rglob("context.json"))
                saved = path.read_bytes()
                accepted = c.invoke("compactSelected", side, options)
                c.idle(side)
                assert bool(accepted) == (kind == "oversize")
                assert path.read_bytes() == saved and len(c.requests) == 1

        with replay.case(
            f"focus_not_prepared_{side}",
            [replay.chat(LONG), replay.chat(replay.SUMMARY), replay.chat(replay.SUMMARY)],
        ) as c:
            if side:
                assert c.invoke("createSideChat")
            c.ask("Keep April.", side)
            assert c.manage("prepare", side)
            c.wait_summary("ready", side)
            options = selection(c, side, "Keep April.")
            assert c.invoke("compactSelected", side, options)
            c.idle(side)
            assert c.context(side)["compactions"] == 1
            assert FOCUS not in str(c.requests[1]) and FOCUS in str(c.requests[2])
            assert c.invoke("previewNextContext", side)["sources"][0]["kind"] == "request"
            assert quote(c, side)["posts"][1]["purpose"] == "background"

        with replay.case(f"keep_deferred_{side}", ["timed", replay.chat(replay.SUMMARY)]) as c:
            if side:
                assert c.invoke("createSideChat")
            c.submit(replay.QUESTION, side)
            assert c.manage("defer", side)
            c.idle(side)
            options = selection(c, side, replay.QUESTION)
            assert not c.invoke("compactSelected", side, options)
            options["confirm"] = c.context(side)["run"]["id"]
            assert c.invoke("compactSelected", side, options)
            c.idle(side)
            assert FOCUS in str(c.requests[-1]) and c.context(side)["compactions"] == 1

        plan = [replay.chat("OK") for _ in range(3)] + [replay.chat(replay.SUMMARY)]
        with replay.case(f"keep_order_{side}", plan) as c:
            if side:
                assert c.invoke("createSideChat")
            c.ask(LONG + "The booth opens at 09:10.", side)
            c.ask(LONG + "Now 09:25.", side)
            c.ask("Last question.", side)
            view = c.invoke("previewNextContext", side)
            options = selection(c, side, "09:10")
            options["pins"][view["sources"][2]["pinKey"]] = "09:25"
            assert c.invoke("compactSelected", side, options)
            c.idle(side)
            c.reopen()
            groups = json.loads(next(c.book.rglob("context.json")).read_bytes())["groups"]
            assert [g["prompt"] for g in groups] == ["09:10", "09:25", "Last question."]
            assert not groups[-1].get("requestOnly")

        with replay.case(
            f"focus_only_{side}", [replay.chat(LONG), replay.chat(replay.SUMMARY)]
        ) as c:
            if side:
                assert c.invoke("createSideChat")
            c.ask("Remember this.", side)
            options = selection(c, side, "Remember")
            options["pins"] = {}
            assert c.invoke("compactSelected", side, options)
            c.idle(side)
            assert FOCUS in str(c.requests[1]) and c.context(side)["compactions"] == 1

        with replay.case(
            f"keep_on_failure_{side}", [replay.chat(LONG), (401, "unauthorized")]
        ) as c:
            if side:
                assert c.invoke("createSideChat")
            c.ask("Remember this.", side)
            options = selection(c, side, "Remember")
            assert c.invoke("compactSelected", side, options)
            c.idle(side)
            assert c.invoke("previewNextContext", side)["revision"] == options["revision"]
            assert quote(c, side)["posts"][-1]["status"] == "failed"


def accounting():
    for kind in ("normal", "absent", "conflict", "missing", "legacy", "corrupt", "switch"):
        reply = replay.chat("Done")
        if kind == "absent":
            del reply["usage"]
        elif kind == "conflict":
            reply["usage"]["prompt_tokens_details"] = {"cached_tokens": 19}
        elif kind == "missing":
            del reply["usage"]["prompt_cache_hit_tokens"]
            del reply["usage"]["prompt_cache_miss_tokens"]
        with replay.case("ledger_" + kind, [reply]) as c:
            row = c.ask("A private example")
            report = c.invoke("usageReport", False, {})
            assert report["session"]["unknown"] == 1
            assert "lowerUSD" not in report["session"]
            assert "A private example" not in str(report) and "credential" not in str(report)
            assert report["turns"][0]["run"] == row["runId"]
            assert report["posts"][0]["status"] == "completed"
            if kind == "legacy":
                next(c.book.rglob("usage-receipts.jsonl")).unlink()
                report = quote(c)
                assert report["session"]["unassigned"] == report["session"]["unknown"] == 1
                assert not report["posts"]
                continue
            if kind == "corrupt":
                path = next(c.book.rglob("usage-receipts.jsonl"))
                path.write_bytes(path.read_bytes() * 2)
                assert c.invoke("usageReport", False, {}) == {"unavailable": True}
                continue
            if kind == "switch":
                settings = dict(c.state["modelSettings"], model="deepseek-v4-pro")
                assert c.invoke("updateModelSettings", settings, "", False, "")
            summary = quote(c)["session"]
            assert summary["unknown"] == int(kind != "normal")
            if kind in ("absent", "switch"):
                assert "lowerUSD" not in summary
            elif kind in ("missing", "conflict"):
                assert "hit" not in summary and "miss" not in summary
                assert math.isclose(summary["lowerUSD"], 202e-6)
                assert not quote(c, hit=2)["session"]["unknown"]
            else:
                assert summary["hit"] == 90 and summary["miss"] == 22
                assert math.isclose(summary["lowerUSD"], 224e-6)
                assert quote(c, **{"from": "2999-01-01"})["session"]["unknown"] == 1
                for change in ({"hit": -1}, {"route": "stale"}, {"output": "nan"}, {"from": ""}):
                    assert quote(c, **change) == {"invalidTariff": True}

    with replay.case("ledger_retry", [(503, "1"), replay.chat("Fine")]) as c:
        c.ask()
        report = quote(c)
        assert len(report["turns"]) == 1 and report["turns"][0]["unknown"] == 1
        assert [r["phase"] for r in report["posts"]] == ["answer", "retry"]
        assert math.isclose(report["session"]["lowerUSD"], 224e-6)
    with replay.case("ledger_cancel", [replay.chat(LONG), "slow_summary"]) as c:
        c.ask()
        assert c.manage("prepare")
        deadline = time.monotonic() + 5
        while len(c.requests) < 2:
            assert time.monotonic() < deadline
            time.sleep(0.01)
        assert c.manage("cancel")
        while not c.usage.get("previewTotals", {}).get("cancelled"):
            c.read()
        report = quote(c)
        assert report["posts"][-1]["purpose"] == "background"
        assert report["posts"][-1]["status"] == "cancelled"
        assert report["session"]["unknown"] == 1
        assert len(report["turns"]) == 1


def run(args, model, server=None, output=None):
    if server:
        replay.args, replay.server, replay.passed = args, server, set()
        manual()
        accounting()
        print("PASS", len(replay.passed))
        return 0
    signal.alarm(240)
    with live.project(args.cli.resolve(), model, "morph", 1024, None) as c:
        c.ask(live.STORY * 100 + live.UPDATE + " Reply only OK.")
        options = selection(c, False, live.UPDATE)
        options["focus"] = "保留公园的最新名称。"
        live.check(c.invoke("compactSelected", False, options))
        c.idle()
        c.reopen()
        kept = c.invoke("previewNextContext", False)["sources"][0]["kind"] == "excerpt"
        answer = c.ask(live.QUESTION)["text"].strip()
        report = c.invoke("usageReport", False, {})
        totals = c.usage["sessionTotals"]
        checks = dict(
            retained=kept,
            answer=answer == live.MARK,
            receipt=all(
                totals.get(k) == report["session"].get(k) for k in ("input", "output", "requests")
            ),
            summary=any(row["phase"] == "summary" for row in report["posts"]),
            unpriced=report["session"]["unknown"] == totals["requests"],
        )
        print(
            json.dumps(
                dict(
                    version=hashlib.sha256(args.cli.read_bytes()).hexdigest(),
                    checks=checks,
                    usage=totals,
                )
            ),
            file=output,
            flush=True,
        )
        signal.alarm(0)
        return 0 if all(checks.values()) else 1


if __name__ == "__main__":
    sys.exit(studies.main(run, __doc__))
