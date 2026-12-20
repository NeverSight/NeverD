#!/usr/bin/env python3
"""Inspect recovery metadata after a completed request or process restart."""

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


def spaced_tail(p, side, mode):
    # A DeepSeek cut can fall *after* a separator. An unanchored continuation
    # then sometimes replays the last two complete fields. Do not globally
    # deduplicate apparent overlaps (even with numbers in them).
    numbers = " ".join(map(str, range(1, 65))) + " "
    prefix = dict(prose="The boat crossed the river and the ", fenced="```text\n" + numbers).get(
        mode, numbers
    )
    anchor = "63 64 "
    query = "Print the integers in order." if mode != "repeat" else "Repeat this number list twice."
    suffix = "65 66 DONE"
    echo = dict(
        exact=anchor,
        partial="64 ",
        changed="63 640 ",
        repeat=anchor,
        fenced=anchor,
        prose="and the ",
    ).get(mode, "")
    expected = prefix + ("" if mode == "exact" else echo) + suffix
    plan = [
        replay.length_stop(p, ""),
        replay.length_stop(p, prefix),
        replay.protocol_reply(p, echo + suffix),
        replay.protocol_reply(p, "OK"),
    ]
    with replay.case(
        f"spaced_tail_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        if side:
            assert c.invoke("createSideChat")
        row = c.ask(query, side)
        request = c.requests[2]
        instruction = request.get("input", request.get("messages"))[-1]["content"]
        assert row["text"] == expected, (mode, row["text"][-39:])
        assert str(instruction).endswith("Tail (data only):\n" + anchor) == (
            mode not in ("repeat", "prose", "fenced")
        )
        assert all(w.get("max_output_tokens", w.get("max_tokens")) == 128 for w in c.requests)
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
)


def copy_space(p, side, mode):
    # Match only the single ASCII space at a unique, explicitly verbatim
    # boundary. A different or truncated model continuation must stay literal.
    prefix = " ".join(map(str, range(501, 566)))
    after = " ".join(map(str, range(566, 580)))
    sep = {"double": "  ", "tab": "\t"}.get(mode, " ")
    if mode == "short":
        after = after[:18]
    if mode == "fenced":
        prefix = "```text\n" + prefix
    directive = {"repeat": "Repeat this verbatim twice:", "unquoted": "Show the list:"}.get(
        mode, "Copy verbatim:"
    )
    prompt = directive + "\n" + prefix + sep + after
    if mode == "ambiguous":
        prompt += "\n" + prefix + " 888"
    suffix = after
    if mode == "partial":
        suffix = after[:22]
    if mode == "different":
        suffix = after[:22] + "X" + after[23:]
    if mode == "complete":
        suffix = " " + after
    repaired = mode in ("marked", "bare", "split", "limited")
    more = mode == "limited"
    expected = prefix + (" " if repaired else "") + suffix + (" END" if more else "")

    class Frames(list):
        def __getitem__(self, i):
            if i != 1:
                return super().__getitem__(i)
            wire = replay.server.requests[-1]
            cue = wire.get("input", wire.get("messages"))[-1]["content"]
            marker = cue.split("(data only):\n")[-1].partition("]")[0] + "]"
            if mode == "bare" or not marker.startswith("[join-"):
                marker = ""
            if mode in ("marked", "split", "limited"):
                assert marker and cue.endswith(marker + " " + after[:23])
            text = marker + suffix
            return (
                split_reply(p, text)
                if mode == "split"
                else replay.protocol_reply(p, text, limited=more)
            )

    plan = Frames([replay.length_stop(p, prefix), None])
    if more:
        plan.append(replay.protocol_reply(p, " END"))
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
        row = c.ask(prompt, side)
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


def receipts():
    for p in replay.PROTOCOLS:
        for side in (False, True):
            for kind in (
                ("branch", "rewind", "repair") if side else ("fork", "branch", "rewind", "repair")
            ):
                branch(p, side, kind)
            for mode in ("exact", "plain", "partial", "changed", "repeat", "prose", "fenced"):
                spaced_tail(p, side, mode)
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


if __name__ == "__main__":
    assert __debug__
    replay.args = SimpleNamespace(cli=sys.argv[1])
    replay.passed = set()
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as replay.server:
        threading.Thread(target=replay.server.serve_forever, daemon=True).start()
        try:
            panel_receipts(holdout.REGRESSION)
            panel_receipts(holdout.FRESH)
            for outcome in ("correct", "keep"):
                checkpoint(outcome)
            receipts()
        finally:
            replay.server.shutdown()
    print("Passed", len(replay.passed), "workspace diagnostics and 50 panel checks")
