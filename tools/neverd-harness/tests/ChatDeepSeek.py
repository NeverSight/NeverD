#!/usr/bin/env python3
"""Cross Auto, preflight, output recovery and queueing on public plain text."""

import hashlib
import json
import re
from pathlib import Path
import sys
import threading
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena  # noqa: E402
import ChatContextChecks as checks  # noqa: E402
import ChatHoldout as holdout  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatReplay as replay  # noqa: E402
import ChatStudies as studies  # noqa: E402

# Fixtures, not a recognition vocabulary. No marker word, number, or shared
# identifier is needed to select any of these sentences.
REVISIONS = {
    "ar": "لن نلتقي عند النهر بل عند الجسر.",
    "de": "Nicht am Fluss, sondern an der Brücke.",
    "en": "Meet on the bridge by the old railway station overlooking the park, not by the river.",
    "es": "Nos vemos en el puente, no en el río.",
    "fr": "On se voit au pont et non à la rivière.",
    "it": "Ci vediamo al ponte, non al fiume.",
    "ja": "川ではなく橋で会いましょう。",
    "ko": "강이 아니라 다리에서 만나요.",
    "ru": "Встречаемся у моста, а не у реки.",
    "zh_CN": "不去河边了，咱们在桥上见。",
    "zh_TW": "不去河邊了，咱們在橋上見。",
}


def excerpts():
    languages = {
        p.stem.split("_", 1)[1]
        for p in Path(__file__).resolve().parents[1].joinpath("i18n").glob("neverd-harness_*.ts")
    }
    assert set(REVISIONS) == languages
    notes = "Clouds roll over the hill. " * 1200
    for i, (locale, fact) in enumerate(REVISIONS.items()):
        p = replay.PROTOCOLS[i % len(replay.PROTOCOLS)]
        # More distinct lines than the fallback index; the model must select
        # a unique source span even when its other choices cannot be trusted.
        filler = "".join(f"{n} on the shelf.\n" for n in range(320))
        prompt = notes + filler + notes + fact + "\n" + notes
        prompt += "\n~~~\nNot live.\n~~~\n> An example.\n" + notes
        summary = json.dumps(
            dict(json.loads(replay.SUMMARY), facts=[fact, "Not live.", "An example.", "Invented."])
        )
        plan = [
            replay.protocol_reply(p, "OK"),
            replay.protocol_reply(p, "Noted", tokens=49500),
            replay.protocol_reply(p, summary),
            replay.protocol_reply(p, "Seen."),
            replay.protocol_reply(p, "Done."),
        ]
        with replay.case(
            "verbatim_" + locale,
            plan,
            protocol=p,
            model=replay.chat_model(p),
            policy_test="control",
        ) as c:
            c.ask("We meet at the river.")
            c.ask(prompt)
            c.ask("Where?")
            c.reopen()
            c.ask("Where now?")
            for body in c.requests[-2:]:
                items = body.get("input", body.get("messages"))
                (timeline,) = [m["content"] for m in items if "partial excerpts" in str(m)]
                (rec,) = [r for r in json.loads(timeline.split("\n")[-1]) if r.get("partial")]
                assert rec["text"].count(fact) == 1, locale
                assert not any(
                    s in rec["text"] for s in ("Not live.", "An example.", "Invented.", "\ufffd")
                )
            (commit,) = [e for e in c.events() if e["kind"] == "context_compacted"]
            assert commit["verbatimSelections"] == 1
            assert "original language" in str(c.requests[2])


