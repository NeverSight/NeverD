#!/usr/bin/env python3
"""Short DeepSeek drafts: source alignment, bounded reselection and whole-word stops."""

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
    match = re.search(r"\[" + kind + r"-[0-9a-f]{8}\]", diagnostics.continuation_cue())
    return match[0] if match else ""


def check(p, side, name, plan, prompt, expected, success, retries):
    with replay.case(
        f"exact_{p}_{side}_{name}", plan, protocol=p, model=replay.chat_model(p), outputTokens=128
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        delivery.verify(
            c,
            side,
            prompt,
            expected,
            "succeeded" if success else "interrupted",
            "unverified" if success else None,
        )
        assert sum(e["kind"] == "source_boundary_retry" for e in c.events()) == retries
        assert not re.search(r"\[(verbatim|copy|done|omit)-[0-9a-f]{8}\]", c.export(side))
        assert len(c.requests) <= 4


def source(p, side, mode):
    line = " ".join(map(str, range(501, 580)))
    cut = {"inside": 14, "pair": 8, "digit": 15, "fr": 32, "padded": 32}.get(mode, 16)
    prompt = "Copy this line exactly, preserving all spaces:"
    if cut == 32:
        prompt = "Recopie cette ligne à l’identique en conservant toutes les espaces :"
    if mode == "edit":
        prompt = "删除 565 和 566 之间的空格，其他字符不变。"
    if mode == "oversize":
        line += " 008" * 64
    head, rest = line[:cut], line[cut:]
    once = mode in ("select", "inside", "pair", "digit", "edit", "literal")
    broken = mode in ("reject", "stale", "mixed", "clipped", "damaged", "oversize")
    expected = head if broken else line
    if mode == "edit":
        expected = line.replace("565 566", "565566")
    first = []

    class Replies(list):
        def __getitem__(self, i):
            if not i:
                return super().__getitem__(i)
            join, copy = marker("join"), marker("verbatim")
            if i == 1:
                first.append(copy)
                if mode == "edit":
                    assert not copy and marker("omit")
                    return diagnostics.split_reply(p, marker("omit"))
                if once:
                    assert copy
                    return diagnostics.split_reply(p, join + rest if mode == "literal" else copy)
                if mode == "prefix":
                    return replay.length_stop(p, join + rest[:192])
                # The English sample advanced 16 -> 252 after a space
                # and the previous two fields were generated twice.
                overlap = " " if mode == "padded" else head[-9:]
                chunk = rest[: 252 - cut - len(overlap)]
                if mode == "damaged":
                    chunk = chunk.replace("521", "021")
                return replay.length_stop(
                    p, (join if mode in ("echo", "fr") else "") + overlap + chunk
                )

            wire = replay.server.requests[-1]
            turns = replay.public_turns(wire.get("input", wire.get("messages")))
            if mode == "prefix":
                assert turns[-2] == ("assistant", head + rest[:192])
                return diagnostics.split_reply(p, join + rest[192:])
            if mode == "echo" and turns[-2] != ("assistant", head):
                # Old behavior: a marked, clipped overlap became part of
                # the next draft. Continuing it would complete a wrong row.
                return diagnostics.split_reply(p, line[243:])
            if mode == "fr" and not copy:
                return diagnostics.split_reply(p, join + "988")
            assert turns[-2] == ("assistant", head)
            if mode in ("damaged", "oversize"):
                assert not copy and bool(first[0]) == (mode == "damaged")
                return diagnostics.split_reply(p, join + "988")
            assert first[0] and copy and copy != first[0]
            if mode == "clipped":
                return replay.length_stop(p, copy)
            reply = {
                "reject": join + rest[8:],
                "stale": first[0],
                "mixed": copy + "!",
                "corrected": join + rest,
            }.get(mode, copy)
            return diagnostics.split_reply(p, reply)

    retry = not once and mode != "prefix"
    plan = Replies([replay.length_stop(p, head), None])
    if not once:
        plan.append(None)
    check(p, side, mode, plan, prompt + "\n" + line, expected, not broken, int(retry))


def word(p, side, mode):
    prompt, draft = "确认已读，只回答 OK。", "OK"
    if mode == "unicode":
        prompt, draft = "Réponds uniquement ÉTÉ.", "ÉTÉ"
    if mode == "digit":
        prompt, draft = "Finish with 1234.", "123"
    if mode == "partial":
        prompt, draft = "End with WATERFALL.", "WATER"
    rest = {"digit": "4", "partial": "FALL", "longer": " and more"}.get(mode, "")
    answer = "No" if mode == "changed" else draft + rest
    broken = mode in ("changed", "limited")
    last = (
        replay.length_stop(p, answer) if mode == "limited" else diagnostics.split_reply(p, answer)
    )
    requests = []

    class Replies(list):
        def __getitem__(self, i):
            if i == 1:
                wire = replay.server.requests[-1]
                requests.append(replay.public_turns(wire.get("input", wire.get("messages"))))
            return super().__getitem__(i)

    plan = Replies([replay.length_stop(p, draft), last])
    check(p, side, "word_" + mode, plan, prompt, draft + rest, not broken, 0)
    # An independent full answer is not the echo asked for by a tail cue.
    assert (("assistant", draft) in requests[0]) == (mode in ("digit", "partial"))


def run(args, model, server=None, output=None):
    assert server is not None
    replay.args, replay.server, replay.passed = args, server, set()
    for p, side in itertools.product(replay.PROTOCOLS, (False, True)):
        for mode in (
            "echo",
            "reject",
            "fr",
            "padded",
            "corrected",
            "stale",
            "mixed",
            "clipped",
            "damaged",
            "oversize",
            "prefix",
            "literal",
            "select",
            "inside",
            "pair",
            "digit",
            "edit",
        ):
            source(p, side, mode)
        for mode in ("confirm", "unicode", "changed", "limited", "longer", "digit", "partial"):
            word(p, side, mode)
    assert len(replay.passed) == 144
    print("PASS exact 144")


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Use --self-test; no live traffic")
    sys.exit(studies.main(run, __doc__))
