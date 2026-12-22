#!/usr/bin/env python3
"""Tool-free, local DeepSeek replays at JSON length boundaries."""

import itertools
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDelivery as delivery
import ChatReplay as replay
import ChatStudies as studies


def trials():
    # Same question, cuts and reply sizes as the recorded failure. A restart
    # is indistinguishable from a nested array until the closing delimiters.
    _, prompt, array, _ = next(t for t in delivery.catalog() if t[0] == "json_drop")
    head, cut = array[:28], array[:192]
    end = array[len(cut) :]
    yield "restart", prompt, [head, cut, end], array
    yield "empty_first", prompt, ["", head, cut, end], array
    yield "immediate", prompt, [head, array], array
    yield "cascade", prompt, [head, cut, end[:21], end[21:]], array
    yield "normal", prompt, [head, array[len(head) : 220], array[220:]], array
    yield "anchor", prompt, [head, cut, cut[-24:] + end], array
    yield "budget", prompt, ["", head, cut, end[:-1]], None
    # A correction may only use the original public cursor. No invalid
    # speculative fragment should enter the retry, draft or export.
    yield "reject", prompt, [head, cut, "BAD", "BAD"], None
    yield "repair", prompt, [head, cut, "BAD", array[len(head) - 3 :]], array
    yield "bad_cut", prompt, [head, "BAD,", array[len(head) - 3 :]], array
    yield "bad_twice", prompt, [head, "BAD,", "BAD,"], None

    nested = "出力は JSON のみ。"
    yield "nested", nested, [head, cut, end + "]"], head + array + "]"
    yield "nested_stop", nested, [head, array + "]"], head + array + "]"
    yield "explicit_echo", nested, [head, head[-24:] + cut, end + "]"], head + array + "]"
    yield "short_nested", nested, ["[", "[1,2,", "3]]"], "[[1,2,3]]"
    obj = '{"é":[true,false,null],"下一层":'
    yield "object", nested, [obj, obj + '{"b":', "0}}"], obj + '{"b":0}}'
    yield "object_nested", nested, [obj, obj + '{"b":', "0}}}"], obj + obj + '{"b":0}}}'
    # The generic digit seam remains ambiguous even inside a split escape.
    # Exercise that conservative stop separately from the prefix grammar.
    yield "escape_digits", nested, ['["a', r"\"[,]\u0", '061"]', '061"]'], None
    yield "escape", nested, ['["a', r"\"[,]\u0", 'abc"]'], r'["a\"[,]\u0abc"]'
    yield "numeric_seam", nested, ["[2,", "30", "4]", "4]"], None
    yield "partial_match", nested, ["[1,2,3,", "[1,2,", "4]]"], "[1,2,3,[1,2,4]]"
    yield "exponent", nested, ["[1,", "-3.4e-", "2]"], "[1,-3.4e-2]"
    yield "keyword", nested, ['{"ok":', "tru", "e}"], '{"ok":true}'
    yield "repeated", nested, ["[1,1,", "1,1,", "1]"], "[1,1,1,1,1]"


def check(p, side, name, prompt, fragments, expected):
    last = 2 if name in ("escape_digits", "numeric_seam") else len(fragments) - 1
    plan = [
        replay.protocol_reply(p, part, limited=i < last or name in ("budget", "bad_twice"))
        for i, part in enumerate(fragments)
    ]
    head = next(x for x in fragments if x)
    if name in ("escape_digits", "numeric_seam"):
        head += fragments[1]
    if expected:
        json.loads(expected)
    with replay.case(
        f"json_restart_{p}_{side}_{name}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        delivery.verify(
            c,
            side,
            prompt,
            expected or head,
            "succeeded" if expected else "interrupted",
            "unverified" if expected else None,
        )
        assert len(c.requests) == len(plan) <= 4, (len(c.requests), len(plan))
        row = (c.side_rows if side else c.rows)[-1]
        assert row["text"].partition("\n\n")[0] == (expected or head)
        assert "BAD" not in c.export(side)
        for wire in c.requests:
            assert "BAD" not in str(wire)
        if name in ("restart", "empty_first", "cascade", "anchor", "nested", "budget"):
            wire = c.requests[fragments.index(head) + 2]
            turns = replay.public_turns(wire.get("input", wire.get("messages")))
            assert turns[-2] == ("assistant", fragments[fragments.index(head) + 1])
        retries = [e for e in c.events() if e["kind"] == "structured_suffix_retry"]
        assert len(retries) == int(
            name in ("reject", "repair", "bad_cut", "bad_twice", "escape_digits", "numeric_seam")
        )


def run(args, model, server):
    replay.args, replay.server, replay.passed = args, server, set()
    for p, side in itertools.product(replay.PROTOCOLS, (False, True)):
        for trial in trials():
            check(p, side, *trial)
    assert len(replay.passed) == 144
    print("PASS JSON restart", len(replay.passed))


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Use --self-test; no live traffic")
    sys.exit(studies.main(run, __doc__))
