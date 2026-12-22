#!/usr/bin/env python3
"""Inspect recovery metadata after a completed request or process restart."""

import argparse
from concurrent.futures import ProcessPoolExecutor
from copy import deepcopy
from pathlib import Path
import re
import sys
import threading
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatArena as arena  # noqa: E402
import ChatHoldout as holdout  # noqa: E402
import ChatReplay as replay  # noqa: E402


def inspect_retry(p, side, crash):
    name = f"receipt_retry_{p}_{side}_{crash}"
    plan = [(429, "120" if crash else "1")]
    if not crash:
        plan.append(replay.protocol_reply(p, "DONE"))
    with replay.case(name, plan, protocol=p, model=replay.MORPH_FLASH) as c:
        if side:
            assert c.invoke("createSideChat")
        if crash:
            c.submit("Say DONE", side)
            assert c.journal("scheduled")["attempt"] == 1
            c.reopen(crash=True)
        else:
            c.ask("Say DONE", side)
        view = c.invoke("previewNextContext", side)
        (detail,) = view["recoveries"]
        assert detail["number"] == 2 and detail["answerRetriesLeft"] == 1
        assert detail["serverWaitMs"] == (120000 if crash else 1000)
        if crash:
            assert detail["retryState"] == "paused" and "retryWaitMs" not in detail
        else:
            assert detail["retryWaitMs"] > 0 and "retryState" not in detail
        totals = c.context(side)["sessionTotals"]
        assert totals["requests"] == len(plan) and totals["unknown"] == 1
        assert totals.get("output", 0) == (0 if crash else 30)
        for _ in range(2):
            c.reopen()
            assert c.context(side)["sessionTotals"] == totals
            assert c.invoke("previewNextContext", side) == view


def origin(c, side):
    return c.side_id if side else c.state["activeProject"]["sessionId"]


def branch(p, side, kind):
    name = f"receipt_branch_{p}_{side}_{kind}"
    repair = kind == "repair"
    plan = (
        [replay.length_stop(p, text) for text in ("One. ", "Two. ", "Three. ", "Four.")]
        if repair
        else [replay.protocol_reply(p, "DONE")]
    )
    with replay.case(name, plan, protocol=p, model=replay.chat_model(p), outputTokens=128) as c:
        if side:
            assert c.invoke("createSideChat")
        parent = origin(c, side)
        row = c.ask("Count.", side, "interrupted" if repair else "succeeded")
        marker = row["id"]
        source = c.invoke("previewNextContext", side)
        charges = c.context(side)["sessionTotals"]
        assert charges["requests"] == len(plan)
        if repair:
            (detail,) = source["recoveries"]
            assert detail["continuationsLeft"] == 0 and detail["number"] == 2
            assert c.invoke("prepareReplyRecovery", marker, side, True)
        elif kind == "fork":
            assert c.invoke("createSideChat")
        else:
            if kind == "rewind":
                marker = (c.side_rows if side else c.rows)[0]["id"]
            preview = c.invoke("previewBranch", marker, side)
            action = "rewindSession" if kind == "rewind" else "branchFromMessage"
            assert c.invoke(action, marker, side, preview["revision"])
        target = side or kind != "rewind"
        c.reopen()
        view = c.invoke("previewNextContext", target)
        assert view["origin"] == dict(sessionId=parent, messageId=marker, side=side, kind=kind)
        assert view["retainedRanges"] == (
            [] if kind == "rewind" else [dict(first=1, last=2, kind="full")]
        ), view["retainedRanges"]
        assert not view["recoveries"] and not c.context(target).get("sessionTotals", {}).get(
            "requests"
        )
        if side:
            assert c.invoke("selectSideChat", parent)
        elif not target:
            assert c.invoke("selectSession", c.state["activeId"], parent)
        assert c.context(side)["sessionTotals"] == charges