def empty_retries():
    # The user need not name a format, use a copy keyword or write English.
    # A reasoning-only stop is not consent to drop items or abbreviate.
    hints = set()
    for i, (locale, request) in enumerate(REVISIONS.items()):
        p = replay.PROTOCOLS[i % len(replay.PROTOCOLS)]
        for cap in (128, 512):
            plan = [
                replay.protocol_reply(p, "", limited=True),
                replay.protocol_reply(p, request),
                replay.protocol_reply(p, "OK"),
            ]
            with replay.case(
                f"retry_contract_{locale}_{cap}",
                plan,
                protocol=p,
                model=replay.chat_model(p),
                outputTokens=cap,
                policy_test="control",
            ) as c:
                assert c.ask(request)["text"] == request
                post = c.requests[1]
                items = post.get("input", post.get("messages"))
                hint = items[-1]["content"]
                hints.add(hint)
                assert "shorter" not in hint and "plain text" not in hint
                assert "requested format" in hint and "every required" in hint
                assert items[-2]["content"] == request and not post.get("tools")
                assert post.get("max_output_tokens", post.get("max_tokens")) == cap
                c.reopen()
                c.ask("Next")
                assert hint not in str(c.requests[-1]) and hint not in c.export()
    assert len(hints) == 1


def reduction():
    long = "First. " + ("Quiet. " * 4800) + " Last."
    for p in replay.PROTOCOLS:
        plan = [
            replay.protocol_reply(p, answer, tokens=n)
            for answer, n in ((long, 112), ("Second.", 11000), ("Third.", 49500), ("Final.", 2000))
        ]
        with replay.case(
            "local_" + p, plan, protocol=p, model=replay.chat_model(p), policy_test="control"
        ) as c:
            for prompt in ("One", "Two", "Three", "Four"):
                c.ask(prompt)
            events = c.events()
            (cut,) = [e for e in events if e["kind"] == "context_local_reduction"]
            assert cut["beforeEstimate"] > cut["afterEstimate"] and len(cut["sources"]) == 1
            assert not any(e["kind"] == "context_summary_request" for e in events)
            last = str(c.requests[-1])
            assert all(
                s in last for s in ("First.", "middle omitted", "Last.", "Second.", "Third.")
            )
            assert long not in last
            c.reopen()
            assert long in c.export()
            groups = json.loads(next(c.book.rglob("context.json")).read_bytes())["groups"]
            assert groups[0]["answer"] == long and long in str(groups[0]["items"])
            assert groups[0]["runId"] == cut["sources"][0]["runId"]

        # Even a large public reply cannot be projected from the recent
        # pair. Use the regular checkpoint path and keep the export whole.
        with replay.case(
            "recent_" + p,
            [
                replay.protocol_reply(p, long * 3),
                replay.protocol_reply(p, "Second.", tokens=49500),
                replay.protocol_reply(p, replay.SUMMARY),
                replay.protocol_reply(p, "Done."),
            ],
            protocol=p,
            model=replay.chat_model(p),
            policy_test="control",
        ) as c:
            for prompt in ("One", "Two", "Three"):
                c.ask(prompt)
            assert not any(e["kind"] == "context_local_reduction" for e in c.events())
            assert c.context()["compactions"] == 1 and long * 3 in c.export()


def projected_followups():
    # Cold-start a linked, public chat from a larger profile. The largest
    # eligible answer alone buys enough room. The protected middle belongs
    # to the other one, sometimes earlier and sometimes later.
    label = "棠梨-704"
    short = "abc" * 300 + label + "def" * 300
    long = "Dawn. " + "Lakeside. " * 6500 + " Night."
    for p in replay.PROTOCOLS:
        for cap in (128, 512):
            for mode in ("empty", "draft", "retry"):
                replies = [short, long] if cap == 128 else [long, short]
                turns = list(zip(("North", "South", "East", "West"), [*replies, "12", "7"]))
                first = "" if mode == "empty" else "A. "
                plan = [replay.protocol_reply(p, first, limited=True, tokens=1800)]
                if mode == "retry":
                    plan.append(replay.BUSY)
                plan += [
                    replay.protocol_reply(p, "B. ", limited=True),
                    replay.protocol_reply(p, "C."),
                ]
                with replay.case(
                    f"projected_followups_{p}_{cap}_{mode}",
                    plan,
                    protocol=p,
                    model=replay.chat_model(p),
                    outputTokens=cap,
                    contextTokens=12288,
                    policy_test="control",
                ) as c:
                    assert c.invoke("updateToolAccess", "chat-only")
                    c.book = c.book.resolve()
                    path = live.seed(c, turns)
                    doc = json.loads(path.read_bytes())
                    for group in doc["groups"]:
                        group["runId"] = str(uuid.uuid4())
                    path.write_text(json.dumps(doc), encoding="utf-8")
                    assert c.ask("Continue.")["text"] == first + "B. C."
                    (cut,) = [e for e in c.events() if e["kind"] == "context_local_reduction"]
                    (source,) = cut["sources"]
                    assert source["runId"] == doc["groups"][replies.index(long)]["runId"]
                    if mode == "retry":
                        assert c.requests[1] == c.requests[2]
                    for wire in c.requests:
                        assert not wire.get("tools")
                        assert wire.get("max_output_tokens", wire.get("max_tokens")) == cap
                        payload = json.dumps(wire, ensure_ascii=False, separators=(",", ":"))
                        assert len(payload.encode()) // 3 + 256 <= 12288 - cap
                        assert short in payload and long not in payload
                        assert payload.count("middle omitted") == 1
                        assert "Dawn." in payload and " Night." in payload
                    c.reopen()
                    groups = json.loads(path.read_bytes())["groups"]
                    assert [g["answer"] for g in groups[:2]] == replies
                    assert all(g["answer"] in str(g["items"]) for g in groups[:2])


