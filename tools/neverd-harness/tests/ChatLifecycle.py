#!/usr/bin/env python3
"""Public synthetic chat only. No stored profile, remote service, or workspace."""

import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena
import ChatHoldout as holdout
import ChatLive as live
import ChatReplay as replay
import PeerWork
from ChatRetention import LONG
import ChatScore as score
import ChatStudies as studies


def cold_prose():
    # Only full requests within the unmodified hard reserve may defer an
    # excerpt. The language of the final question is not a sizing input.
    for protocol in replay.PROTOCOLS:
        for shape, body, keep in (
            ("mixed", "海边风平浪静。 A quiet train passes the station. ", True),
            ("unicode", "小船停在绿色的桥下，远处有一座灯塔。", True),
            ("latin", "When the tide recedes the shells dry in the sun. ", True),
            ("numeric", "9138470991234, ", False),
            ("structured", '{"a":[234, 456],"b":"a+b"}', False),
            ("compact", "XQ4JdzPOW1=", False),
            ("hard", "The path climbs slowly up the hill. ", False),
        ):
            size = 43000 if shape == "hard" else 28800
            answer = body * (size // len(body.encode()))
            with replay.case(
                f"cold_prose_{protocol}_{shape}",
                [replay.protocol_reply(protocol, "OK")],
                protocol=protocol,
                model=replay.chat_model(protocol),
                outputTokens=512,
                contextTokens=12288,
                policy_test="control",
            ) as c:
                assert c.invoke("updateToolAccess", "chat-only")
                c.book = c.book.resolve()
                path = live.seed(c, [("A", answer), ("B", "2"), ("C", "3")])
                original = json.loads(path.read_bytes())
                for i, group in enumerate(original["groups"]):
                    group["runId"] = f"seed-{i}"
                path.write_text(json.dumps(original), encoding="utf-8")
                assert c.ask("还记得吗？")["text"] == "OK"
                wire = json.dumps(c.requests[0], ensure_ascii=False)
                assert ("middle omitted" not in wire) == keep
                assert (answer in str(c.requests[0])) == keep
                assert json.loads(path.read_bytes())["groups"][0]["answer"] == answer
                assert (
                    any(e["kind"] == "context_prose_preflight" for e in c.events())
                    == keep
                )


def cold_sources():
    # Same prefix and suffix, but a different value inside an old reply.
    # A locally safe wire must carry the original, including on continuation.
    for protocol in replay.PROTOCOLS:
        for kind in ("table", "array", "hard"):
            for value in ("π-043", "μ-972"):
                line = "Pond,302384\n"
                unique = "Lake," + value
                if kind == "array":
                    block = '{"k":3,"v":"Cloud"},' * 580
                    answer = "[" + block + json.dumps([value], ensure_ascii=False) + "," + block + "0]"
                else:
                    rows = line * (1850 if kind == "hard" else 1200)
                    answer = rows + unique + "\n" + rows
                plan = [
                    replay.protocol_reply(protocol, "A. ", limited=True),
                    replay.protocol_reply(protocol, "B."),
                ]
                with replay.case(
                    f"cold_source_{protocol}_{kind}_{value[-3:]}",
                    plan,
                    protocol=protocol,
                    model=replay.chat_model(protocol),
                    outputTokens=128,
                    contextTokens=12288,
                ) as c:
                    assert c.invoke("updateToolAccess", "chat-only")
                    c.book = c.book.resolve()
                    path = live.seed(c, [("A", answer), ("B", "2"), ("C", "3")])
                    original = json.loads(path.read_bytes())
                    for i, group in enumerate(original["groups"]):
                        group["runId"] = f"source-{i}"
                    path.write_text(json.dumps(original), encoding="utf-8")
                    c.reopen()
                    assert c.ask("What was the value?")["text"] == "A. B."
                    assert len(c.requests) == 2
                    for wire in c.requests:
                        assert wire.get("max_output_tokens", wire.get("max_tokens")) == 128
                        items = wire.get("input", wire.get("messages"))
                        assert not wire.get("tools")
                        assert json.dumps(wire, ensure_ascii=False).count(value) == 1
                        projected = [m["content"] for m in items if m["role"] == "assistant"][0]
                        if kind == "hard":
                            assert unique in projected and "middle omitted" in projected
                            assert len(projected) < len(answer)
                        else:
                            assert projected == answer
                    assert json.loads(path.read_bytes())["groups"][0]["answer"] == answer


def protections():
    for side in (False, True):
        for protocol in replay.PROTOCOLS:

            def reply(text, tokens=112):
                return replay.protocol_reply(protocol, text, tokens=tokens)

            name = f"protected_{protocol}_{side}"
            source = "🪁 09:25 — 終点 西口"
            for mode in ("undo", "edit", "compact", "stale"):
                plan = [reply("OK")]
                if mode == "compact":
                    plan += [reply(replay.SUMMARY), reply("Seen")]
                with replay.case(
                    f"{name}_{mode}",
                    plan,
                    protocol=protocol,
                    model=replay.chat_model(protocol),
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    c.ask(LONG + source + LONG, side)
                    view = c.invoke("previewNextContext", side)
                    key = view["sources"][0]["id"]

                    def mark(view, text):
                        return c.invoke(
                            "setContextProtection",
                            side,
                            dict(
                                session=view["session"],
                                revision=view["revision"],
                                id=key,
                                text=text,
                            ),
                        )

                    if mode == "stale":
                        assert not mark(dict(view, session="other"), source)
                        assert not mark(view, "invented")
                        continue
                    assert mark(view, source)
                    assert not mark(view, "")
                    assert len(c.requests) == 1
                    c.reopen()
                    updated = c.invoke("previewNextContext", side)
                    assert updated["sources"][0]["protectedText"] == source
                    if mode == "compact":
                        assert c.invoke("compactSession", side)
                        c.idle(side)
                        c.reopen()
                        updated = c.invoke("previewNextContext", side)
                        assert updated["sources"][0]["protectedText"] == source
                        assert updated["sources"][0]["kind"] == "excerpt"
                        c.ask("Again", side)
                        wire = json.dumps(c.requests[-1], ensure_ascii=False)
                        assert source in wire and LONG not in wire
                        updated = c.invoke("previewNextContext", side)
                    if mode == "edit":
                        assert c.invoke("editMessage", key, "Other", side)
                    else:
                        assert mark(updated, "")
                    c.reopen()
                    assert (
                        "protectedText"
                        not in c.invoke("previewNextContext", side)["sources"][0]
                    )


def repeated():
    # A selected passage has to remain historical user data on two capacity
    # handoffs. Neither the summary text nor a transcript search can supply it.
    passage = "岸辺 Ω / 09:25 🪁"
    for protocol in replay.PROTOCOLS:
        for side in (False, True):
            replies = [
                replay.protocol_reply(protocol, text, tokens=cost)
                for text, cost in (
                    ("OK", 9500),
                    (replay.SUMMARY, 112),
                    ("One", 9500),
                    (replay.SUMMARY, 112),
                    ("Two", 112),
                )
            ]
            with replay.case(
                f"protection_twice_{protocol}_{side}",
                replies,
                protocol=protocol,
                model=replay.chat_model(protocol),
                contextTokens=12288,
                outputTokens=1024,
                policy_test="control",
            ) as c:
                if side:
                    assert c.invoke("createSideChat")
                c.ask(LONG[:7800] + passage + LONG[:7800], side)
                view = c.invoke("previewNextContext", side)
                identity = view["sources"][0]["id"]
                assert c.invoke(
                    "setContextProtection",
                    side,
                    dict(
                        session=view["session"],
                        revision=view["revision"],
                        id=identity,
                        text=passage,
                    ),
                )
                for index in (1, 2):
                    c.reopen()
                    row = c.ask(LONG[:5400] + f" Stage {index}.", side)
                    assert row["text"] == ("One", "Two")[index - 1]
                    assert c.context(side)["compactions"] == index
                    wire = c.requests[-1]
                    turns = wire.get("input", wire.get("messages"))
                    assert [m["role"] for m in turns if passage in str(m)] == ["user"]
                    assert LONG not in str(turns)
                    source = c.invoke("previewNextContext", side)["sources"][0]
                    assert (
                        source["id"] == identity and source["protectedText"] == passage
                    )
                if not side:
                    assert c.invoke("createSideChat")
                    assert not any(
                        "protectedText" in m
                        for m in c.invoke("previewNextContext", True)["sources"]
                    )
                    assert (
                        c.invoke("previewNextContext", False)["sources"][0][
                            "protectedText"
                        ]
                        == passage
                    )
                preview = c.invoke("previewBranch", identity, side)
                assert c.invoke("rewindSession", identity, side, preview["revision"])
                c.reopen()
                assert not any(
                    "protectedText" in m
                    for m in c.invoke("previewNextContext", side)["sources"]
                )


def reject(name, check):
    print("RUN", "lifecycle_guard_" + name, flush=True)
    try:
        check()
    except ValueError:
        return
    raise AssertionError(name)


def panel(cli, model, server):
    # Only NeverD is executed. Different products below are mock scoring
    # slots, never actual observations of those products.
    model = dict(
        model, contextTokens=live.WINDOW, outputTokens=1024, timeoutSeconds=live.TIMEOUT
    )
    pin = arena.profile(cli, model, defaults=True)
    pins = {
        k: dict(pin, defaults=dict(pin["defaults"], route=k, model=k))
        for k in arena.PRODUCTS
    }
    pins["neverd"] = pin
    plan = arena.freeze(pins, "mock", holdout.BLIND, draw="5e" * 16)
    assert len(plan["tasks"]) == len({t["language"] for t in plan["tasks"]}) == 11
    another = arena.freeze(pins, "mock", holdout.BLIND, draw="73" * 16)
    assert not {t["taskDigest"] for t in plan["tasks"]} & {
        t["taskDigest"] for t in another["tasks"]
    }
    own = list(arena.record(plan, cli, model, server))
    assert len(own) == 44
    source = {(r["case"], r["track"], r["repeat"]): r for r in own}
    samples = [
        dict(source[(r["case"], r["track"], r["repeat"])], **r)
        for r in arena.roster(plan)
    ]
    assert len(samples) == 220
    posted = next(r for r in samples if r["track"] == "matched" and r["repeat"] == 1)
    posted.update(
        manual=True, rescues=2, returnVisit=dict(delayMs=86400000, elapsedMs=341)
    )
    rates = dict(
        planDigest=plan["digest"],
        usdPerMillion={
            k: {track: [1, 2, 4] for track in arena.TRACKS} for k in arena.PRODUCTS
        },
    )
    defaults = []
    report, matched = arena.evaluate(plan, samples, tariffs=rates, defaults=defaults)
    assert len(defaults) == len(matched) == 110
    assert all(p["cost"] is None for r in samples for p in r["posts"])
    for board, rows in (("comparison", matched), ("defaultExperience", defaults)):
        print("RUN", f"lifecycle_v6_{board}", flush=True)
        full = report[board]["overall"][0]
        assert len(full["rows"]) == 5 and len(full["pairs"]) == 10
        assert all(p["firstAttemptByTask"]["tasks"] == 11 for p in full["pairs"])
        assert all(r["firstAttempt"]["n"] == 11 for r in full["rows"])
        assert all(r["costPerQualified"] is not None for r in full["rows"])
        if board == "comparison":
            last = full["rows"][-1]
            assert last["rescues"] == 2 and last["firstAttempt"]["passed"] == 10
            assert last["qualified"]["passed"] == 21 and last["nextDayP95"]["ms"] == 341
        else:
            assert all(r["nextDayP95"]["ms"] is None for r in full["rows"])
        sheet, key = score.blind_sheet(rows)
        assert len(sheet) == 220
        assert all(set(q) == {"id", "prompt", "A", "B"} for q in sheet)
        votes = [dict(id=x["id"], winner="tie") for x in sheet]
        assert len(score.blind_ratings(rows[::-1], key, votes)) == 220
        reject("votes_" + board, lambda: score.blind_ratings(rows, key, votes[:-1]))

    reject("retest", lambda: arena.qualify(plan, [*samples, samples[0]]))
    reject(
        "early_return",
        lambda: arena.qualify(
            plan, [dict(posted, returnVisit=dict(delayMs=1, elapsedMs=2))]
        ),
    )
    reject("tariff", lambda: arena.qualify(plan, samples, dict(rates, planDigest="x")))
    reject("foreign", lambda: arena.qualify(another, samples))
    reject("rescue", lambda: arena.qualify(plan, [dict(posted, rescues=0)]))
    reject(
        "edits", lambda: arena.qualify(dict(plan, tasks=plan["tasks"][:-1]), samples)
    )
    for track in arena.TRACKS:
        print("RUN", "lifecycle_missing_" + track, flush=True)
        target = next(r for r in samples if r["track"] == track)
        partial = [row for row in samples if row is not target]
        result, approved = arena.evaluate(plan, partial)
        if track == "matched":
            assert not approved and not result["comparison"]
        else:
            assert not result["defaultExperience"]


def run(args, model, server=None, output=None):
    assert server is not None
    replay.args, replay.server, replay.passed = args, server, set()
    PeerWork.check()
    cold_prose()
    cold_sources()
    protections()
    repeated()
    panel(args.cli.resolve(), model, server)
    print("PASS lifecycle")


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Loopback only; pass --self-test")
    sys.exit(studies.main(run, __doc__))
