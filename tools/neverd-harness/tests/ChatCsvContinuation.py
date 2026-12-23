#!/usr/bin/env python3
"""Offline DeepSeek CSV continuation tests with the original 128-token cap."""

import itertools
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDelivery as delivery
import ChatDiagnostics as diagnostics
import ChatReplay as replay
import ChatStudies as studies


def trials():
    kind, question, target, bad = next(t for t in delivery.catalog() if t[0] == "csv_missing")
    head = target[:14]
    # The first two sizes match the observed cutoff and no-progress receipt.
    # The restart can itself hit the limit. Reproduce the last row exactly.
    yield "cut", question, head, [target[:214], target[210:]], target
    yield "bad_cursor", question, head, [target[:214], "ZZ,X" + target[214:]], None
    declared = delivery.declare(delivery.contract(kind), question)
    yield "contract", declared, head, [target[:214], target[210:]], target
    yield "missing", declared, head, [bad[:214], bad[210:]], None

    prompt = "CSV のみを出力してください。"
    head = "水,1\n月,2"
    tail = '\n"火,水",3'
    yield "whole", prompt, head, [head + tail], head + tail
    yield "repeated", prompt, head, [head + "\n" + head], head + "\n" + head
    yield "changed", prompt, head, ["水,1\n月,3" + tail], None
    yield "moved", prompt, head, [" " + head + tail], None
    yield "suffix", prompt, head, [tail], None
    yield "stalled", prompt, head, [head], None
    yield "ragged", prompt, head, [head + "\n火"], None
    yield "unclosed", prompt, head, [head + '\n"火,3'], None
    yield "stale", prompt, head, [head + "\n{},3"], None
    yield "clipped_stale", prompt, head, [head + "\n{},3"], None
    for name, first, rest in [
        ("quoted", 'a,b\n"q\nx', '""y",2'),
        ("crlf", "a,b\r\nc,", " d\r\ne,f"),
        ("threshold", "x,1\n" * 5 + "y,2\n", "z,3"),
    ]:
        yield name, prompt, first, [first + rest], first + rest
    # Existing useful, unframed, and incomplete responses are not restarts.
    yield "advance", prompt, head, [], head + tail
    yield "literal", prompt, head, [], head + tail
    yield "cut_marker", prompt, head, [], None


def check(p, side, name, prompt, head, corrections, expected):
    class Plan(list):
        def __getitem__(self, i):
            if i == 0:
                return replay.length_stop(p, head)
            if i == 1:
                self.marker = re.search(r"\[join-[0-9a-f]{8}\]", diagnostics.continuation_cue())[0]
                if name == "cut_marker":
                    return replay.length_stop(p, self.marker)
                if expected and not corrections:
                    return diagnostics.split_reply(
                        p, ("" if name == "literal" else self.marker) + expected[len(head) :]
                    )
                return diagnostics.split_reply(p, self.marker)
            text = corrections[i - 2].replace("{}", self.marker)
            return replay.protocol_reply(
                p, text, limited=i + 1 < len(self) or name == "clipped_stale"
            )

    plan = Plan([None] * (2 + len(corrections)))
    with replay.case(
        f"csv_resume_{p}_{side}_{name}",
        plan,
        protocol=p,
        model=replay.chat_model(p),
        outputTokens=128,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        declared = name in ("contract", "missing")
        draft = corrections[0] if name == "bad_cursor" else head
        verdict = "unverified" if expected else None
        if declared:
            verdict = "verified" if expected else "mismatch"
        delivery.verify(
            c,
            side,
            prompt,
            expected if declared else expected or draft,
            "succeeded" if expected else "interrupted",
            verdict,
        )
        assert len(c.requests) == len(plan) <= 4
        retries = [e for e in c.events() if e["kind"] == "structured_suffix_retry"]
        assert len(retries) == int(bool(corrections))
        if not expected and not declared:
            row = (c.side_rows if side else c.rows)[-1]
            assert row["text"].partition("\n\n")[0] == draft.rstrip()
        for i, wire in enumerate(c.requests[2:]):
            assert plan.marker not in str(wire)
            turns = replay.public_turns(wire.get("input", wire.get("messages")))
            assistant = [s for role, s in turns if role == "assistant"]
            if i:
                prefix = corrections[0]
                assert assistant == [prefix[: prefix.rindex("\n") + 1]]
            else:
                assert not assistant


def run(args, model, server):
    replay.args, replay.server, replay.passed = args, server, set()
    for p, side in itertools.product(replay.PROTOCOLS, (False, True)):
        for trial in trials():
            check(p, side, *trial)
    assert len(replay.passed) == 120
    print("PASS CSV continuation", len(replay.passed))


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Use --self-test; no live traffic")
    sys.exit(studies.main(run, __doc__))