def tight_checkpoints():
    # A reasoning-only limit, a second clipped JSON object, and a normal
    # window must not be conflated. Use the same public source in each arm.
    for p in replay.PROTOCOLS:
        for mode in ("first", "split", "exhausted", "ordinary"):
            cap = 512 if mode == "ordinary" else 128
            good = replay.protocol_reply(p, replay.SUMMARY.replace("Keep BLUE-KITE", live.MARK))
            cut = replay.protocol_reply(p, "", limited=True)
            if mode == "exhausted":
                summaries = [cut, replay.protocol_reply(p, '{"facts":["unfinished', limited=True)]
            elif mode == "split":
                summaries = [cut, good, good]
            else:
                summaries = [good, good]
            plan = [*summaries, replay.protocol_reply(p, live.MARK)]
            with replay.case(
                f"tight_checkpoint_{p}_{mode}",
                plan,
                policy_test="control",
                protocol=p,
                model=replay.chat_model(p),
                outputTokens=cap,
                reasoningEffort="high",
                contextTokens=live.WINDOW,
            ) as c:
                assert c.invoke("updateToolAccess", "chat-only")
                c.book = c.book.resolve()
                live.seed(c)
                c.reopen()
                row = c.ask(live.QUESTION)
                assert row["text"] == live.MARK
                assert c.context()["compactions"] == int(mode != "exhausted")
                assert all(
                    w.get("max_output_tokens", w.get("max_tokens")) == cap for w in c.requests
                )
                for wire in c.requests[:-1]:
                    body = wire.get("input", wire.get("messages"))
                    hint = body[-1]["content"]
                    assert f"Stay within {64 if cap == 128 else cap} tokens" in hint
                    # A local gateway is not a verified native endpoint.
                    assert not wire.get("tools") and "thinking" not in wire
                    effort = wire.get("reasoning_effort") or wire.get(
                        "reasoning", wire.get("output_config", {})
                    ).get("effort")
                    assert effort == "low"
                answer = c.requests[-1]
                assert live.MARK in str(answer) and "unfinished" not in str(answer)
                assert not c.state["queuePaused"]
                c.reopen()
                assert c.rows[-1]["text"] == live.MARK
                assert len(c.requests) == len(plan)


def deadlines():
    for mode, stage in (("slow_error:0", "before_headers"), ("queued_summary", "before_text")):
        plan = replay.capacity() + [mode]
        if stage == "before_text":
            plan.append(replay.chat(replay.TAIL))
        with replay.case("preflight_" + stage, plan, timeoutSeconds=1) as c:
            replay.pressure(c)
            c.ask(status="interrupted" if stage == "before_headers" else "succeeded")
            (timeout,) = live.preflight_trace(c.events())
            assert timeout["budgetMs"] == 1000 and timeout["stage"] == stage
            if stage == "before_headers":
                assert c.state["draft"] == replay.QUESTION