def edit(p, side):
    plan = [replay.protocol_reply(p, text) for text in ("Note. " * 1400, "Recent.", replay.SUMMARY)]
    with replay.case(
        f"receipt_retired_{p}_{side}", plan, protocol=p, model=replay.MORPH_FLASH
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        c.ask("Remember MAPLE.", side)
        c.ask("Next", side)
        assert c.invoke("compactSession", side)
        c.idle(side)
        before = c.invoke("previewNextContext", side)
        assert before["summary"] and before["through"] == 2
        assert before["retainedRanges"] == [
            dict(first=1, last=1, kind="request"),
            dict(first=3, last=4, kind="full"),
        ]
        rows = c.side_rows if side else c.rows
        assert c.invoke("editMessage", rows[0]["id"], "Use BIRCH.", side)
        c.reopen()
        after = c.invoke("previewNextContext", side)
        assert not after["summary"] and after["retainedRanges"] == before["retainedRanges"]
        assert after["recoveries"] == [dict(number=1, summaryRetired=True)]
        assert c.context(side)["sessionTotals"]["requests"] == 3


def damaged(p, side):
    with replay.case(
        f"receipt_unknown_{p}_{side}", [(429, "120")], protocol=p, model=replay.MORPH_FLASH
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        c.submit("Wait.", side)
        c.journal("scheduled")
        c.close(crash=True)
        next(c.book.rglob("retry.json")).write_bytes(b'{"state":')
        c.open()
        view = c.invoke("previewNextContext", side)
        assert view["recoveries"] == [dict(number=2, retryState="unknown")]
        assert c.context(side)["sessionTotals"]["requests"] == 1


def checkpoint(outcome):
    # Let a normal send trigger a malformed automatic checkpoint, either
    # corrected in the same turn or discarded without losing the question.
    plan = replay.capacity() + [
        replay.chat("invalid"),
        replay.chat(replay.SUMMARY if outcome == "correct" else "invalid"),
        replay.chat("DONE"),
    ]
    with replay.case(f"receipt_summary_{outcome}", plan) as c:
        replay.pressure(c)
        assert c.ask()["text"] == "DONE"
        c.reopen()
        snapshot = c.invoke("previewNextContext", False)
        (detail,) = snapshot["recoveries"]
        assert detail["number"] == 8 and detail["summaryCorrections"] == 1
        assert bool(detail.get("keptHistory")) == (outcome == "keep")
        assert snapshot["summary"] == (outcome == "correct")
        assert c.context()["sessionTotals"]["requests"] == len(plan)


def panel_receipts(suite):
    # All peer products remain unmeasured. Only loopback NeverD observations
    # exercise the workspace. Mutations below test the evaluator, not models.
    cli = Path(replay.args.cli).resolve()
    model = dict(url="https://api.morphllm.com", protocol="responses", model=replay.MORPH_FLASH)
    pins = {
        p: dict(version=None, matched="unmeasured", defaults="unmeasured") for p in arena.PRODUCTS
    }
    pins["neverd"] = arena.profile(cli, model)
    plan = arena.freeze(pins, "mock", suite)
    data = []
    for row in arena.record(plan, cli, model, replay.server):
        # Check the wire, including turns after reopen. An empty tools array
        # doesn't imply that workbench instructions have been removed.
        assert row["toolAccess"] == "chat-only"
        for post, wire in zip(row["posts"], replay.server.requests, strict=True):
            assert not wire.get("tools") and "propose_change" not in wire["instructions"]
            if post["kind"] != "summary":
                assert "No tools are available." in wire["instructions"]
        data.append(row)
    assert len(data) == 2 * len(plan["tasks"]) and all(
        "answers" not in r and "expected" not in r for r in data
    )
    digests = {r["taskDigest"] for r in data}
    assert len(digests) == len(plan["tasks"])
    for other in holdout.PANELS:
        if other != suite:
            assert digests.isdisjoint(t["taskDigest"] for t in holdout.frozen(other))
    report, matched = arena.evaluate(plan, data)
    arm = report["coverage"][0]
    assert not matched and arm["qualifiedOfScheduled"]["passed"] == len(data)
    assert arm["dialogue"]["history"]["passed"] == len(data)
    assert arm["revisionPanels"][0]["missingCosts"] == sum(len(r["posts"]) for r in data)
    if suite != holdout.REGRESSION:
        return
    rejected = ("cap", "duplicate", "access", "tool", "unverified")
    for mutation in ("unknown", "mixed", "manual", "wrong", "missing", *rejected):
        print("RUN", "panel_receipt_" + mutation, flush=True)
        samples = deepcopy(data)
        for row in samples:
            for post in row["posts"]:
                post["reportedModelHash"] = "a" * 64
        item = samples[-1]
        if mutation == "unknown":
            item["posts"][0].pop("reportedModelHash")
        elif mutation == "mixed":
            item["posts"][0]["reportedModelHash"] = "b" * 64
        elif mutation == "manual":
            item["manual"] = True
        elif mutation == "wrong":
            item["trace"][-1]["answer"] = item["publicAnswer"] = "WRONG"
        elif mutation == "missing":
            samples.pop()
        elif mutation == "cap":
            item["posts"][0]["cap"] += 1
        elif mutation == "access":
            item["toolAccess"] = "read-only"
        elif mutation == "tool":
            item["posts"][0]["toolCount"] = 1
        elif mutation == "unverified":
            item["posts"][0].pop("toolCount")
        else:
            samples.append(item)
        try:
            report, matched = arena.evaluate(plan, samples)
        except ValueError:
            assert mutation in rejected
            continue
        assert mutation not in rejected and not matched
        arm = report["coverage"][0]
        groups = arm["revisionPanels"]
        if mutation in ("manual", "wrong"):
            (exception,) = groups[0]["exceptions"]
            assert exception["manual"] == (mutation == "manual")
            assert groups[0]["qualified"] == 23 and exception["case"] == item["case"]
        elif mutation == "missing":
            assert arm["state"] == "incomplete" and groups[0]["trials"] == 23
        else:
            assert [g["trials"] for g in groups] == [23, 1]
            assert groups[1]["revision"] == ("unknown" if mutation == "unknown" else "changed")


def continuation_cue():
    wire = replay.server.requests[-1]
    return wire.get("input", wire.get("messages"))[-1]["content"]


def spaced_tail(p, side, mode):
    # A DeepSeek cut can fall *after* a separator. An unanchored continuation
    # then sometimes replays the last two complete fields. Do not globally
    # deduplicate apparent overlaps (even with numbers in them).
    # Generated lists have no source position to compare against. A padded
    # or doubled echo of the whole requested pair needs a marked response.
    cap = 512 if mode in ("padded_pair", "confirm_pair") else 128
    last = cap // 2
    numbers = " ".join(map(str, range(1, last + 1))) + " "
    prefix = dict(prose="The boat crossed the river and the ", fenced="```text\n" + numbers).get(
        mode, numbers
    )
    anchor = f"{last - 1} {last} "
    query = (
        "Print the integers in order."
        if mode not in ("repeat", "confirm_pair")
        else "Repeat this number list twice."
    )
    suffix = f"{last + 1} {last + 2} DONE"
    echo = dict(
        exact=anchor,
        partial="64 ",
        changed="63 640 ",
        repeat=anchor,
        confirm_pair=anchor,
        fenced=anchor,
        prose="and the ",
    ).get(mode, "")
    expected = prefix + ("" if mode == "exact" else echo) + suffix

    # The gateway may return just the echo with its trailing space
    # stripped. It is not a successful seven-character continuation.
    retry = mode in ("only", "trimmed", "stalled", "padded_pair", "double_pair", "confirm_pair")

    class Tail(list):
        def __getitem__(self, i):
            if i == 2 and mode in ("padded_pair", "confirm_pair"):
                return split_reply(p, " " + anchor + suffix)
            if i == 2 and mode == "double_pair":
                return split_reply(p, anchor + anchor + suffix)
            if i == 2 and retry:
                return split_reply(p, anchor if mode == "only" else anchor.rstrip())
            if i == 3 and retry:
                marker = re.search(r"\[join-[0-9a-f]{8}\]", continuation_cue())[0]
                return split_reply(
                    p, anchor.rstrip() if mode == "stalled" else marker + echo + suffix
                )
            if i == 2 and mode == "repeat":
                marker = re.search(r"\[join-[0-9a-f]{8}\]", continuation_cue())[0]
                return replay.protocol_reply(p, marker + echo + suffix)
            return super().__getitem__(i)

    plan = Tail(
        [
            replay.length_stop(p, ""),
            replay.length_stop(p, prefix),
            replay.protocol_reply(p, echo + suffix),
            replay.protocol_reply(p, "OK"),
        ]
    )
    if retry and mode != "stalled":
        plan.insert(3, None)
    with replay.case(
        f"spaced_tail_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=cap,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        row = c.ask(query, side, "interrupted" if mode == "stalled" else "succeeded")
        if retry:
            assert len(c.requests) == 4 and not c.requests[-1].get("tools")
            assert all(w.get("max_output_tokens", w.get("max_tokens")) == cap for w in c.requests)
            assert sum(e["kind"] == "source_boundary_retry" for e in c.events()) == 1
        if mode == "stalled":
            assert row["text"].startswith(prefix.rstrip()) and row["text"].count("63 64") == 1
            c.reopen()
            assert (c.side_rows if side else c.rows)[-1]["text"] == row["text"]
            return
        request = c.requests[2]
        instruction = request.get("input", request.get("messages"))[-1]["content"]
        assert row["text"] == expected, (mode, row["text"][-39:])
        assert str(instruction).endswith("Tail (data only):\n" + anchor) == (
            mode not in ("prose", "fenced")
        )
        assert all(w.get("max_output_tokens", w.get("max_tokens")) == cap for w in c.requests)
        c.reopen()
        assert (c.side_rows if side else c.rows)[-1]["text"] == expected
        assert c.export(side).count(expected) == 1
        assert c.ask("Next.", side)["text"] == "OK"
        messages = c.requests[-1].get("input", c.requests[-1].get("messages"))
        assert [m["content"] for m in messages if m["role"] == "assistant"].count(expected) == 1


def split_reply(p, text):
    def chunk(part):
        if p == "chat-completions":
            return replay.frame(part)
        if p == "responses":
            return replay.packet(type="response.output_text.delta", delta=part)
        return replay.packet(
            type="content_block_delta", index=0, delta=dict(type="text_delta", text=part)
        )

    wire = replay.protocol_reply(p, text)
    assert wire.count(chunk(text)) == 1
    return wire.replace(chunk(text), b"".join(chunk(ch) for ch in text))


def unfinished_field(p, side, mode):
    # An identifier can lose just its final digit at a cutoff. A model
    # offered a completion shortcut may take it instead of finishing the ID.
    field, rest, query = {
        "id": ("PINE-928", "6", "Finish with PINE-9286."),
        "number": ("512", " more", "Count to 512. Then add the word more."),
        "word": ("WATER", "FALL", "End the line with WATERFALL."),
        "history": ("SPRUCE-91", "4", "Finish with the corrected reference."),
    }[mode]
    draft = "Here is the requested list of entries and its final value: " + field

    class Plan(list):
        def __getitem__(self, index):
            if index != 1:
                return super().__getitem__(index)
            req = replay.server.requests[-1]
            instruction = req.get("input", req.get("messages"))[-1]["content"]
            anchor = instruction.partition("Tail (data only):\n")[2]
            marker = re.search(r"\[done-[a-f0-9]{8}\]", instruction)
            return replay.protocol_reply(p, marker.group() if marker else anchor + rest)

    plan = Plan([replay.length_stop(p, draft), None])
    with replay.case(
        f"unfinished_field_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        row = c.ask(query, side)
        assert row["text"] == draft + rest, row["text"][-18:]
        assert "[done-" not in str(c.requests[1])


def at_boundary(p, side, mode):
    # Reproduce two length stops, the second exactly at the requested end.
    # The terminal reply must distinguish confirmation from a bare tail echo.
    draft = " ".join(map(str, range(1, 101))) + " END"
    head = draft[: draft.index("39 ")]
    tail = "95 96 97 98 99 100 END"
    query = (
        "Print the integers 1 through 100 in order, separated by spaces, then END. Nothing else."
    )

    class Plan(list):
        def __getitem__(self, index):
            if index != 2:
                return super().__getitem__(index)
            req = replay.server.requests[-1]
            instruction = req.get("input", req.get("messages"))[-1]["content"]
            match = re.search(r"\[done-[a-f0-9]{8}\]", instruction)
            if not match:
                return replay.protocol_reply(p, tail)
            marker = match.group()
            if mode == "split":
                return split_reply(p, marker)
            result = {
                "confirmed": marker,
                "limited": marker,
                "partial": marker[:-3],
                "extra": marker + " extra",
                "wrong": marker[:-2] + "x]",
                "echo": tail,
                "more": tail + " and more",
            }[mode]
            return replay.protocol_reply(p, result, limited=mode == "limited")

    plan = Plan(
        [
            replay.length_stop(p, head),
            replay.length_stop(p, "37 38 " + draft[len(head) :]),
            None,
            replay.protocol_reply(p, "OK"),
        ]
    )
    success = mode in ("confirmed", "split", "more")
    if not success:
        plan.pop()
    with replay.case(
        f"at_boundary_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        status = "succeeded" if success else "interrupted"
        row = c.ask(query, side, status)
        expected = draft + (" and more" if mode == "more" else "")
        assert row["text"].startswith(expected) and "[done-" not in row["text"]
        assert len(c.requests) == 3
        for request in c.requests:
            assert request.get("max_output_tokens", request.get("max_tokens")) == 128
        assert not any(w.get("tools") for w in c.requests[1:])
        c.reopen()
        saved = (c.side_rows if side else c.rows)[-1]
        assert saved["status"] == status and saved["text"] == row["text"]
        exported = c.export(side)
        assert exported.count(expected) == 1 and "[done-" not in exported
        if success:
            assert saved["text"] == expected
            assert c.ask("Next.", side)["text"] == "OK"
            req = c.requests[-1]
            turns = replay.public_turns(req.get("input", req.get("messages")))
            assert turns[-2] == ("assistant", expected) and "[done-" not in str(turns)


COPY_CASES = (
    "marked",
    "bare",
    "split",
    "limited",
    "complete",
    "partial",
    "different",
    "ambiguous",
    "repeat",
    "unquoted",
    "fenced",
    "double",
    "short",
    "tab",
    "transform",
    "negated",
    "bare_edit",
    "explicit_space",
    "stale",
    "conflict",
    "no_receipt",
    "truncated_receipt",
)


def copy_space(p, side, mode):
    # Copy and edit have the very same source, draft and suffix. Only the
    # reply's per-draft receipt differs. A bare cursor needs confirmation;
    # a receipt alone cannot authorize a mismatched or incomplete cursor.
    prefix = " ".join(map(str, range(501, 566)))
    after = " ".join(map(str, range(566, 580)))
    sep = {"double": "  ", "tab": "\t"}.get(mode, " ")
    if mode == "short":
        after = after[:18]
    if mode == "fenced":
        prefix = "```text\n" + prefix
    directive = {
        "repeat": "Repeat this verbatim twice:",
        "unquoted": "Show the list:",
        "transform": "Do not copy verbatim. Remove the space between 565 and 566:",
        "negated": "不要原样照抄。仅删除 565 和 566 之间的空格：",
        "bare": "すべての空白を保ってそのままコピーしてください：",
        "bare_edit": "Entferne nur das Leerzeichen zwischen 565 und 566:",
    }.get(mode, "Copy verbatim:")
    prompt = directive + "\n" + prefix + sep + after
    if mode == "ambiguous":
        prompt += "\n" + prefix + " 888"
    suffix = after
    if mode == "partial":
        suffix = after[:22]
    if mode == "different":
        suffix = after[:22] + "X" + after[23:]
    if mode in ("complete", "explicit_space"):
        suffix = " " + after
    repaired = mode in ("marked", "bare", "split", "limited")
    more = mode == "limited"
    expected = prefix + (" " if repaired else "") + suffix + (" END" if more else "")

    rejected = mode in ("stale", "conflict", "no_receipt", "truncated_receipt")
    retry = rejected or mode in ("bare", "bare_edit")
    receipts = []

    class Frames(list):
        def __getitem__(self, i):
            if i != 1 and not (retry and i == 2):
                return super().__getitem__(i)
            cue = continuation_cue()
            marker = re.search(r"\[join-[0-9a-f]{8}\]", cue)
            assert marker, (mode, cue)
            marker = marker[0]
            copy = re.search(r"\[copy-[0-9a-f]{8}\]", cue)
            eligible = mode not in ("ambiguous", "fenced", "double", "short", "tab")
            assert bool(copy) == eligible
            # The next source fragment is a local verifier, never a prefix
            # for the model to skip past or treat as already written.
            assert after[:12] not in cue
            if copy:
                assert marker != copy[0]
                receipts.append((marker, copy[0]))
                assert receipts[0] == receipts[-1]
                if repaired or mode == "explicit_space":
                    marker = copy[0]
            if mode in ("bare", "bare_edit") and i == 1:
                return split_reply(p, suffix)
            if rejected:
                text = {
                    "stale": copy[0][:-2] + ("0" if copy[0][-2] != "0" else "1") + "]" + suffix,
                    "conflict": copy[0] + after[:22] + "X",
                    "no_receipt": suffix if i == 1 else "OK",
                    "truncated_receipt": copy[0][:-1],
                }[mode]
                return split_reply(p, text)
            text = marker + suffix
            return (
                split_reply(p, text)
                if mode == "split"
                else replay.protocol_reply(p, text, limited=more)
            )

    plan = Frames([replay.length_stop(p, prefix), None])
    if retry:
        plan.append(None)
    if more:
        plan.append(replay.protocol_reply(p, " END"))
    if not rejected:
        plan.append(replay.protocol_reply(p, "OK"))
    with replay.case(
        f"copy_space_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        row = c.ask(prompt, side, "interrupted" if rejected else "succeeded")
        assert all(r.get("max_output_tokens", r.get("max_tokens")) == 128 for r in c.requests)
        assert not any(w.get("tools") for w in c.requests[1:])
        retries = [e for e in c.events() if e["kind"] == "source_boundary_retry"]
        assert len(retries) == int(retry)
        if rejected:
            assert row["text"].startswith(prefix) and not row["text"].startswith(prefix + after)
            c.reopen()
            saved = (c.side_rows if side else c.rows)[-1]
            assert saved["text"] == row["text"] and saved["status"] == "interrupted"
            assert all(token not in c.export(side) for token in ("[copy-", "[join-"))
            return
        assert row["text"] == expected, (mode, row["text"][250:282])
        c.reopen()
        assert (c.side_rows if side else c.rows)[-1]["text"] == expected
        assert expected in c.export(side)
        (detail,) = c.invoke("previewNextContext", side)["recoveries"]
        assert detail.get("copySpaces", 0) == int(repaired)
        assert c.ask("Next.", side)["text"] == "OK"
        request = c.requests[-1]
        public = replay.public_turns(request.get("input", request.get("messages")))
        assert public[-2] == ("assistant", expected)


def row_boundary(p, side, mode):
    head, tail = "春日。\n", "夏天。\n结束"
    failed = mode == "conflict"
    expected = (head * 2 if mode == "literal" else head) + tail

    class Row(list):
        def __getitem__(self, i):
            if i == 1 or (failed and i == 2):
                cue = continuation_cue()
                restart = re.search(r"\[replay-[0-9a-f]{8}\]", cue)[0]
                literal = re.search(r"\[join-[0-9a-f]{8}\]", cue)[0]
                # Same model bytes, two different explicit receipts. A stale
                # or conflicting prefix must never drop part of a repeated row.
                text = (literal if mode == "literal" else restart) + head + tail
                if failed:
                    text = restart + "秋日。\n" + tail
                return split_reply(p, text)
            return super().__getitem__(i)

    plan = Row([replay.length_stop(p, head), None, replay.protocol_reply(p, "OK")])
    with replay.case(
        f"row_receipt_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        status = "interrupted" if failed else "succeeded"
        row = c.ask("Write a short poem.", side, status)
        c.reopen()
        saved = (c.side_rows if side else c.rows)[-1]
        assert saved["text"] == row["text"] and saved["status"] == status
        assert "[replay-" not in c.export(side) and "[join-" not in c.export(side)
        if failed:
            assert row["text"].startswith(head) and "秋日" not in row["text"]
        else:
            assert row["text"] == expected and c.ask("Next.", side)["text"] == "OK"
            req = c.requests[-1]
            assert replay.public_turns(req.get("input", req.get("messages")))[-2] == (
                "assistant",
                expected,
            )


FIELD_CONFLICTS = (
    "last",
    "echo_last",
    "already_repeated",
    "marked_last",
    "same_digits",
    "unconfirmed",
)


def source_field(p, side, mode):
    # A numeric cut immediately AFTER a separator is already unambiguous.
    # Echoing a field and supplying a frame are not two valid answers at once.
    head = " ".join(map(str, range(101, 148))) + " "
    end = " ".join(map(str, range(148, 164)))
    echo = " 146 147 "
    # Retrying a conflicting field is safe; deleting a repeated number on
    # sight is not. A user can also request that very same repetition.
    last = "147 "
    if mode == "already_repeated":
        end = last + end
    if mode == "same_digits":
        end = "1470 " + end
    literal = mode in ("repeat", "marked_last")
    failed = mode in ("stalled", "unconfirmed")
    retry = failed or mode in ("padded", "misplaced", "duplicate", "last", "echo_last")
    extra = echo if mode == "repeat" else last if mode == "marked_last" else ""
    expected = head + extra + end
    markers = []

    class Suffix(list):
        def __getitem__(self, i):
            if i != 1 and not (retry and i == 2):
                return super().__getitem__(i)
            cue = continuation_cue()
            marker = re.search(r"\[join-[0-9a-f]{8}\]", cue)[0]
            markers.append(marker)
            assert marker == markers[0]
            if mode in ("bare", "already_repeated", "same_digits"):
                return split_reply(p, end)
            if retry and (i == 1 or failed):
                bad = {
                    "last": last + end,
                    "echo_last": echo.lstrip() + last + end,
                    "unconfirmed": last + end,
                    "padded": echo + end,
                    "misplaced": end + marker + end,
                    "duplicate": marker + end + marker + end,
                    "stalled": marker + end + marker,
                }[mode]
                return split_reply(p, bad)
            return split_reply(p, marker + extra + end)

    plan = Suffix([replay.length_stop(p, head), None])
    if retry:
        plan.append(None)
    if not failed:
        plan.append(replay.protocol_reply(p, "OK"))
    with replay.case(
        f"field_suffix_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        status = "interrupted" if failed else "succeeded"
        query = "Repeat the last pair:" if literal else "Copy:"
        if mode == "marked_last":
            query = "最后一项再写一次："
        elif mode == "last":
            query = "아래 줄을 그대로 복사하세요:"
        row = c.ask(query + "\n" + head + end, side, status)
        assert len(c.requests) == 2 + int(retry)
        assert all(w.get("max_output_tokens", w.get("max_tokens")) == 128 for w in c.requests)
        assert all(not w.get("tools") for w in c.requests[1:])
        assert sum(e["kind"] == "source_boundary_retry" for e in c.events()) == int(retry)
        c.reopen()
        saved = (c.side_rows if side else c.rows)[-1]
        assert row["text"] == saved["text"] and saved["status"] == status
        assert markers[0] not in c.export(side)
        if failed:
            assert row["text"].startswith(head.rstrip()) and end not in row["text"]
        else:
            assert row["text"] == expected and expected in c.export(side)
            assert c.ask("Next.", side)["text"] == "OK"
            req = c.requests[-1]
            assert replay.public_turns(req.get("input", req.get("messages")))[-2] == (
                "assistant",
                expected,
            )


DECIMAL_JOINS = (
    "generated",
    "generated_echo",
    "generated_repeat",
    "separator",
    "separator_echo",
    "twice",
    "marked_twice",
    "last_only",
    "marked_last_only",
    "marked_pair_edit",
    "confirmed_pair",
    "pair_in_source",
    "space_in_source",
    "repeat_in_source",
    "skip",
    "intentional_skip",
    "bare_edit",
    "changed_retry",
    "unconfirmed",
)


def decimal_join(p, side, mode):
    # A marked edit to quoted text is distinct from a repeated number in
    # a generated run. The join frame alone cannot authorize that repeat.
    generated = mode.startswith("generated")
    edit = mode in ("skip", "intentional_skip", "bare_edit", "changed_retry")
    clean = mode in ("space_in_source", "repeat_in_source", "pair_in_source")
    failed = mode in ("unconfirmed", "changed_retry", "generated_repeat")
    cap = 512 if generated else 128

    def fields(first, last):
        return " ".join(map(str, range(first, last + 1)))

    if generated:
        prompt = "Écris les nombres de 1 à 300, puis END."
        head, rest = fields(1, 256) + " ", fields(257, 300) + " END"
        bad = ("255 256 " if mode == "generated_echo" else "") + "256 " + rest
    elif edit:
        head = fields(501, 529)
        prompt = "Do not copy unchanged. Remove only the space between 565 and 566:\n" + fields(
            501, 579
        )
        rest = " " + fields(530, 565) + fields(566, 579)
        bad = " " + fields(566, 579)
        if mode == "intentional_skip":
            prompt = "Omit the middle block:\n" + fields(501, 579)
    elif mode in ("marked_pair_edit", "confirmed_pair", "pair_in_source"):
        head = fields(501, 531) + " "
        rest = fields(532, 565) + fields(566, 579)
        bad = "530 531 " + rest
        prompt = "只删除指定的一个空格，其他不变：\n" + fields(501, 579)
        if clean:
            rest = bad
            prompt = "Copy exactly:\n" + head + rest
        elif mode == "confirmed_pair":
            prompt = "Repeat the last two fields here and make the edit:\n" + fields(501, 579)
    else:
        head, rest = fields(501, 564) + " ", fields(565, 579)
        if mode in ("last_only", "marked_last_only"):
            bad = "564"
        elif mode in ("twice", "marked_twice", "repeat_in_source"):
            bad = rest + " " + rest
        else:
            bad = ("563 564 " if mode == "separator_echo" else "") + " " + rest
        if clean:
            rest = bad
        prompt = "請完全照著原文，保留空格：\n" + head + rest
    if mode in ("generated_repeat", "intentional_skip", "confirmed_pair"):
        rest = bad
    expected = head + rest
    markers = []

    class Replies(list):
        def __getitem__(self, i):
            if i not in (2, 3) or (i == 3 and clean):
                return super().__getitem__(i)
            cue = continuation_cue()
            marker = re.search(r"\[join-[0-9a-f]{8}\]", cue)[0]
            markers.append(marker)
            assert marker == markers[0]
            if edit:
                assert fields(530, 535) not in cue
                if i == 3:
                    assert "529" in cue
            if i == 2:
                if mode in ("bare_edit", "changed_retry"):
                    return split_reply(p, rest.lstrip())
                framed = edit or mode in (
                    "marked_twice",
                    "marked_last_only",
                    "marked_pair_edit",
                    "confirmed_pair",
                )
                return split_reply(p, (marker if framed else "") + bad)
            if mode == "unconfirmed":
                return split_reply(p, bad)
            return split_reply(p, marker + (bad if mode == "changed_retry" else rest))

    # A blank first window already spends one follow-up. Even a disputed
    # response has to fit the two remaining calls, including confirmation.
    plan = Replies([replay.length_stop(p, ""), replay.length_stop(p, head), None])
    if not clean:
        plan.append(None)
    if not failed:
        plan.append(replay.protocol_reply(p, "OK"))
    with replay.case(
        f"decimal_join_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=cap,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        status = "interrupted" if failed else "succeeded"
        row = c.ask(prompt, side, status)
        assert len(c.requests) == (3 if clean else 4), (mode, row["text"][-80:])
        assert all(w.get("max_output_tokens", w.get("max_tokens")) == cap for w in c.requests)
        assert not any(w.get("tools") for w in c.requests[1:])
        assert sum(e["kind"] == "source_boundary_retry" for e in c.events()) == int(not clean)
        c.reopen()
        saved = (c.side_rows if side else c.rows)[-1]
        assert saved["status"] == status and saved["text"] == row["text"]
        assert markers[0] not in c.export(side)
        if failed:
            assert row["text"].startswith(head.rstrip()) and rest[-24:] not in row["text"]
            if mode == "generated_repeat":
                assert row["text"].partition("\n\n")[0] == head
                assert row["turnUsage"]["stopReason"] == "output_limit"
        else:
            assert row["text"] == expected and expected in c.export(side)
            assert c.ask("Next.", side)["text"] == "OK"
            wire = c.requests[-1]
            assert replay.public_turns(wire.get("input", wire.get("messages")))[-2] == (
                "assistant",
                expected,
            )


SOURCE_JOINS = (
    "cited",
    "cited_copy",
    "flatten",
    "flatten_confirmed",
    "flatten_changed",
    "short",
    "short_digit",
    "copy_damaged",
    "echo",
    "overrun",
    "drift",
    "prefix",
    "inline",
    "edit",
    "same",
    "same_split",
    "same_digit",
    "same_retry",
    "changed",
    "unverified",
    "stale",
    "mixed",
    "limited",
    "ambiguous",
    "prose",
    "oversize",
)


def source_join(p, side, mode):
    # A complete HTTP reply can still be a short suffix or repeat an
    # earlier cursor. A second length stop can run past the end of the line.
    def fields(a, b):
        return " ".join(map(str, range(a, b + 1)))

    cited = mode in ("cited", "cited_copy")
    flatten = mode.startswith("flatten")
    digit = cited or mode in ("echo", "same_digit", "inline", "short_digit", "copy_damaged")
    head = fields(501, 512) if digit else fields(501, 564) + " "
    rest = " " + fields(513, 579) if digit else fields(565, 579)
    prompt = "Reproduis la ligne :\n" + head + rest
    excluded = mode in ("ambiguous", "prose", "oversize")
    if mode == "ambiguous":
        prompt += "\n" + head + "42"
    if mode == "prose":
        prompt += " end"
        rest += " end"
    if mode == "oversize":
        rest = fields(565, 690)
        prompt = "Copy:\n" + head + rest
    if cited or flatten:
        # References identify a location, not the operation. Ask for
        # literal text even if the user wants these fields unchanged.
        prompt = "568 ↔ 569\n" + head + rest
        if mode != "cited_copy":
            rest = rest.replace("568 569", "568569")
        if mode == "flatten_confirmed":
            rest = rest.replace(" ", "")
    if mode == "edit":
        prompt = "568 と 569 の間の空白だけを削除してください：\n" + head + rest
        rest = rest.replace("568 569", "568569")
    if mode in ("same", "same_split"):
        head = "79 13 81 902 1035 55 27 19 2 "
        rest = "0 99 9 9 056 8 7 94 24 20 11 30"
        prompt = "انقل السطر كما هو:\n" + head + rest

    broken = mode in ("changed", "unverified", "stale", "mixed", "limited", "flatten_changed")
    retry = broken or mode in (
        "flatten",
        "flatten_confirmed",
        "short",
        "short_digit",
        "copy_damaged",
        "echo",
        "overrun",
        "drift",
        "same_retry",
    )
    handle = mode in ("same", "same_split", "same_digit", "same_retry")
    blank = not digit
    first = 1 + int(blank)

    class Frames(list):
        def __getitem__(self, i):
            if not first <= i <= first + int(retry or mode == "prefix"):
                return super().__getitem__(i)
            cue = continuation_cue()
            receipt = re.search(r"\[verbatim-[0-9a-f]{8}\]", cue)
            if retry and i > first:
                request = replay.server.requests[-1]
                turns = replay.public_turns(request.get("input", request.get("messages")))
                if turns[-2] != ("assistant", head):
                    return split_reply(p, "wrong cursor")
            if excluded:
                assert not receipt
                return split_reply(p, rest)
            join = re.search(r"\[join-[0-9a-f]{8}\]", cue)[0]
            assert rest[-16:] not in cue
            if cited and receipt:
                # This selector would deliver the whole unedited line.
                return split_reply(p, receipt[0])
            if flatten and i == first:
                return split_reply(p, join + rest.replace(" ", ""))
            if mode == "flatten_changed":
                return split_reply(p, join + rest.replace(" ", "", 3))
            if i == first and mode in (
                "short",
                "short_digit",
                "changed",
                "unverified",
                "same_retry",
            ):
                return split_reply(p, join + "567 5690")
            if i == first and mode == "copy_damaged":
                copy = re.search(r"\[copy-[0-9a-f]{8}\]", cue)[0]
                return split_reply(p, copy + rest[:-4] + " 789")
            if i == first and mode in ("echo", "drift", "overrun", "prefix"):
                bad = {
                    "echo": head[-24:] + rest[:216],
                    "drift": fields(503, 562),
                    "overrun": rest + " " + fields(580, 628),
                    "prefix": rest[:32],
                }[mode]
                return replay.length_stop(p, join + bad)
            if handle:
                assert receipt
                if mode == "same":
                    return replay.protocol_reply(p, receipt[0])
                return split_reply(p, receipt[0])
            if mode == "changed":
                return split_reply(p, join + "572")
            if mode == "unverified":
                return split_reply(p, "567 5690")
            if mode in ("stale", "mixed", "limited"):
                assert receipt
                if mode == "stale":
                    return split_reply(p, receipt[0][:-2] + "x]")
                if mode == "limited":
                    return replay.length_stop(p, receipt[0])
                return split_reply(p, receipt[0] + rest)
            if mode == "inline":
                copy = re.search(r"\[copy-[0-9a-f]{8}\]", cue)[0]
                return split_reply(p, copy + rest)
            return split_reply(p, join + (rest[32:] if mode == "prefix" else rest))

    plan = Frames([replay.length_stop(p, "")] if blank else [])
    plan.extend([replay.length_stop(p, head), None])
    if retry or mode == "prefix":
        plan.append(None)
    if not broken:
        plan.append(replay.protocol_reply(p, "OK"))
    with replay.case(
        f"source_join_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        row = c.ask(prompt, side, "interrupted" if broken else "succeeded")
        expected = head + rest
        if broken:
            assert row["text"].startswith(head.rstrip()) and rest[-16:] not in row["text"]
        else:
            assert row["text"] == expected, (mode, len(row["text"]), row["text"][len(head) :][:64])
        assert len(c.requests) == first + 1 + int(retry or mode == "prefix")
        assert all(w.get("max_output_tokens", w.get("max_tokens")) == 128 for w in c.requests)
        assert not any(w.get("tools") for w in c.requests[1:])
        events = c.events()
        assert sum(e["kind"] == "source_boundary_retry" for e in events) == int(retry)
        assert sum(e["kind"] == "source_span_selected" for e in events) == int(handle)
        if retry:
            request = c.requests[-1]
            assert replay.public_turns(request.get("input", request.get("messages")))[-2] == (
                "assistant",
                head,
            )
        c.reopen()
        saved = (c.side_rows if side else c.rows)[-1]
        assert saved["status"] == row["status"] and saved["text"] == row["text"]
        exported = c.export(side)
        assert not any(s in exported for s in ("[verbatim-", "[join-", "[copy-"))
        if not broken:
            assert expected in exported and c.ask("Next.", side)["text"] == "OK"
            req = c.requests[-1]
            turns = replay.public_turns(req.get("input", req.get("messages")))
            assert turns[-2] == ("assistant", expected)


GAP_INTENTS = (
    "echo",
    "edited_echo",
    "echo_retry",
    "bad_digit",
    "two_gaps",
    "short_edit",
    "mid_field",
    "mid_literal",
    "near_end",
    "limited_prefix",
    "limited_after",
    "extra_tail",
    "unchanged",
    "bare",
    "implicit_space",
    "wrong_gap",
    "past",
    "omitted",
    "split",
    "leading_zero",
    "at_cut",
    "retry",
    "literal",
    "preserve",
    "mixed",
    "clipped",
    "stale",
    "duplicate",
)


def gap_intent(p, side, mode):
    # Same final line and cut as the failed delivery: an aligned prefix
    # and even a valid literal marker do not prove the edit happened.
    source = " ".join(map(str, range(501, 580)))
    left, right = "565", "566"
    if mode == "leading_zero":
        source = source.replace("565 566", "009 42")
        left, right = "009", "42"
    if mode == "duplicate":
        source += " " + left + " " + right
    pair = left + " " + right
    cut = 96
    if mode in ("echo", "edited_echo", "echo_retry"):
        cut = 184
    if mode in ("mid_field", "mid_literal"):
        cut += 1
    if mode == "near_end":
        cut = source.index("577")
    if mode == "implicit_space":
        cut -= 1
    if mode == "at_cut":
        cut = source.index(pair) + len(left)
    if mode == "past":
        cut = source.index("570 ")
    head, rest = source[:cut], source[cut:]
    instruction = f"不要照抄。仅删除 {left} 与 {right} 之间的空格，保留其余内容。"
    if mode in ("echo", "edited_echo", "echo_retry"):
        instruction = (
            "Delete only the space between 565 and 566. Keep all other characters unchanged. "
            "Return only the result:"
        )
    if mode == "preserve":
        instruction = f"Conserve même cet espace entre {left} et {right}."
    if mode == "leading_zero":
        instruction = f"Entre {left} e {right}, remova somente o espaço."
    prompt = instruction + "\n" + source
    edited = source.replace(pair, left + right, 1)
    expected = source if mode == "preserve" else edited
    omit = mode in ("omitted", "split", "leading_zero", "at_cut", "retry", "echo_retry")
    success = omit or mode in ("literal", "mid_literal", "preserve", "limited_prefix")
    retry = not success or mode in ("retry", "echo_retry", "preserve")
    progress = mode == "limited_prefix"
    drafts = [head]
    if progress or retry:
        drafts.append(source[: cut + 16] if progress else head)

    class Frames(list):
        def __getitem__(self, i):
            if not 1 <= i <= len(drafts):
                return super().__getitem__(i)
            cue = continuation_cue()
            join = re.search(r"\[join-[0-9a-f]{8}\]", cue)[0]
            remove = re.search(r"\[omit-[0-9a-f]{8}\]", cue)
            keep = re.search(r"\[keep-[0-9a-f]{8}\]", cue)
            assert "[verbatim-" not in cue and rest[-12:] not in cue
            if mode in ("echo", "edited_echo") or (mode == "echo_retry" and i == 1):
                # A short replay is not an intentional repeat in a one-gap edit.
                echo = head.rstrip().split()[-1] + " "
                tail = edited[cut:] if mode == "edited_echo" else rest
                return split_reply(p, join + echo + tail)
            if progress:
                if i == 1:
                    return replay.length_stop(p, join + rest[:16])
                return split_reply(p, join + edited[len(drafts[-1]) :])
            if mode == "limited_after":
                return replay.length_stop(p, join + edited[cut:-8])
            if mode == "bad_digit":
                return split_reply(p, join + edited[cut:].replace("570", "579"))
            if mode == "extra_tail":
                return split_reply(p, join + edited[cut:] + " 580")
            if mode == "short_edit":
                return split_reply(p, join + edited[cut:-4])
            if mode == "two_gaps":
                return split_reply(p, join + edited[cut:].replace("552 553", "552553"))
            if mode in ("duplicate", "past", "near_end"):
                assert not remove
                return split_reply(p, "[omit-00000000]" if mode == "duplicate" else join + rest)
            if mode == "bare":
                return split_reply(p, rest)
            if mode == "implicit_space":
                return split_reply(p, re.search(r"\[copy-[0-9a-f]{8}\]", cue)[0] + rest[1:])
            if mode == "wrong_gap":
                return split_reply(p, join + rest.replace("552 553", "552553"))
            if mode == "unchanged" or (i == 1 and retry):
                return split_reply(p, join + rest)
            if mode == "mid_field":
                return split_reply(p, join + rest)
            if mode in ("literal", "mid_literal"):
                return split_reply(p, join + edited[cut:])
            if mode == "preserve":
                return split_reply(p, keep[0])
            token = remove[0]
            if mode == "stale":
                return split_reply(p, token[:-2] + ("1" if token[-2] == "0" else "0") + "]")
            if mode == "mixed":
                return split_reply(p, token + rest)
            if mode == "clipped":
                return replay.length_stop(p, token)
            return split_reply(p, token) if mode == "split" else replay.protocol_reply(p, token)

    plan = Frames([replay.length_stop(p, head)] + [None] * len(drafts))
    if success:
        plan.append(replay.protocol_reply(p, "OK"))
    with replay.case(
        f"gap_intent_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        row = c.ask(prompt, side, "succeeded" if success else "interrupted")
        if success:
            assert row["text"] == expected
        else:
            assert row["text"].startswith(head.rstrip()) and rest[-12:] not in row["text"]
            assert row["turnUsage"]["stopReason"] == "output_limit"
        kinds = [e["kind"] for e in c.events()]
        assert kinds.count("source_boundary_retry") == int(retry)
        assert kinds.count("source_gap_omitted") == int(omit)
        assert kinds.count("source_gap_preserved") == int(mode == "preserve")
        for w, draft in zip(c.requests[1:], drafts, strict=True):
            assert w.get("max_output_tokens", w.get("max_tokens")) == 128 and not w.get("tools")
            assert replay.public_turns(w.get("input", w.get("messages")))[-2] == (
                "assistant",
                draft,
            )
        c.reopen()
        saved = (c.side_rows if side else c.rows)[-1]
        assert (saved["status"], saved["text"]) == (row["status"], row["text"])
        exported = c.export(side)
        assert not any(s in exported for s in ("[omit-", "[keep-", "[join-", "[copy-"))
        if success:
            assert expected in exported and c.ask("Next.", side)["text"] == "OK"
            w = c.requests[-1]
            turns = replay.public_turns(w.get("input", w.get("messages")))
            assert turns[-2] == ("assistant", expected)


def receipts(protocols, sides):
    for p in protocols:
        for side in sides:
            for kind in (
                ("branch", "rewind", "repair") if side else ("fork", "branch", "rewind", "repair")
            ):
                branch(p, side, kind)
            for mode in (
                "exact",
                "plain",
                "partial",
                "changed",
                "repeat",
                "prose",
                "fenced",
                "only",
                "trimmed",
                "stalled",
                "padded_pair",
                "double_pair",
                "confirm_pair",
            ):
                spaced_tail(p, side, mode)
            for mode in ("restart", "literal", "conflict"):
                row_boundary(p, side, mode)
            for mode in ("bare", "exact", "repeat", "padded", "misplaced", "duplicate", "stalled"):
                source_field(p, side, mode)
            for mode in FIELD_CONFLICTS:
                source_field(p, side, mode)
            for mode in DECIMAL_JOINS:
                decimal_join(p, side, mode)
            for mode in GAP_INTENTS:
                gap_intent(p, side, mode)
            for mode in SOURCE_JOINS:
                source_join(p, side, mode)
            for mode in COPY_CASES:
                copy_space(p, side, mode)
            for mode in ("id", "number", "word", "history"):
                unfinished_field(p, side, mode)
            for mode in (
                "confirmed",
                "split",
                "limited",
                "partial",
                "extra",
                "wrong",
                "echo",
                "more",
            ):
                at_boundary(p, side, mode)
            edit(p, side)
            damaged(p, side)
            for crash in (False, True):
                inspect_retry(p, side, crash)


def exercise(cli, protocols, sides):
    replay.args = SimpleNamespace(cli=cli)
    replay.passed = set()
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as replay.server:
        threading.Thread(target=replay.server.serve_forever, daemon=True).start()
        try:
            if protocols:
                receipts(protocols, sides)
            else:
                panel_receipts(holdout.REGRESSION)
                panel_receipts(holdout.FRESH)
                for outcome in ("correct", "keep"):
                    checkpoint(outcome)
        finally:
            replay.server.shutdown()
    return replay.passed


if __name__ == "__main__":
    assert __debug__
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli")
    parser.add_argument("--chat", choices=("main", "side"), help="default: both chats")
    args = parser.parse_args()
    sides = (False, True) if args.chat is None else (args.chat == "side",)
    shared = args.chat != "side"
    # Workspace fixtures own a loopback server and mutable module state.
    # Isolate each transport in a process; run the shared panels just once.
    passed = set()
    with ProcessPoolExecutor(max_workers=len(replay.PROTOCOLS)) as pool:
        jobs = [pool.submit(exercise, args.cli, [p], sides) for p in replay.PROTOCOLS]
        if shared:
            jobs.append(pool.submit(exercise, args.cli, [], sides))
        for job in jobs:
            cases = job.result()
            assert passed.isdisjoint(cases)
            passed.update(cases)
    panels = " and 50 panel checks" if shared else ""
    print(f"Passed {len(passed)} workspace diagnostics{panels}")
