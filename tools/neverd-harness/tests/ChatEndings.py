#!/usr/bin/env python3
"""Loopback: a word mentioned after a range is not a required output field."""

import itertools
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDelivery as delivery
import ChatDiagnostics as diagnostics
import ChatReplay as replay
import ChatStudies as studies


def marker(kind):
    return re.search(r"\[" + kind + r"-[0-9a-f]{8}\]", diagnostics.continuation_cue())[
        0
    ]


def ending(protocol, side, mode):
    # Reproduce the observed cuts (0, 192, 53) with synthetic follow-ups.
    # Only lengths, not the original retry text, were recorded live.
    _, question, numbers, _ = next(
        row for row in delivery.catalog() if row[0] == "negative_end"
    )
    label = "END"
    cut = 192
    if mode == "descending":
        question = "De 98 à 17. Ne termine pas par ÉTÉ."
        numbers = " ".join(map(str, range(98, 16, -1)))
        cut -= 1
    elif mode == "inside":
        question = "从 17 数到 98。请不要在结尾写 ΩΜΕΓΑ。"
        cut -= 2
    elif mode in ("append", "wrong", "mixed", "early"):
        label = "ALPHA"
        question = f"17 → 98, puis {label}."
    draft, suffix = numbers[:cut], numbers[cut:]
    literal = mode in ("literal", "descending", "inside")
    bad = mode in (
        "mixed",
        "stale",
        "clipped",
        "wrong",
        "gap",
        "early",
        "edited",
        "padding",
    )
    expected = numbers + (" " + label if mode == "append" else "")

    class Replies(list):
        def __getitem__(self, i):
            if i < 2:
                return super().__getitem__(i)
            join = marker("join")
            if i == 2:
                if mode == "gap":
                    return diagnostics.split_reply(
                        protocol, join + suffix.replace(" 87 ", " ")
                    )
                if mode == "early":
                    return diagnostics.split_reply(protocol, join + suffix[:-3])
                return diagnostics.split_reply(
                    protocol, (join if literal else "") + suffix
                )
            if mode in ("early", "gap"):
                return diagnostics.split_reply(protocol, join + suffix[:-3])
            receipt = marker("exception")
            if mode == "clipped":
                return replay.length_stop(protocol, receipt)
            answer = {
                "echo": join + suffix,
                "framed": join + " " + suffix,
                "append": join + " " + label,
                "wrong": join + " " + label[:-1],
                "mixed": receipt + "!",
                "stale": receipt[:-2] + ("1" if receipt[-2] == "0" else "0") + "]",
                "edited": join + suffix.replace(" 87 ", " 86 "),
                "padding": join + "  " + suffix,
            }.get(mode, receipt)
            return diagnostics.split_reply(protocol, answer)

    plan = Replies(
        [replay.length_stop(protocol, ""), replay.length_stop(protocol, draft), None]
    )
    if not literal:
        plan.append(None)
    with replay.case(
        f"ending_{protocol}_{side}_{mode}",
        plan,
        protocol=protocol,
        outputTokens=128,
        model=replay.chat_model(protocol),
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        delivery.verify(
            c,
            side,
            question,
            draft if bad else expected,
            "interrupted" if bad else "succeeded",
            None if bad else "unverified",
        )
        events = [e["kind"] for e in c.events()]
        assert events.count("source_boundary_retry") == int(not literal)


def run(args, model, server=None, output=None):
    assert server is not None
    replay.args, replay.server, replay.passed = args, server, set()
    modes = (
        "framed",
        "literal",
        "descending",
        "inside",
        "echo",
        "keep",
        "append",
        "wrong",
        "stale",
        "clipped",
        "mixed",
        "early",
        "gap",
        "edited",
        "padding",
    )
    for case in itertools.product(replay.PROTOCOLS, (False, True), modes):
        ending(*case)
    assert len(replay.passed) == 90
    print("PASS endings 90")


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Use --self-test; no live traffic")
    sys.exit(studies.main(run, __doc__))
