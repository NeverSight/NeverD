#!/usr/bin/env python3
"""Offline only: an overlap marker cannot authorize a duplicate in a bounded row."""

import itertools
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatDeepSeek as deepseek
import ChatDelivery as delivery
import ChatDiagnostics as diagnostics
import ChatLive as live
import ChatReplay as replay
import ChatStudies as studies


def token(name):
    m = re.search(r"\[" + name + r"-[0-9a-f]{8}\]", diagnostics.continuation_cue())
    return m[0] if m else ""


def queued(cli, server, auto, mode):
    # A reasoning-only cut, a separator cut and a disputed suffix consume
    # the original budget. Test the entire queue, not just the final text.
    name = f"range_echo_queued_{auto}_{mode}"
    print("RUN", name, flush=True)
    p = "responses"
    model = dict(model=replay.MORPH_FLASH, protocol=p, url=live.ROUTES[("morph", p)][0])
    prompt = (
        "Print the integers 1 through 300 in order, separated by spaces, "
        "then the corrected park name. Nothing else."
    )
    expected = live.sequence(300).replace("END", live.MARK)
    head, rest = expected.split("257 ", 1)
    rest = "257 " + rest
    echo = "256 "
    queued = "Repeat exactly: JUNIPER"
    success = mode in ("advance", "marked", "plain")

    class Plan(list):
        step = 0

        def __getitem__(self, i):
            body = server.requests[i]["input"]
            cue = body[-1]["content"]
            if "Rate the reasoning" in str(body):
                return replay.protocol_reply(p, "high")
            if cue == queued:
                return replay.protocol_reply(p, "JUNIPER")
            if cue != prompt and not self.step:
                return replay.protocol_reply(p, replay.SUMMARY.replace("BLUE-KITE", live.MARK))
            self.step += 1
            if self.step <= 2:
                return replay.length_stop(p, "" if self.step == 1 else head)
            if self.step == 3:
                return replay.protocol_reply(p, echo + rest)
            join = token("join")
            answer = {
                "advance": token("keep"),
                "marked": join + rest,
                "plain": rest,
                "duplicate": join + echo + rest,
                "unmarked": echo + rest,
                "mixed": token("keep") + echo + rest,
            }[mode]
            return diagnostics.split_reply(p, answer)

    server.requests, server.times, server.plan = [], [], Plan([None] * 12)
    with live.project(cli, model, "morph", 512, server, effort_judge=auto) as c:
        live.seed(c)
        c.reopen()
        rows = deepseek.submit_pair(c, prompt, queued)
        events = c.events()
        result = deepseek.delivery(c, rows, events, (expected, "JUNIPER"))
        assert c.context()["compactions"] == 1 and server.plan.step == 4
        assert result["boundaryRetries"] == 1
        assert result["status"] == (["succeeded"] * 2 if success else ["interrupted"]), result
        assert result["paused"] == (not success) and result["pending"] == int(not success)
        assert all(not w.get("tools") and w["max_output_tokens"] <= 512 for w in server.requests)
        if success:
            assert result["exact"] == [True, True]
            assert replay.public_turns(server.requests[-1]["input"])[-2] == ("assistant", expected)
        else:
            assert rows[0]["text"].partition("\n\n")[0] == head and result["stop"] == [
                "output_limit"
            ]
        before = [(r["text"], r["status"]) for r in rows]
        c.reopen()
        assert [(r["text"], r["status"]) for r in c.rows[1::2]] == before
    replay.passed.add(name)


def choice(p, side, mode):
    down = mode in ("descending", "desc_repeat", "desc_conflict")
    explicit = mode in ("repeat", "desc_repeat")
    fields = list(range(109, 28, -1) if down else range(13, 94))
    prompt = "109から29まで。" if down else "从十三开始，列出 13 到 93 的整数。"
    if explicit:
        prompt += "四十九だけ二回。" if down else "七十三重复一次。"
    head = " ".join(map(str, fields[:61])) + " "
    last = str(fields[60])
    rest = " ".join(map(str, fields[61:]))
    echo = last + " " + rest
    valid = explicit or mode in ("ascending", "descending", "pair")
    expected = head + (echo if explicit else rest) if valid else head

    class Plan(list):
        def __getitem__(self, i):
            if i != 3:
                return super().__getitem__(i)
            keep, repeat = token("keep"), token("repeat")
            assert keep and repeat
            request = replay.server.requests[-1]
            body = request.get("input", request.get("messages"))
            assert head not in str(body) and rest not in str(body)
            assert last not in re.sub(r"\[[^]]+\]", "", diagnostics.continuation_cue())
            stale = repeat[:-2] + ("1" if repeat[-2] == "0" else "0") + "]"
            if mode == "clipped":
                return replay.length_stop(p, repeat + last)
            answer = {
                "desc_conflict": token("join") + echo,
                "wrong_field": repeat + str(fields[59]),
                "stale": stale + last,
                "mixed": repeat + last + keep,
                "extra": repeat + last + " " + last,
                "padded": repeat + "0" + last,
                "missing": repeat,
                "unsure": "?",
                "clipped_keep": keep,
            }.get(mode, repeat + last if explicit else keep)
            if mode == "clipped_keep":
                return replay.length_stop(p, answer)
            return diagnostics.split_reply(p, answer)

    first = (f"{fields[59]} {last} " if mode == "pair" else "") + echo
    plan = Plan(
        [
            replay.length_stop(p, ""),
            replay.length_stop(p, head),
            diagnostics.split_reply(p, first),
            None,
        ]
    )
    with replay.case(
        f"range_echo_{p}_{side}_{mode}",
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
            "succeeded" if valid else "interrupted",
            "unverified" if valid else None,
        )
        saved = (c.side_rows if side else c.rows)[-1]
        assert saved["text"].partition("\n\n")[0] == expected
        kinds = [e["kind"] for e in c.events()]
        assert kinds.count("source_boundary_retry") == 1
        assert kinds.count("continuation_repeat_selected") == int(explicit)
        assert kinds.count("continuation_echo_skipped") == int(valid and not explicit)
        assert not re.search(r"\[(keep|repeat)-[0-9a-f]{8}\]", c.export(side))


def run(args, model, server=None, output=None):
    assert server is not None
    replay.args, replay.server, replay.passed = args, server, set()
    for auto in (True, False):
        for mode in ("duplicate", "advance", "marked", "plain", "unmarked", "mixed"):
            queued(args.cli.resolve(), server, auto, mode)
    for p, side in itertools.product(replay.PROTOCOLS, (False, True)):
        for mode in (
            "ascending",
            "descending",
            "repeat",
            "desc_repeat",
            "pair",
            "desc_conflict",
            "wrong_field",
            "stale",
            "mixed",
            "extra",
            "padded",
            "missing",
            "unsure",
            "clipped",
            "clipped_keep",
        ):
            choice(p, side, mode)
    assert len(replay.passed) == 102
    print("PASS range echo", len(replay.passed))


if __name__ == "__main__":
    if "--self-test" not in sys.argv:
        sys.exit("Use --self-test; no live traffic")
    sys.exit(studies.main(run, __doc__))
