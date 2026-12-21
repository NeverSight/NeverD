#!/usr/bin/env python3
"""Loopback only: completed-but-short numeric runs and clipped, unresolved edits."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDiagnostics as diagnostics
import ChatReplay as replay
import ChatStudies as studies

RUNS = (
    "short",
    "skip",
    "repeated",
    "fused",
    "changed_digit",
    "early_label",
    "overrun",
    "no_label",
    "cut_before_label",
    "terminal_extra",
    "reasoning",
    "retry_bad",
    "retry_short",
    "partial_field",
    "after_space",
    "valid",
    "descending",
    "no_label_required",
    "irregular",
    "extra_bounds",
    "text_fixture",
)
EDITS = ("clipped", "late", "wrong", "mixed", "unchanged", "keep", "stale")


def marker(name):
    match = re.search(r"\[" + name + r"-[0-9a-f]{8}\]", diagnostics.continuation_cue())
    return match[0] if match else None


def check(p, side, mode, question, plan, draft, expected, retries):
    with replay.case(
        f"bounded_{p}_{side}_{mode}",
        plan,
        protocol=p,
        outputTokens=128,
        model="text-fixture" if mode == "text_fixture" else replay.chat_model(p),
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        rows = c.side_rows if side else c.rows
        # Reject invalid text even if a subsequent workspace refresh
        # might hide the first wrong delta from the final transcript.
        original = c.read
        seen = []

        def read():
            msg = original()
            if (
                rows
                and rows[-1]["role"] == "assistant"
                and rows[-1]["status"] == "running"
            ):
                seen.append(rows[-1]["text"])
            return msg

        c.read = read
        status = "succeeded" if expected is not None else "interrupted"
        row = c.ask(question, side, status)
        c.read = original
        assert all((expected or draft).startswith(s) for s in seen)
        if expected is not None:
            assert row["text"] == expected
        else:
            assert row["text"].startswith(draft.rstrip())
            assert row["turnUsage"]["stopReason"] == "output_limit"
        events = [e["kind"] for e in c.events()]
        assert events.count("source_boundary_retry") == retries
        assert events.count("source_gap_omitted") == int(mode in ("clipped", "late"))
        assert events.count("source_gap_preserved") == int(mode == "keep")
        for wire in c.requests:
            limits = ("max_output_tokens", "max_tokens", "max_completion_tokens")
            assert [wire[k] for k in limits if k in wire] == [128]
            assert not wire.get("tools")
        assert len(c.requests) == len(plan) <= 4
        c.reopen()
        saved = (c.side_rows if side else c.rows)[-1]
        assert (saved["status"], saved["text"]) == (status, row["text"])
        exported = c.export(side)
        if expected:
            assert expected in exported
        assert not re.search(r"\[(join|omit|keep|copy)-[0-9a-f]{8}\]", exported)


def sequence(p, side, mode):
    question = "从 17 数到 98，最后写 FIN。"
    fields = list(map(str, range(17, 99)))
    if mode == "descending":
        question = "De 98 à 17, puis FIN."
        fields.reverse()
    if mode == "irregular":
        fields[3] = "18"
    if mode == "extra_bounds":
        question = "17 → 98, omit group 66."
    draft = " ".join(fields[:31])
    if mode in ("cut_before_label", "terminal_extra"):
        draft = " ".join(fields) + " "
    if mode == "after_space":
        draft += " "
    if mode == "partial_field":
        draft = draft[:-1]
    expected = " ".join(fields) + " FIN"
    if mode == "no_label_required":
        question, expected = "17 → 98", " ".join(fields)
    elif mode in ("irregular", "extra_bounds", "text_fixture"):
        expected = expected.replace(" 66 ", " ")
    rest = expected[len(draft) :]
    bad = {
        "short": rest[:15],
        "retry_short": rest[:15],
        "cut_before_label": "FI",
        "terminal_extra": "99 FIN",
        "early_label": rest[:15] + " FIN",
        "repeated": rest.replace(" 66 ", " 66 66 "),
        "fused": rest.replace(" 66 ", "66 "),
        "changed_digit": rest.replace(" 66 ", " 16 "),
        "overrun": rest.replace(" FIN", " 99 FIN"),
        "no_label": rest.removesuffix(" FIN"),
        "descending": rest.replace(" 35 ", " "),
    }.get(mode, rest.replace(" 66 ", " "))
    retry = mode not in (
        "valid",
        "partial_field",
        "no_label_required",
        "irregular",
        "extra_bounds",
        "text_fixture",
    )
    fail = mode in ("retry_bad", "retry_short")
    initial = (
        [replay.length_stop(p, "")] if mode in ("reasoning", "retry_short") else []
    )
    initial.append(replay.length_stop(p, draft))

    class Frames(list):
        def __getitem__(self, i):
            if i < len(initial):
                return super().__getitem__(i)
            if i == len(initial):
                return diagnostics.split_reply(p, bad if retry else rest)
            join = marker("join")
            assert join
            return diagnostics.split_reply(p, join + (bad if fail else rest))

    plan = Frames(initial + [None] * (1 + int(retry)))
    check(p, side, mode, question, plan, draft, None if fail else expected, int(retry))


def gap(p, side, mode):
    # The initial suffix fits three windows, but not two. A clipped
    # literal passed the gap. Only verified pre-gap bytes count on retry.
    source = " ".join(map(str, range(701, 780)))
    draft = source[:55]
    before, after = ("765", "766") if mode != "late" else ("768", "769")
    instruction = f"Remove the one space between {before} and {after}."
    if mode == "keep":
        instruction = f"Preserve the space between {before} and {after}."
    edited = source.replace(before + " " + after, before + after)
    wanted = (
        edited if mode in ("clipped", "late") else source if mode == "keep" else None
    )
    receipts = []

    class Frames(list):
        def __getitem__(self, i):
            if not i:
                return super().__getitem__(i)
            omit, join = marker("omit"), marker("join")
            assert join and not marker("verbatim")
            if i == 1:
                assert omit
                receipts.append(omit)
                prefix = (source if mode in ("keep", "unchanged") else edited)[
                    len(draft) : -8
                ]
                if mode == "wrong":
                    prefix = prefix.replace("726", "729")
                return replay.length_stop(p, join + prefix)
            if mode == "wrong":
                assert not omit
                answer = receipts[0]
            else:
                assert omit and omit != receipts[0]
                answer = {
                    "mixed": omit + " 745",
                    "stale": receipts[0],
                    "keep": marker("keep"),
                    "unchanged": join + source[len(draft) :],
                }.get(mode, omit)
            return diagnostics.split_reply(p, answer)

    plan = Frames([replay.length_stop(p, draft), None, None])
    check(p, side, mode, instruction + "\n" + source, plan, draft, wanted, 1)


def run(args, model, server=None, output=None):
    assert server is not None
    replay.args, replay.server, replay.passed = args, server, set()
    for p in replay.PROTOCOLS:
        for side in (False, True):
            for mode in RUNS:
                sequence(p, side, mode)
            for mode in EDITS:
                gap(p, side, mode)
    print("PASS bounded", len(replay.passed))


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Use --self-test; no live traffic")
    sys.exit(studies.main(run, __doc__))
