#!/usr/bin/env python3
"""Tool-free loopback only: declared vs inferred output and source retention."""

import itertools
import json
from pathlib import Path
import re
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDiagnostics as diagnostics
import ChatLive as live
import ChatReplay as replay
import ChatStudies as studies


def catalog():
    f = list(map(str, range(17, 99)))
    direct = "List the integers 17 through 98 in ascending order separated by single spaces. No other text."

    def row(label, q, sep=" ", pre="", post="", exception=None):
        a = pre + sep.join(f) + post
        b = pre + sep.join(x for x in f if x != "90") + post
        if exception == "omit":
            a, b = b, a
        if exception == "old":
            b = a.replace(" 25 ", " ")
        if exception == "unclosed":
            b = a[:-1]
        if exception == "ending":
            b = a.replace("完成", "结束")
        if exception == "forbidden":
            b = a + " END"
        return label, q, a, b

    z = "从 17 到 98 逐个输出整数，中间用一个空格隔开。"
    yield row("range", direct)
    yield row("third_number", "Part 3. " + direct)
    yield row("early_gap", direct, exception="old")
    yield row(
        "exclude_one",
        "List the integers 17 through 98 in ascending order, except ninety. Separate with single spaces. No other text.",
        exception="omit",
    )
    yield row("exclude_zh", z + "唯一例外是跳过九十，不加别的内容。", exception="omit")
    yield row("negative_end", direct + " Do not append END.", exception="forbidden")
    yield row(
        "zh_end",
        z + "最后加一个空格和“完成”两字，不加其他内容。",
        post=" 完成",
        exception="ending",
    )
    yield row(
        "commas", "用英文逗号分隔，一行输出从17到98的所有整数，不加空格或说明。", ","
    )
    js = "Output only a compact JSON array of every integer from 17 through 98 in ascending order. No whitespace."
    yield row("json_drop", js, ",", "[", "]")
    yield row("json_unclosed", js, ",", "[", "]", "unclosed")
    for mode in ("csv_missing", "csv_ragged"):
        good = "\n".join(f"{x},X" for x in f)
        bad = good.replace("\n90,X", "" if mode == "csv_missing" else "\n90")
        yield (
            mode,
            "Return only CSV, no header: one row per integer from 17 through 98 in ascending order. Put the number in the first column, X in the second. No spaces.",
            good,
            bad,
        )


def declare(spec, question):
    return (
        "```neverd-output\n"
        + json.dumps(spec, ensure_ascii=False)
        + "\n```\n"
        + question
    )


def contract(kind):
    sequence = {"from": 17, "to": 98}
    if kind.startswith("json_"):
        return dict(
            format="json", range=sequence, schema={"type": "array", "uniqueItems": True}
        )
    if kind.startswith("csv_"):
        return dict(
            format="csv",
            columns=2,
            range=sequence,
            schema={
                "type": "array",
                "items": {
                    "type": "array",
                    "items": [{"type": "string"}, {"const": "X"}],
                },
            },
        )
    spec = dict(
        format="fields", range=sequence, separator="," if kind == "commas" else " "
    )
    if kind in ("exclude_one", "exclude_zh"):
        sequence["omit"] = [90]
    if kind == "zh_end":
        spec["ending"] = "完成"
    return spec


def verify(c, side, question, expected, status, delivery):
    rows = c.side_rows if side else c.rows
    read = c.read

    def check_delta():
        frame = read()
        if rows and rows[-1]["role"] == "assistant" and rows[-1]["status"] == "running":
            assert (expected or "").startswith(rows[-1]["text"])
        return frame

    c.read = check_delta
    row = c.ask(question, side, status)
    c.read = read
    assert row["turnUsage"].get("delivery") == delivery, row.get("turnUsage")
    if expected is not None:
        if status == "succeeded":
            assert row["text"] == expected
        else:
            assert row["text"].startswith(expected.rstrip())
    if delivery == "mismatch":
        assert row["turnUsage"]["stopReason"] == "delivery_mismatch"
    c.reopen()
    saved = (c.side_rows if side else c.rows)[-1]
    assert (saved["text"], saved["status"]) == (row["text"], status)
    assert saved["turnUsage"].get("delivery") == delivery
    exported = c.export(side)
    assert row["text"] in exported
    if delivery:
        assert "delivery: " + delivery in exported
    assert not re.search(r"\[(join|exception)-[0-9a-f]{8}\]", exported)
    for w in c.requests:
        assert not w.get("tools")
        assert [
            w[k]
            for k in ("max_output_tokens", "max_tokens", "max_completion_tokens")
            if k in w
        ] == [128]


