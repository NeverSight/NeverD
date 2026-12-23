#!/usr/bin/env python3
"""Offline DeepSeek policy checks or a separate, opt-in Morph first-answer comparison."""

import json
import re
import signal
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatAutomatic as automatic
import ChatCompaction as quality
import ChatDelivery as delivery
import ChatDiagnostics as diagnostics
import ChatLive as live
import ChatReplay as replay
from ChatScoreTests import campaign
import ChatStudies as studies


def recovery(side, mode):
    plan = [
        replay.chat("The wind", "length", native=True),
        replay.chat(" returns.", native=True),
        replay.chat("Ready.", native=True),
    ]
    with replay.case(f"ds_draft_{side}_{mode}", plan) as c:
        if side:
            assert c.invoke("createSideChat")
        assert not c.invoke("previewPublicDraft", side)
        question = "私のメモ\n/compact\nكلمة"
        c.ask(question, side)
        c.reopen()
        original = c.side_id if side else c.state["activeProject"]["sessionId"]
        assert (c.side if side else c.state)["contextUsage"]["textOnlyHistory"]
        snapshot = c.invoke("previewPublicDraft", side)
        assert "fixture-private" not in str(snapshot)
        q, a = snapshot["choices"]
        assert snapshot["total"] == 2
        assert q["quote"] == "> 私のメモ\n> /compact\n> كلمة"
        assert a["quote"] == "> The wind returns."
        assert {q["role"], a["role"]} == {"user", "assistant"}
        ids = [a["id"], q["id"]]
        if mode == "answer":
            ids.pop()
        if mode == "question":
            ids.pop(0)
        selected = dict(revision=snapshot["revision"], ids=ids)
        confirm = "createPublicDraft"
        assert not c.invoke(confirm, not side, selected)
        for bad in ([], [a["id"]] * 2, ["absent"], [42], [a["id"], "absent"]):
            assert not c.invoke(confirm, side, dict(selected, ids=bad))
        assert not c.invoke(confirm, side, dict(selected, revision=""))
        assert not c.invoke(confirm, side, dict(selected, text="/compact"))
        if mode == "stale":
            c.ask("Another turn", side)
            assert not c.invoke(confirm, side, selected)
            assert len(c.side_rows if side else c.rows) == 4
            return
        assert c.invoke(confirm, side, selected)
        assert not c.invoke(confirm, side, selected)
        c.reopen()
        target = c.side if side else c.state
        expect = "\n\n".join(item["quote"] for item in (q, a) if item["id"] in ids)
        assert target["draft"] == expect
        assert not target.get("pendingInputs") and not target.get("draftContext")
        assert not target["contextUsage"].get("textOnlyHistory")
        assert not (c.side_rows if side else c.rows)
        assert len(c.requests) == 2
        c.ask("Fresh question", side)
        assert "私のメモ" not in str(c.last) and "The wind" not in str(c.last)
        assert "fixture-private" not in str(c.last)
        assert bool(c.requests[0].get("tools")) == bool(c.requests[-1].get("tools"))
        if side:
            assert c.invoke("selectSideChat", original)
        else:
            assert c.invoke("selectSession", c.state["activeId"], original)
        assert (c.side if side else c.state)["contextUsage"]["textOnlyHistory"]
        assert (c.side_rows if side else c.rows)[-1]["text"] == "The wind returns."