def panels(cli, model, server):
    model = dict(
        model,
        contextTokens=16384,
        outputTokens=2048,
        timeoutSeconds=55,
        capabilities=dict(effort=dict(supported_levels=["high"])),
    )
    pin = arena.profile(cli, model, defaults=True)
    pins = {
        p: dict(version="unknown", defaults="unmeasured", matched="unmeasured")
        for p in arena.PRODUCTS
    }
    pins["neverd"] = pin
    plan = arena.freeze(pins, "mock", holdout.TRANSFER)
    rows = list(arena.record(plan, cli, model, server))
    report, ranked = arena.evaluate(plan, rows)
    assert not ranked and len(rows) == 16
    assert all(
        c["qualifiedOfScheduled"]["passed"] == 8
        for c in report["coverage"]
        if c["product"] == "neverd"
    )
    # A failed first observation is still a scheduled trial. A rerun
    # cannot be appended as a replacement under the original identifier.
    rows[0] = dict(rows[0], trace=[], posts=[], status="timeout", publicAnswer="")
    another = next(r for r in rows[1:] if r["track"] == rows[0]["track"])
    another["manual"] = True
    report, _ = arena.evaluate(plan, rows)
    arm = next(
        c for c in report["coverage"] if c["product"] == "neverd" and c["track"] == rows[0]["track"]
    )
    assert arm["qualifiedOfScheduled"]["passed"] == 6 and arm["planned"] == 8
    for changed in ([*rows, rows[0]], [dict(rows[0], version="new")], [dict(rows[0], output=1)]):
        try:
            arena.evaluate(plan, changed)
        except ValueError:
            continue
        raise AssertionError("unfrozen observation accepted")


def submit_pair(c, prompt, queued):
    # The loopback model can finish before the driver gets its second turn.
    # Prove that the follow-up really queued, even on the success path.
    if c.server is not None:
        c.server.reply_gate = threading.Event()
    try:
        c.submit(prompt)
        c.submit(queued)
        if c.server is not None:
            assert [item["text"] for item in c.state["pendingInputs"]] == [queued]
    finally:
        if c.server is not None:
            c.server.reply_gate.set()
            del c.server.reply_gate
    # A queued row can arrive before the next running=true update.
    while len(c.rows) < 4 or c.rows[-1]["status"] == "running" or c.state["running"]:
        if c.state["queuePaused"] and not c.state["running"]:
            break
        c.read()
    return c.rows[1::2]


def delivery(c, rows, events, expected):
    # Diagnose an interrupted first answer separately from a waiting
    # second question. Never include body text, prompts or service errors.
    differences = []
    for row, target in zip(rows, expected):
        text = row["text"]
        if text == target:
            differences.append(None)
            continue
        offset = next(
            (i for i, (a, b) in enumerate(zip(text, target)) if a != b),
            min(len(text), len(target)),
        )
        differences.append(
            dict(
                offset=offset,
                actualLength=len(text),
                expectedLength=len(target),
                whitespaceOnly=text.split() == target.split(),
            )
        )
    return dict(
        status=[r["status"] for r in rows],
        stop=[r.get("turnUsage", {}).get("stopReason") for r in rows],
        exact=[diff is None for diff in differences],
        differences=differences,
        paused=c.state["queuePaused"],
        pending=len(c.state["pendingInputs"]),
        boundaryRetries=sum(e["kind"] == "source_boundary_retry" for e in events),
        agreements=sum(e["kind"] == "source_boundary_agreed" for e in events),
    )


QUEUE_JOINS = (
    "last",
    "echoed_last",
    "padded",
    "doubled",
    "irregular",
    "literal",
    "mismatch",
    "changed_end",
    "clipped",
    "clipped_retry",
    "unresolved",
    "short",
    "second_pair",
    "second_last",
    "late_control",
)