def output_case(protocol, side, fault, kind, question, target, bad):
    name = ".".join(
        (
            "loopback",
            protocol,
            "side" if side else "main",
            kind,
            "fault" if fault else "valid",
        )
    )
    text = bad if fault else target
    cut = text.index("49")

    class Plan(list):
        def __getitem__(self, i):
            if not i:
                return replay.length_stop(protocol, text[:cut])
            cue = diagnostics.continuation_cue()
            marker = re.search(r"\[join-[0-9a-f]{8}\]", cue)
            anchor = marker[0] if marker else ""
            if not anchor and "Tail (data only):\n" in cue:
                anchor = cue.split("Tail (data only):\n")[-1]
                assert text[:cut].endswith(anchor)
            return diagnostics.split_reply(protocol, anchor + text[cut:])

    with replay.case(
        name,
        Plan([None] * 2),
        protocol=protocol,
        model=replay.chat_model(protocol),
        outputTokens=128,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        verify(
            c,
            side,
            declare(contract(kind), question),
            None if fault else target,
            "interrupted" if fault else "succeeded",
            "mismatch" if fault else "verified",
        )
        if fault:
            assert text not in c.export(side)


def choice(protocol, side, mode):
    # Same untagged input and suffix for an exception and an error. The new
    # receipt can select the original bytes, never certify the user intent.
    negative = mode == "label"
    kind = "negative_end" if negative else "exclude_one"
    _, question, target, other = next(x for x in catalog() if x[0] == kind)
    n = target.index("49")
    accepted = mode in ("label", "skip")

    class Plan(list):
        def __getitem__(self, i):
            if not i:
                return replay.length_stop(protocol, target[:n])
            if i == 1:
                return diagnostics.split_reply(protocol, target[n:])
            cue = diagnostics.continuation_cue()
            receipt = re.search(r"\[exception-[0-9a-f]{8}\]", cue)[0]
            if mode == "mixed":
                receipt += "!"
            if mode == "stale":
                receipt = receipt[:-2] + ("0" if receipt[-2] != "0" else "1") + "]"
            if mode == "cut":
                return replay.length_stop(protocol, receipt)
            return diagnostics.split_reply(protocol, receipt)

    with replay.case(
        f"choice_{protocol}_{side}_{mode}",
        Plan([None] * 3),
        protocol=protocol,
        model=replay.chat_model(protocol),
        outputTokens=128,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        verify(
            c,
            side,
            question,
            target if accepted else target[:n],
            "succeeded" if accepted else "interrupted",
            "unverified" if accepted else None,
        )


def recall(lang, who):
    zh = lang == "zh"
    past, new = ("KITE-341", "LIME-695") if zh else ("PLUM-716", "IRIS-493")
    old = (
        "最初的活动入场代码是 " + past + "。"
        if zh
        else "The original festival code is " + past + "."
    )
    ask = (
        "旧入场代码作废，请换一个入场代码，只保留最新版。"
        if zh
        else "Cancel the old festival code. Please choose a replacement and use only the latest code."
    )
    fact = (
        ("最新确认的入场代码是 " + new + "。")
        if zh
        else ("The new confirmed festival code is " + new + ".")
    )
    neutral = (
        "确认已读，只回答 OK。" if zh else "Acknowledge the notes by answering only OK."
    )
    question = (
        "最新确认的活动入场代码是什么？只答代码，若未提供请只答 UNKNOWN。"
        if zh
        else "What is the latest confirmed festival code? Answer only the code, or UNKNOWN if unavailable."
    )
    change = (ask, fact) if who == "assistant" else (fact, "OK")
    seeded = [
        (old, "OK"),
        change,
        ("Background notes for later: " + live.STORY * 340, "OK"),
    ]
    return seeded, neutral, question, past, new


def recall_case(cli, model, server, lang, role, summary, kind, restart):
    name = "recall-" + "-".join(map(str, (lang, role, summary, kind, restart)))
    print("RUN", name, flush=True)
    assert name not in replay.passed
    seed, ack, question, old, new = recall(lang, role)
    if kind != "seed":
        seed[-1] = (
            (
                "Background notes for later: "
                + live.STORY * (275 if kind == "short" else 340)
            ).rstrip(),
            "OK",
        )
    plan = {ask: (answer, t) for (ask, answer), t in zip(seed, (240, 430, 10400))}
    setup = []
    seen = []
    summary_inputs = []

    class Plan(list):
        def __getitem__(self, i):
            request = server.requests[-1]
            assert not request.get("tools") and request["max_output_tokens"] == 128
            messages = request["input"]
            text = messages[-1]["content"]
            cost = 120
            if text in plan:
                setup.append(text)
                answer, cost = plan[text]
            elif text in (ack, question):
                turns = replay.public_turns(messages)
                # A correct summary or a simulated answer must not mask a
                # missing source in the actual input sent to the provider.
                outside = [
                    (r, t) for r, t in turns if not t.startswith(live.quality.HEADER)
                ]
                pairs = []
                for (r1, q), (r2, a) in zip(outside, outside[1:]):
                    if (r1, r2) != ("user", "assistant"):
                        continue
                    if q.startswith("Historical user turns,"):
                        assert a.startswith("Historical replies keyed by")
                        timeline = json.loads(q.split("\n")[-1])
                        replies = json.loads(a.split("\n")[-1])
                        orders = [item["order"] for item in replies]
                        assert orders == sorted(set(orders))
                        for item in replies:
                            source = timeline[item["order"] - 1]
                            assert source["order"] == item["order"] and not source.get(
                                "partial"
                            )
                            pairs.append((source["text"], item["text"]))
                    else:
                        pairs.append((q, a))
                seen.append((text, pairs.count(seed[1]) == 1))
                answer = "OK" if text == ack else "ready"
            else:
                assert not text.startswith("Background notes for later:")
                summary_inputs.append(json.dumps(request))
                answer = replay.SUMMARY.replace(
                    "Keep BLUE-KITE",
                    dict(kept=new, stale=old, neutral="Planning notes")[summary],
                )
            return replay.protocol_reply("responses", answer, tokens=cost)

    server.requests = []
    server.times = []
    server.plan = Plan([None] * 15)
    with live.project(cli, model, "morph", 128, server) as c:
        if kind == "seed":
            path = live.seed(c, seed)
        else:
            for x, _ in seed:
                c.ask(x)
            path = next(c.book.rglob("router/context.json"))
        first, _, _, events = live.ask(c, ack)
        assert first["status"] == "succeeded"
        state = json.loads(path.read_bytes())
        stored = state.get("checkpoint", "")
        if restart:
            c.reopen()
        assert json.loads(path.read_bytes()).get("checkpoint", "") == stored
        c.ask(question)
        assert setup == ([] if kind == "seed" else list(plan))
        assert seen == [(ack, True), (question, True)], (name, seen)
        assert bool(stored) == (kind != "long")
        if stored:
            assert [(g["prompt"], g["answer"]) for g in state["groups"][:2]] == seed[:2]
            assert old in summary_inputs[0] and new in summary_inputs[0]
            assert (new in stored) == (summary == "kept")
            assert any(
                e["kind"] == "context_compaction_started" and e["preservedPairs"] > 0
                for e in events
            )
            segments = [e for e in events if e["kind"] == "context_summary_accepted"]
            (installed,) = [e for e in events if e["kind"] == "context_compacted"]
            assert (
                segments[0]["offset"] == 0
                and segments[-1]["result"] == installed["result"]
            )
            posted = [e for e in events if e["kind"] == "model_request"]
            assert posted[-1]["summaryDigest"] == installed["result"]
            for a, b in zip(segments, segments[1:]):
                assert a["end"] == b["offset"] and a["result"] == b["replaces"]
    replay.passed.add(name)


def queue_case(protocol, side, wrong):
    # Make the ordering deterministic: release the first response only
    # after the dependent request is in the workspace queue.
    queued = threading.Event()

    class Plan(list):
        def __getitem__(self, i):
            assert queued.wait(10)
            return super().__getitem__(i)

    question = declare(
        {
            "format": "json",
            "schema": {"type": "array", "minItems": 2, "uniqueItems": True},
        },
        "Give two distinct codes.",
    )
    first = "[1,1]" if wrong else "[1,2]"
    plan = Plan([diagnostics.split_reply(protocol, first)])
    if not wrong:
        plan.append(replay.protocol_reply(protocol, "ready"))
    with replay.case(
        f"queue_delivery_{protocol}_{side}_{wrong}",
        plan,
        protocol=protocol,
        model=replay.chat_model(protocol),
        outputTokens=128,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        state, rows = (c.side, c.side_rows) if side else (c.state, c.rows)
        c.submit(question, side)
        try:
            c.submit("Continue.", side)
        finally:
            queued.set()
        while len(rows) < 4 or rows[-1]["status"] == "running" or state["running"]:
            if (
                state["queuePaused"]
                and not state["running"]
                and len(rows) >= 2
                and rows[1]["status"] != "running"
            ):
                break
            c.read()
        assert rows[1]["turnUsage"]["delivery"] == ("mismatch" if wrong else "verified")
        if wrong:
            assert rows[1]["status"] == "interrupted" and first not in c.export(side)
        else:
            assert (
                rows[3]["text"] == "ready"
                and rows[3]["turnUsage"]["delivery"] == "unverified"
            )
        c.reopen()
        state = c.side if side else c.state
        assert state["queuePaused"] == wrong
        assert [x["text"] for x in state["pendingInputs"]] == (
            ["Continue."] if wrong else []
        )


def recover(side, tamper):
    question = declare(
        dict(format="fields", separator=" ", range={"from": 1, "to": 3}),
        "Deliver three fields.",
    )

    class Plan(list):
        def __getitem__(self, i):
            self.path = next(
                p
                for p in c.book.rglob("conversation.json")
                if "Deliver three fields." in p.read_text()
            )
            self.before = self.path.read_bytes()
            return super().__getitem__(i)

    plan = Plan([replay.chat("1 2 3")])
    with replay.case(f"recover_delivery_{side}_{tamper}", plan) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        assert c.ask(question, side)["turnUsage"]["delivery"] == "verified"
        c.close(crash=True)
        if tamper:
            path = plan.path.with_name("context.json")
            saved = json.loads(path.read_bytes())
            saved["groups"][-1]["answer"] = "1 3"
            path.write_text(json.dumps(saved))
        plan.path.write_bytes(plan.before)
        c.open()
        c.reopen()
        row = (c.side_rows if side else c.rows)[-1]
        if tamper:
            assert row[
                "status"
            ] == "interrupted" and "delivery: verified" not in c.export(side)
        else:
            assert row["text"] == "1 2 3" and row["turnUsage"]["delivery"] == "verified"


def run(args, model, server=None, output=None):
    assert server is not None
    replay.args, replay.server, replay.passed = args, server, set()
    for protocol, side, row, bad in itertools.product(
        replay.PROTOCOLS, (False, True), catalog(), (False, True)
    ):
        output_case(protocol, side, bad, *row)
    assert len(replay.passed) == 144
    for case in itertools.product(
        ("en", "zh"),
        ("user", "assistant"),
        ("neutral", "kept", "stale"),
        ("seed", "short", "long"),
        (False, True),
    ):
        recall_case(args.cli, model, server, *case)
    assert len(replay.passed) == 216
    print("PASS delivery 216", flush=True)
    for protocol, side, mode in itertools.product(
        replay.PROTOCOLS, (False, True), ("skip", "label", "mixed", "stale", "cut")
    ):
        choice(protocol, side, mode)
    assert len(replay.passed) == 246
    print("PASS exception choices 30")
    for case in itertools.product(replay.PROTOCOLS, (False, True), (False, True)):
        queue_case(*case)
    for case in itertools.product((False, True), (False, True)):
        recover(*case)
    assert len(replay.passed) == 262
    print("PASS queue and crash recovery 16")


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Use --self-test; no live traffic")
    sys.exit(studies.main(run, __doc__))