def omission(protocol, kind, mixed):
    # Empty reasoning window, then a second cut after a space. The candidate
    # is correct but neither the draft nor the suffix can decide membership.
    _, question, target, _ = next(x for x in delivery.catalog() if x[0] == kind)
    prefix, suffix = target[:192], target[192:]

    class Plan(list):
        def __getitem__(self, i):
            if i < 2:
                return replay.length_stop(protocol, prefix if i else "")
            if i == 2:
                return diagnostics.split_reply(protocol, suffix)
            cue = diagnostics.continuation_cue()
            receipt = re.search(r"\[exception-[0-9a-f]{8}\]", cue)[0]
            return diagnostics.split_reply(protocol, receipt + suffix if mixed else receipt)

    with replay.case(
        f"ds_gap_{protocol}_{kind}_{mixed}",
        Plan([None] * 4),
        protocol=protocol,
        model=replay.chat_model(protocol),
        outputTokens=128,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        delivery.verify(
            c,
            False,
            question,
            prefix if mixed else target,
            "interrupted" if mixed else "succeeded",
            None if mixed else "unverified",
        )
        assert len(c.requests) == 4
        last = c.requests[-1]
        turns = replay.public_turns(last.get("messages", last.get("input")))
        assert turns[0] == ("user", question)
        assert not any(role == "assistant" for role, _ in turns)
        cue = turns[-1][1]
        assert prefix not in cue and suffix not in cue and prefix[-8:] in cue
        if mixed:
            assert target not in c.export(False)


def savings(protocol):
    # A high provider count alone is not evidence a tiny history can shrink.
    plan = [
        replay.protocol_reply(protocol, "OK", tokens=49500),
        replay.protocol_reply(protocol, "Ready"),
    ]
    with replay.case(
        f"ds_floor_{protocol}", plan, protocol=protocol, model=replay.chat_model(protocol)
    ) as c:
        c.ask("Σ")
        c.ask("β")
        assert "Σ" in json.dumps(c.requests[-1], ensure_ascii=False)
        assert not any(e["kind"] == "context_summary_request" for e in c.events())
        (skip,) = [e for e in c.events() if e["kind"] == "context_compaction_skipped"]
        assert skip["reason"] == "no_savings"


def scope_cases():
    for spec in live.capabilities():
        rows = campaign(spec)
        (profile,) = [p for p in live.capabilities(rows) if p["evidenceScope"]]
        scope = profile["evidenceScope"]
        build = scope["build"]
        key = f"ds_scope_{profile['protocol']}_{profile['model']}"
        print("RUN", key, flush=True)
        assert live.matches_scope(rows, scope, build)
        assert not live.matches_scope(rows, scope, "f" * 64)
        assert not live.matches_scope(rows[:-1], scope, build)
        for field, value in (
            ("contract", "prior"),
            ("protocol", "other"),
            ("endpoint", profile["endpoint"] + "/proxy"),
            ("alias", "new"),
            ("context", scope["context"] - 1),
            ("effort", "other"),
            ("tools", True),
            ("tools", 0),
            ("revision", "9" * 64),
            ("outputCaps", {}),
        ):
            assert not live.matches_scope(rows, dict(scope, **{field: value}), build)
        rows[0]["posts"][0]["reportedModelHash"] = "9" * 64
        assert not live.matches_scope(rows, scope, build)
        replay.passed.add(key)


def comparison(protocol, arm):
    # Same public questions, answers, receipts and model limits across all
    # three arms. Only a loopback fixture can select the pre-pair control.
    note = "泊まる宿は月。"
    answer = "AMBER-842"
    plan = [
        replay.protocol_reply(protocol, answer, tokens=800),
        replay.protocol_reply(protocol, "Spring. " * 11500, tokens=22000),
        replay.protocol_reply(protocol, "Autumn. " * 6100, tokens=49500),
        replay.protocol_reply(protocol, replay.SUMMARY),
        replay.protocol_reply(protocol, answer),
    ]
    with replay.case(
        f"ds_cut_{protocol}_{arm}",
        plan,
        protocol=protocol,
        model=replay.chat_model(protocol),
        policy_test=arm,
    ) as c:
        c.ask(note)
        c.ask("Print the spring story.")
        c.ask("Read the autumn story.")
        if arm == "prepare":
            assert c.manage("prepare")
            c.wait_summary("ready")
        result, _, first, events = live.ask(c, "Kennung?")
        body = c.requests[-1]
        turns = replay.public_turns(body.get("messages", body.get("input")))
        assert sum(note in text for _, text in turns) == 1
        assert sum(answer in text for _, text in turns) == int(arm != "requests-only"), (
            protocol,
            arm,
        )
        (commit,) = [e for e in events if e["kind"] == "context_compacted"]
        assert commit["prepared"] == (arm == "prepare")
        assert commit["beforeEstimate"] > commit["afterEstimate"]
        totals = c.usage["sessionTotals"]
        assert first is not None and result["text"] == answer
        assert not totals["unknown"] and totals["requests"] == len(plan)
        assert totals["input"] == 800 + 22000 + 49500 + 2 * 112
        print("COST", arm, totals["requests"], totals["input"] + totals["output"], first)


def transfer(protocol, dropped):
    old, new = live.OLD_NAME, live.MARK
    first = json.dumps(dict(json.loads(replay.SUMMARY), facts=[old, old]))
    final = json.dumps(dict(json.loads(replay.SUMMARY), facts=[new] if dropped else [old, new]))
    prompt = live.STORY * 145 + "\n" + live.QUESTION
    plan = [
        replay.protocol_reply(protocol, "OK", tokens=8500),
        replay.protocol_reply(protocol, first),
        replay.protocol_reply(protocol, final),
        replay.protocol_reply(protocol, new),
    ]
    with replay.case(
        f"ds_transfer_{protocol}_{dropped}",
        plan,
        protocol=protocol,
        model=replay.chat_model(protocol),
        contextTokens=live.WINDOW,
        outputTokens=1024,
        policy_test="control",
    ) as c:
        c.ask(automatic.WARM)
        result, _, _, events = live.ask(c, prompt)
        saved = json.loads(next(c.book.rglob("context.json")).read_bytes())["checkpoint"]
        observation = quality.observe(events, saved, prompt, result, new, old, new)
        assert observation["link"] == "verified"
        trace = observation["transfer"]
        assert trace["status"] == "verified", trace
        a, b = trace["segments"]
        assert a["offset"] == 0 and a["end"] == b["offset"]
        assert a["outgoing"] == b["incoming"] == "previous"
        assert b["outgoing"] == ("current" if dropped else "both")
        assert b["facts"]["carried"] == int(not dropped)
        assert b["facts"]["dropped"] == int(dropped)
        assert all(value not in str(observation) for value in (new, old, "fixture-private"))
        assert observation["estimatedInputSaved"] > 0
        (commit,) = [e for e in events if e["kind"] == "context_compacted"]
        prefix = events[: events.index(commit)]
        for field in ("offset", "end", "replaces", "result", "facts", "sourceCharacters"):
            changed = [dict(e) for e in prefix]
            last = [e for e in changed if e["kind"] == "context_summary_accepted"][-1]
            last[field] = 0
            assert quality.segment_trace(changed, commit, old, new)["status"] == "mismatch"


def first_answers(cli, model, server, output):
    # This is not part of either release campaign. A loopback endpoint
    # exercises delivery and accounting only, not Morph's effort switch.
    cases = [
        ("sequence", dict(format="json", range={"from": 7, "to": 4}), "降順で。", "[7,6,5,4]"),
        (
            "reasoning",
            dict(format="json", schema={"type": "integer"}),
            "How many integers from 1 to 1000 inclusive are divisible by exactly one of 6 and 10? Only the integer.",
            "200",
        ),
    ]
    rows = []
    for i, (name, spec, text, expected) in enumerate(cases):
        for arm in ("auto", "high") if not i else ("high", "auto"):
            label = f"ds_first_{name}_{arm}"
            if server:
                print("RUN", label, flush=True)
                server.requests, server.times = [], []
                server.plan = [replay.protocol_reply("responses", expected)]
            else:
                signal.alarm(180)
            profile = dict(model, reasoningEffort="" if arm == "auto" else arm)
            with live.project(cli, profile, "morph", 128, server, effort_judge=False) as c:
                reply, _, first, events = live.ask(c, delivery.declare(spec, text))
                totals = c.usage["sessionTotals"]
                posts = live.posts(events, c.model, None, "responses")
                assert posts and all(p["cap"] == 128 for p in posts)
                assert totals["requests"] == len(posts)
                correct = (
                    reply["status"] == "succeeded"
                    and reply["turnUsage"].get("delivery") == "verified"
                    and json.loads(reply["text"]) == json.loads(expected)
                )
                versions = live.score.reported_models(posts)
                stable = len(versions) == 1 and all(
                    p.get("reportedModelHash") and not p.get("reportedModelChanged") for p in posts
                )
                row = dict(
                    case=name,
                    arm=arm,
                    correct=correct,
                    firstTextMs=first,
                    requests=len(posts),
                    requestedEffort=posts[0]["requestedEffort"],
                    tokens=None if totals["unknown"] else totals["input"] + totals["output"],
                    revision=versions[0] if stable else None,
                    source="mock" if server else "live",
                )
                if output:
                    print(json.dumps(row), file=output, flush=True)
                    signal.alarm(0)
                if server:
                    assert correct and first is not None and row["tokens"] == 142
                    assert not posts[0]["thinkingOff"]  # untrusted loopback
                    replay.passed.add(label)
                rows.append(row)
    comparable = len({r["revision"] for r in rows}) == 1 and bool(rows[0]["revision"])
    for arm in ("auto", "high"):
        group = [r for r in rows if r["arm"] == arm]
        correct = sum(r["correct"] for r in group)
        measured = all(r["tokens"] is not None for r in group)
        print(
            json.dumps(
                dict(
                    arm=arm,
                    comparable=comparable,
                    correct=correct,
                    reasoningCorrect=group[-1]["correct"],
                    requests=sum(r["requests"] for r in group),
                    firstTextMs=[r["firstTextMs"] for r in group],
                    tokensPerCorrect=sum(r["tokens"] for r in group) / correct
                    if measured and correct
                    else None,
                )
            )
        )


def run(args, model, server=None, output=None):
    if server is None:
        return first_answers(args.cli.resolve(), model, server, output)
    replay.args, replay.server, replay.passed = args, server, set()
    for side in (False, True):
        for mode in ("question", "answer", "both", "stale"):
            recovery(side, mode)
    for protocol in replay.PROTOCOLS:
        savings(protocol)
        for kind in ("exclude_one", "exclude_zh"):
            for mixed in (False, True):
                omission(protocol, kind, mixed)
    for protocol in replay.PROTOCOLS:
        for dropped in (False, True):
            transfer(protocol, dropped)
    scope_cases()
    for protocol in replay.PROTOCOLS:
        for arm in ("pairs", "prepare", "requests-only"):
            comparison(protocol, arm)
    first_answers(args.cli.resolve(), model, server, output)
    assert len(replay.passed) == 52
    print("PASS policy", len(replay.passed))


if __name__ == "__main__":
    sys.exit(studies.main(run, __doc__))