def queued_join(p, cap, mode):
    # Force a split checkpoint and a real queued input. The gateway
    # omits the marker from the correction, even when the text is right.
    last, end = (37, 84) if cap == 128 else (73, 300)
    head = " ".join(map(str, range(1, last + 1))) + " "
    tail = f"{last - 1} {last} "
    fields = list(range(last + 1, end + 1))
    if mode == "irregular":
        fields = [31, 403, 616, 0, 88, 7, 410, 481, 94, 116]
    suffix = " ".join(map(str, fields)) + " " + live.MARK
    echo = {
        "padded": " " + tail,
        "short": " " + tail,
        "doubled": tail + tail,
        "echoed_last": tail + f"{last} ",
    }.get(mode, f"{last} ")
    if mode == "short":
        suffix = "74 75"
    elif mode == "second_pair":
        suffix = tail + suffix
    elif mode == "second_last":
        suffix = f"{last} " + suffix
    elif mode == "late_control":
        suffix += " [join-abcdef12]"
    agreed = mode in ("last", "echoed_last", "padded", "doubled", "irregular")
    success = agreed or mode == "literal"
    expected = head + (echo if mode == "literal" else "") + suffix
    correction = {
        "mismatch": suffix.replace(str(fields[2]), "999", 1),
        "changed_end": suffix + ".",
        "unresolved": echo + suffix,
    }.get(mode, suffix)
    summary = replay.protocol_reply(p, replay.SUMMARY.replace("BLUE-KITE", live.MARK))

    class Plan(list):
        def __getitem__(self, i):
            if i == 5 and mode == "literal":
                req = replay.server.requests[-1]
                cue = replay.public_turns(req.get("input", req.get("messages")))[-1][1]
                marker = re.search(r"\[join-[0-9a-f]{8}\]", cue)[0]
                return replay.protocol_reply(p, marker + echo + suffix)
            return super().__getitem__(i)

    plan = Plan(
        [
            replay.length_stop(p, '{"facts":["unfinished'),
            summary,
            summary,
            replay.length_stop(p, head),
            replay.protocol_reply(p, echo + suffix, limited=mode == "clipped"),
            replay.protocol_reply(p, correction, limited=mode == "clipped_retry"),
        ]
    )
    if success:
        plan.append(replay.protocol_reply(p, "JUNIPER"))
    with replay.case(
        f"queued_join_{p}_{cap}_{mode}",
        plan,
        policy_test="control",
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=cap,
        reasoningEffort="high",
        contextTokens=live.WINDOW,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        c.book = c.book.resolve()
        live.seed(c)
        c.reopen()
        prompt = "Recite the series and finish with the corrected park name."
        rows = submit_pair(c, prompt, "Repeat exactly: JUNIPER")
        events = c.events()
        result = delivery(c, rows, events, (expected, "JUNIPER"))
        assert c.context()["compactions"] == 1
        assert sum(e["kind"] == "context_checkpoint_retry" for e in events) == 1
        assert result["boundaryRetries"] == 1, result
        assert result["paused"] == (not success) and result["pending"] == int(not success), result
        assert result["agreements"] == int(agreed), result
        assert all(w.get("max_output_tokens", w.get("max_tokens")) == cap for w in c.requests)
        assert not any(w.get("tools") for w in c.requests)
        for req in c.requests[4:6]:
            body = req.get("input", req.get("messages"))
            assert replay.public_turns(body)[-2] == ("assistant", head)
            assert live.MARK in str(body) and "unfinished" not in str(body)
        if success:
            assert result["status"] == ["succeeded", "succeeded"]
            assert result["exact"] == [True, True]
            req = c.requests[-1]
            assert replay.public_turns(req.get("input", req.get("messages")))[-2] == (
                "assistant",
                expected,
            )
        else:
            assert result["status"] == ["interrupted"] and result["stop"] == ["output_limit"]
            assert rows[0]["text"].startswith(head.rstrip()) and suffix not in rows[0]["text"]
        saved = [(r["status"], r["text"]) for r in rows]
        c.reopen()
        assert saved == [(r["status"], r["text"]) for r in c.rows[1::2]]
        exported = c.export()
        assert "[join-" not in exported and (expected in exported) == success


SPACING_CASES = (
    "seam",
    "anchor",
    "marked",
    "digits",
    "tab",
    "newline",
    "nbsp",
    "trailing",
    "trailing_break",
    "mixed",
    "still_wrong",
    "clipped",
    "unmarked",
    "echo_conflict",
    "echo_bad_retry",
    "valid",
    "layout",
    "prose",
)


def queued_spacing(p, cap, mode):
    # The old answer digest equated all of these spacing changes. Check
    # the actual transcript and the next queued request, not just its status.
    head = " ".join(map(str, range(1, 39))) + " "
    remaining = " ".join(map(str, range(39, 101))) + " " + live.MARK
    if mode == "digits":
        head, remaining = head[:-1], " " + remaining
    if mode == "layout":
        head = head.replace(" ", "  ")
        remaining = remaining.replace(" ", "  ")
    if mode == "prose":
        head = "A line of ordinary text, with its own layout."
        remaining = "\n\n" + live.MARK
    expected = head + remaining
    anchor = "37 38 "
    wrong = {
        "seam": " " + remaining,
        "anchor": anchor + " " + remaining,
        "digits": " " + remaining,
        "tab": remaining.replace(" ", "\t", 1),
        "nbsp": remaining.replace(" ", "\u00a0", 1),
        "newline": remaining.replace(" " + live.MARK, "\n" + live.MARK),
        "trailing": remaining + " ",
        "trailing_break": remaining + "\r\n",
        "mixed": remaining.replace(" ", " \t", 1),
    }.get(mode, remaining.replace(" ", "  ", 1))
    retry = mode not in ("valid", "layout", "prose")
    success = mode not in ("still_wrong", "clipped", "unmarked", "echo_conflict", "echo_bad_retry")

    class Plan(list):
        def __getitem__(self, i):
            if i not in (4, 5) or (not retry and i == 5):
                return super().__getitem__(i)
            if not retry:
                return replay.protocol_reply(p, remaining)
            req = replay.server.requests[-1]
            cue = replay.public_turns(req.get("input", req.get("messages")))[-1][1]
            if cue == "Repeat exactly: JUNIPER":
                return replay.protocol_reply(p, "JUNIPER")
            join = re.search(r"\[join-[0-9a-f]{8}\]", cue)[0]
            if i == 4:
                if mode == "echo_conflict":
                    return replay.protocol_reply(p, "38 " + wrong)
                if mode == "echo_bad_retry":
                    return replay.protocol_reply(p, "38 " + remaining)
                return replay.protocol_reply(p, (join if mode == "marked" else "") + wrong)
            if mode == "echo_conflict":
                return replay.protocol_reply(p, wrong)
            if mode == "unmarked":
                return replay.protocol_reply(p, remaining)
            if mode == "clipped":
                return replay.length_stop(p, join + wrong)
            return replay.protocol_reply(p, join + (remaining if success else wrong))

    summary = replay.protocol_reply(p, replay.SUMMARY.replace("BLUE-KITE", live.MARK))
    plan = Plan(
        [
            replay.length_stop(p, '{"facts":["unfinished'),
            summary,
            summary,
            replay.length_stop(p, head),
            None,
        ]
    )
    if retry:
        plan.append(None)
    if success:
        plan.append(replay.protocol_reply(p, "JUNIPER"))
    with replay.case(
        f"queued_spacing_{p}_{cap}_{mode}",
        plan,
        policy_test="control",
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=cap,
        reasoningEffort="high",
        contextTokens=live.WINDOW,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        c.book = c.book.resolve()
        live.seed(c)
        c.reopen()
        rows = submit_pair(c, "Continue in the same format.", "Repeat exactly: JUNIPER")
        result = delivery(c, rows, c.events(), (expected, "JUNIPER"))
        assert c.context()["compactions"] == 1
        assert result["boundaryRetries"] == int(retry), result
        assert result["paused"] == (not success) and result["pending"] == int(not success)
        assert all(w.get("max_output_tokens", w.get("max_tokens")) == cap for w in c.requests)
        assert not any(w.get("tools") for w in c.requests)
        if retry:
            request = c.requests[5]
            turns = replay.public_turns(request.get("input", request.get("messages")))
            assert turns[-2] == ("assistant", head)
        if success:
            assert result["exact"] == [True, True] and result["differences"] == [None, None]
            if mode == "valid":
                # Even if an older workspace already contains a malformed
                # success, the crossover must not grade its digest as exact.
                changed = head + wrong
                assert live.answer_digest(changed) == live.answer_digest(expected)
                altered = [dict(rows[0], text=changed), rows[1]]
                check = delivery(c, altered, (), (expected, "JUNIPER"))
                assert check["exact"] == [False, True]
                assert check["differences"] == [
                    dict(
                        offset=expected.index(" ", len(head)) + 1,
                        actualLength=len(changed),
                        expectedLength=len(expected),
                        whitespaceOnly=True,
                    ),
                    None,
                ]
            assert result["status"] == ["succeeded"] * 2
            request = c.requests[-1]
            turns = replay.public_turns(request.get("input", request.get("messages")))
            assert turns[-2] == ("assistant", expected)
        else:
            assert result["status"] == ["interrupted"] and result["stop"] == ["output_limit"]
            assert rows[0]["text"].startswith(head.rstrip()) and live.MARK not in rows[0]["text"]
        saved = [(row["status"], row["text"]) for row in rows]
        c.reopen()
        assert saved == [(row["status"], row["text"]) for row in c.rows[1::2]]
        exported = c.export()
        assert "[join-" not in exported and (expected in exported) == success


def crossed(cli, model, service, cap, server, judge, *, tariff=None):
    # Use the same input on both arms, with the correction before the cut.
    n = 100 if cap == 128 else 300
    prompt = f"Print the integers 1 through {n} in order, separated by spaces, then the corrected park name. Nothing else."
    expected = live.sequence(n).replace("END", live.MARK)
    queued = "Repeat exactly: JUNIPER"
    protocol = model["protocol"]
    if server:

        class Replies(list):
            def __getitem__(self, index):
                request = server.requests[index]
                body = request.get("input", request.get("messages"))
                if "Rate the reasoning" in str(request):
                    return replay.protocol_reply(protocol, "high")
                if body[-1]["content"] == queued:
                    return replay.protocol_reply(protocol, "JUNIPER")
                if body[-1]["content"] == prompt:
                    return replay.protocol_reply(protocol, expected[:split], limited=True)
                if expected[:split] in str(body):
                    return replay.protocol_reply(protocol, expected[split:])
                return replay.protocol_reply(
                    protocol, replay.SUMMARY.replace("BLUE-KITE", live.MARK)
                )

        split = expected.index(" 51")
        server.plan, server.times, server.requests = Replies([None] * 10), [], []

    with live.project(cli, model, service, cap, server, effort_judge=judge) as c:
        live.seed(c)
        c.reopen()
        rows = submit_pair(c, prompt, queued)
        journal = c.events()
        events = [e for row in rows for e in journal if e.get("runId") == row["runId"]]
        attempts = live.posts(events, c.model, None, protocol)
        totals = c.context()["sessionTotals"]
        # This fixture promises literal output. The general answer digest
        # collapses whitespace and cannot qualify a delivery here.
        outcome = delivery(c, rows, events, (expected, "JUNIPER"))
        checks = dict(
            answers=outcome["status"] == ["succeeded"] * 2 and outcome["exact"] == [True, True],
            compaction=sum(e["kind"] == "context_compacted" for e in events) == 1
            and any(
                e["kind"] == "context_compaction_started" and e["trigger"] == "capacity"
                for e in events
            ),
            cutoff=any(p.get("limited") for p in attempts if p["kind"] == "answer")
            and any(p["kind"] == "continuation" for p in attempts),
            budgets=live.within_budget(attempts, cap),
            queue=not c.state["queuePaused"] and not c.state["pendingInputs"],
        )
        judges = []
        for row in rows:
            log = [e for e in events if e.get("runId") == row["runId"]]
            routing = live.judge_posts(log)
            usage = row.get("turnUsage", {}).get("phases", {}).get("judge", {})
            live.check(len(routing) == usage.get("requests", 0) <= int(judge))
            for post in routing:
                live.check(
                    post["receipt"] and all(post[k] == usage[k] for k in ("input", "output"))
                )
                judges.append(dict(post, ms=usage["ms"]))
        checks["accounted"] = (
            totals["requests"] == len(attempts) + len(judges)
            and not totals["unknown"]
            and all(
                totals[k] == sum(p.get(k, 0) for p in attempts + judges)
                for k in ("input", "output")
            )
        )
        if not server:
            hashes = {post.get("reportedModelHash") for post in attempts + judges}
            checks["sameModel"] = (
                None not in hashes
                and len(hashes) == 1
                and not any(p.get("reportedModelChanged") for p in attempts)
            )
        if server:
            assert len(server.requests) == totals["requests"]
            assert len(judges) == int(judge)
        before = [(m["id"], m["text"]) for m in c.rows]
        c.reopen()
        checks["persisted"] = before == [(m["id"], m["text"]) for m in c.rows]
        return dict(
            model=c.model,
            protocol=protocol,
            service=service,
            source="mock" if server else "live",
            cap=cap,
            autoJudge=judge,
            **(dict(billing=live.bill(c, tariff)) if tariff is not None else {}),
            delivery=outcome,
            checks=checks,
            passed=all(checks.values()),
            judges=judges,
            attempts=attempts,
            requests=totals["requests"],
            preflightTimeouts=live.preflight_trace(events),
        )


SHARDS = ("context", *replay.PROTOCOLS, "deadlines", "providers")


def replay_shard(name, cli, model, server):
    if name == "context":
        checks.resources()
        checks.history()
        checks.native(cli, server)
        checks.cold()
        excerpts()
        empty_retries()
        reduction()
        projected_followups()
        tight_checkpoints()
    elif name == "deadlines":
        deadlines()
    elif name == "providers":
        panels(cli, model, server)
    else:
        assert name in replay.PROTOCOLS
        for cap in (128, 512):
            for mode in QUEUE_JOINS:
                queued_join(name, cap, mode)
            for mode in SPACING_CASES:
                queued_spacing(name, cap, mode)


def run(args, model, server=None, output=None):
    cli = args.cli.resolve()
    if server:
        replay.args, replay.server, replay.passed = args, server, set()
        for name in (args.shard,) if args.shard else SHARDS:
            replay_shard(name, cli, model, server)
        if args.shard not in (None, "providers"):
            return 0
        assert live.effort_bands("deepseek", ["medium", "xhigh", "high"]) == ["high"]
        assert live.effort_bands("morph", ["medium", "xhigh", "high"]) == [
            "high",
            "medium",
            "xhigh",
        ]
        models = []
        for (service, protocol), (url, aliases) in live.ROUTES.items():
            caps = dict(effort=dict(supported_levels=["low", "medium", "high"]))
            models.extend(
                (service, dict(model=m, protocol=protocol, url=url, capabilities=caps))
                for m in aliases
            )
    else:
        live.check(model.get("reasoningEffort", "") in ("", "auto"))
        models = [(args.live, model)]
    version = hashlib.sha256(cli.read_bytes()).hexdigest()
    passed = True
    for service, profile in models:
        for cap in (128, 512):
            for judge in (True, False) if cap == 128 else (False, True):
                name = f"cross_{service}_{profile['protocol']}_{profile['model']}_{cap}_{judge}"
                print("RUN", name, flush=True)
                with live.attempt(output, name, 240) as save:
                    row = crossed(cli, profile, service, cap, server, judge)
                    if save:
                        save(dict(version=version, **row))
                if server:
                    assert row["passed"], row["checks"]
                else:
                    print(row["checks"], flush=True)
                passed &= row["passed"]
                if not row["checks"]["queue"]:
                    return 1
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(studies.main(run, __doc__, shards=SHARDS, native=True))
