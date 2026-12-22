#!/usr/bin/env python3
"""Loopback only: review intact generated ranges and expire an optional judge."""

import itertools
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDelivery as delivery
import ChatDiagnostics as diagnostics
import ChatReplay as replay
import ChatStudies as studies


def selector(name):
    match = re.search(r"\[" + name + r"-[0-9a-f]{8}\]", diagnostics.continuation_cue())
    return match[0] if match else ""


def ranges():
    # Include the observed 0, 192, 53 cut pattern, plus other bounds, cuts
    # and spellings. These are provider responses, not parsing rules.
    questions = {name: prompt for name, prompt, *_ in delivery.catalog()}
    yield "zh", questions["exclude_zh"], 17, 98, 192, "90"
    yield "en", questions["exclude_one"], 17, 98, 192, "90"
    yield "keep", questions["range"], 17, 98, 192, None
    yield "desc", "De 96 à 14 sans le vingt.", 96, 14, 191, "20"
    yield "first", "Von 21 bis 99 ohne siebzig.", 21, 99, 147, "70"
    yield "join", "Del 31 al 99 salvo el ochenta.", 31, 99, 146, "80"
    yield "partial", "33から99まで、八十七を除く。", 33, 99, 145, "87"
    yield "digits", "Da 45 a 123 senza centodieci.", 45, 123, 156, "110"
    yield "shorter", "120 到 55，略過六十。", 120, 55, 152, "60"
    yield "last_private", "От 17 до 92, кроме девяноста одного.", 17, 92, 192, "91"
    yield "arabic", "من 30 إلى 99 باستثناء ثمانين.", 30, 99, 120, "80"
    yield "korean", "20부터 99까지 구십을 빼고.", 20, 99, 147, "90"
    for mode in (
        "missing",
        "stale",
        "mixed",
        "padding",
        "clipped",
        "unclear",
        "out_of_range",
        "endpoint",
        "published",
        "two",
        "echo",
        "exhausted",
        "split_field",
    ):
        yield mode, questions["exclude_zh"], 17, 98, 220 if mode == "split_field" else 192, False


def review(p, side, mode, prompt, start, end, cut, omitted):
    step = 1 if start < end else -1
    fields = list(map(str, range(start, end + step, step)))
    sequence = " ".join(fields)
    draft, rest = sequence[:cut], sequence[cut:]
    accepted = omitted is not False
    expected = " ".join(x for x in fields if x != omitted) if accepted else draft
    assert expected.startswith(draft)
    exhausted = mode == "exhausted"

    class Plan(list):
        def __getitem__(self, i):
            if i < 2:
                return super().__getitem__(i)
            if i == 2:
                if exhausted:
                    return replay.length_stop(p, draft[96:])
                marker = selector("join") if mode in ("partial", "split_field", "join") else ""
                return diagnostics.split_reply(p, marker + rest)
            if exhausted:
                return diagnostics.split_reply(p, rest)
            keep, omit = selector("keep"), selector("omit")
            if not keep or not omit:
                return replay.protocol_reply(p, "?")
            if mode == "clipped":
                return replay.length_stop(p, omit + "90")
            stale = omit[:-2] + ("1" if omit[-2] == "0" else "0") + "]"
            reply = {
                "missing": "90",
                "stale": stale + "90",
                "mixed": omit + "90" + keep,
                "padding": omit + "090",
                "unclear": "?",
                "out_of_range": omit + "999",
                "endpoint": omit + "98",
                "published": omit + "52",
                "split_field": omit + "0",
                "two": omit + "90 91",
                "echo": rest,
            }.get(mode, omit + str(omitted) if omitted else keep)
            return diagnostics.split_reply(p, reply)

    plan = Plan(
        [
            replay.length_stop(p, ""),
            replay.length_stop(p, draft[:96] if exhausted else draft),
            None,
            None,
        ]
    )
    with replay.case(
        f"range_review_{p}_{side}_{mode}",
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
            expected,
            "succeeded" if accepted else "interrupted",
            "unverified" if accepted else None,
        )
        kinds = [event["kind"] for event in c.events()]
        assert kinds.count("source_boundary_retry") == int(not exhausted)
        assert kinds.count("continuation_range_kept") == int(omitted is None)
        assert kinds.count("continuation_field_omitted") == int(bool(omitted))
        assert not re.search(r"\[(keep|omit)-[0-9a-f]{8}\]", c.export(side))
        if not exhausted:
            request = c.requests[-1]
            messages = request.get("input", request.get("messages"))
            assert draft not in str(messages) and rest not in str(messages)
            assert prompt in str(messages) and selector("keep") and selector("omit")


def judge(p, side, mode):
    # Exercise the transport deadline, not a synthetic label returned by the model.
    denied = mode in ("denied", "payment")
    stop = denied or mode == "other"
    answer = replay.protocol_reply(p, "OK")
    plan = [(403 if mode == "denied" else 402, "denied")] if denied else ["slow_error:0"]
    if not stop:
        plan.append(answer)
    with replay.case(
        f"intent_judge_{p}_{side}_{mode}",
        plan,
        protocol=p,
        model="other-model" if mode == "other" else replay.chat_model(p),
        timeoutSeconds=1,
        outputTokens=512,
        capabilities=dict(effort=dict(supported_levels=["low", "medium", "high"])),
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        question = "上次确认的标记是什么？"
        status = "failed" if denied else "interrupted" if stop else "succeeded"
        row = c.ask(question, side, status)
        events = c.events()
        kinds = [e["kind"] for e in events]
        assert kinds.count("effort_judge_request") == 1
        assert kinds.count("model_request") == int(not stop)
        assert "model_retry" not in kinds
        (receipt,) = [e for e in events if e["kind"] == "effort_judge_response"]
        assert receipt["decision"] == "fallback"
        if not denied:
            assert receipt["timeoutStage"] == "before_headers" and receipt["requestMs"] > 0
        if not stop:
            assert row["text"] == "OK"
            usage = row["turnUsage"]
            assert usage["effort"]["reason"] == "fallback"
            assert all(usage["phases"][phase]["requests"] == 1 for phase in ("judge", "answer"))
            limits = ("max_output_tokens", "max_tokens", "max_completion_tokens")
            assert [r[k] for r in c.requests for k in limits if k in r] == [128, 512]
            assert all(not r.get("tools") for r in c.requests)
            c.reopen()
            assert (c.side_rows if side else c.rows)[-1]["text"] == "OK"
            assert not (c.side if side else c.state)["queuePaused"]


def run(args, model, server=None, output=None):
    assert server is not None
    replay.args, replay.server, replay.passed = args, server, set()
    for p, side in itertools.product(replay.PROTOCOLS, (False, True)):
        for args in ranges():
            review(p, side, *args)
        for mode in ("timeout", "denied", "payment", "other"):
            judge(p, side, mode)
    assert len(replay.passed) == 174
    print("PASS intent review", len(replay.passed))


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Use --self-test; no live traffic")
    sys.exit(studies.main(run, __doc__))
