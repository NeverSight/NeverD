"""Loopback only. Exercise public-chat POSTs, not local profiles or provider accounts."""

from copy import deepcopy
import hashlib
import json

import ChatCalibration as calibration
import ChatLive as live
import ChatReplay as replay

RESOURCE = "insufficient_system_resource"


def resource_stop(stream, mode):
    text = "Visible" if mode == "partial" else " " if mode == "space" else ""
    reason = {"aborted": "aborted", "unknown": "unexpected", "filtered": "content_filter"}.get(
        mode, RESOURCE
    )
    body = replay.chat(text, reason, native=mode == "thinking")
    choice = body["choices"][0]
    message = choice["message"]
    if mode == "refusal":
        message["refusal"] = "No"
    if mode == "error":
        choice["error"] = {"type": "permission_error"}
    if mode == "tool":
        message["tool_calls"] = [
            dict(
                index=0,
                id="test",
                type="function",
                function=dict(name="unavailable", arguments="{}"),
            )
        ]
    if mode == "missing":
        del body["usage"]
    if not stream:
        return body
    choice["delta"] = choice.pop("message")
    return replay.packet(**body) + b"data: [DONE]\n\n"


def resources():
    for side in (False, True):
        for stream in (False, True):
            for mode in (
                "thinking",
                "repeated",
                "partial",
                "space",
                "aborted",
                "unknown",
                "filtered",
                "refusal",
                "tool",
                "error",
                "missing",
            ):
                retry = mode in ("thinking", "repeated", "missing")
                stop = resource_stop(stream, mode)
                plan = [stop]
                if retry:
                    plan.append(stop if mode == "repeated" else replay.chat("OK"))
                with replay.case(
                    f"resource_stop_{side}_{stream}_{mode}",
                    plan,
                    outputTokens=128,
                    policy_test="control",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    row, _, _, events = live.ask(c, "明日の予定", side)
                    retries = [e for e in events if e["kind"] == "model_retry"]
                    assert len(retries) == int(retry)
                    assert all(not p.get("tools") and p["max_tokens"] == 128 for p in c.requests)
                    if retry:
                        assert retries[0]["providerStop"] == RESOURCE and retries[0]["mayBeBilled"]
                        assert c.requests[0] == c.requests[1]
                        assert row["turnUsage"]["recoveryDetail"]["resourceRetry"]
                        assert row["turnUsage"]["phases"]["retry"]["requests"] == 1
                        assert len(row["turnUsage"]["contextAttempts"]) == 2
                        if mode == "repeated":
                            assert row["status"] == "interrupted"
                        else:
                            assert row["status"] == "succeeded" and row["text"] == "OK"
                            assert (c.context(side)["sessionTotals"]["unknown"] > 0) == (
                                mode == "missing"
                            )
                    else:
                        assert row["status"] != "succeeded"
                    before = len(c.requests)
                    c.reopen()
                    assert len(c.requests) == before
                    if mode == "partial":
                        assert "Visible" in (c.side_rows if side else c.rows)[-1]["text"]
                    if mode == "repeated":
                        assert (c.side if side else c.state)["draft"] == "明日の予定"

    for mode in ("shared", "spent", "tools", "cancel", "lost", "followup", "incomplete"):
        stop = resource_stop(True, "thinking")
        plan = dict(
            shared=[replay.BUSY, stop, replay.chat("OK")],
            spent=[replay.BUSY, replay.BUSY, stop],
            tools=[stop],
            cancel=[stop],
            lost=[stop],
            followup=[replay.stream("Visible", "length"), stop],
            incomplete=[stop.split(b"data: [DONE]")[0]],
        )[mode]
        with replay.case(
            "resource_guard_" + mode,
            plan,
            policy_test="" if mode == "tools" else "control",
            outputTokens=128,
        ) as c:
            if mode in ("cancel", "lost"):
                c.submit("OK?")
                assert c.journal("scheduled")["attempt"] == 1
                if mode == "cancel":
                    c.invoke("cancelRun")
                    c.idle()
                c.reopen(crash=mode == "lost")
            else:
                row, _, _, events = live.ask(c, "OK?")
                assert (row["status"] == "succeeded") == (mode == "shared")
                if mode == "tools":
                    assert c.requests[0].get("tools")
                if mode in ("shared", "spent"):
                    retries = [e for e in events if e["kind"] == "model_retry"]
                    assert [r["attempt"] for r in retries] == [1, 2]
                    assert (retries[-1].get("providerStop") == RESOURCE) == (mode == "shared")
                if mode == "followup":
                    assert "Visible" in row["text"]
                c.reopen()


def history():
    original = "First. " + "Quiet. " * 4800 + " Last."
    for protocol in replay.PROTOCOLS:
        for side in (False, True):
            for cap in (128, 512):
                plan = [
                    replay.protocol_reply(protocol, answer, tokens=n)
                    for answer, n in ((original, 112), ("Second.", 11000), ("Third.", 53000))
                ]
                plan += [
                    replay.protocol_reply(protocol, "Start", tokens=1800, limited=True),
                    replay.protocol_reply(protocol, " end"),
                ]
                with replay.case(
                    f"posted_context_{protocol}_{side}_{cap}",
                    plan,
                    protocol=protocol,
                    model=replay.chat_model(protocol),
                    outputTokens=cap,
                    policy_test="control",
                ) as c:
                    if side:
                        assert c.invoke("createSideChat")
                    for prompt in ("One", "Two", "Three", "Four"):
                        row = c.ask(prompt, side)
                    assert row["text"] == "Start end"
                    for wire in c.requests[-2:]:
                        assert original not in str(wire) and "middle omitted" in str(wire)
                    c.reopen()
                    view = c.invoke("previewNextContext", side)
                    assert view["lastAnswer"] == 8 and view["retainedRanges"] == [
                        dict(first=1, last=8, kind="full")
                    ]
                    assert view["projection"]["tokens"] > 10000
                    assert view["contextAttempts"] == row["turnUsage"]["contextAttempts"]
                    a, b = view["contextAttempts"]
                    assert (
                        not a["followup"]
                        and b["followup"]
                        and a["estimatedInput"] != b["estimatedInput"]
                    )
                    for post in (a, b):
                        assert post["ranges"] == [dict(first=1, last=7)] and not post["unlinked"]
                        assert post["omissions"] == [
                            dict(number=2, reason="capacity", omittedCharacters=len(original) - 512)
                        ]
                        assert "Quiet" not in str(post)
                    c.invoke("side.setDraft" if side else "setDraft", "🌱" * 60)
                    after = c.invoke("previewNextContext", side)
                    assert after["projection"]["tokens"] > view["projection"]["tokens"]
                    assert after["contextAttempts"] == [a, b] and original in c.export(side)
                    assert len(c.requests) == 5


def native(cli, server):
    assert server and server.server_address[0] == "127.0.0.1"
    for spec in live.capabilities():
        if spec["service"] != "deepseek":
            continue
        assert spec["evidence"] == "unknown"
        p, alias = spec["protocol"], spec["model"]
        model = dict(model=alias, protocol=p, url=spec["endpoint"])
        print("RUN", f"native_local_{p}_{alias}", flush=True)
        revision = b"fixture-revision"

        def reply(text, limited=False, tokens=112):
            raw = replay.protocol_reply(p, text, limited=limited, tokens=tokens)
            if isinstance(raw, dict):
                return dict(raw, model=revision.decode())
            field = {
                "responses": b'"response": {',
                "chat-completions": b"data: {",
                "messages": b'"message": {',
            }[p]
            return raw.replace(field, field + b'"model":"' + revision + b'",', 1)

        server.requests, server.times = [], []
        server.plan = [reply(""), reply("OK"), reply("One", True), reply(" two")]
        with live.project(cli, model, "deepseek", 128, server) as c:
            first, _, _, events = live.ask(c, "答复")
            assert first["text"] == "OK" and any(e["kind"] == "empty_reply_retry" for e in events)
            c.reopen()
            second, _, _, later = live.ask(c, "Continue")
            assert second["text"] == "One two" and "OK" in str(c.requests[2])
            posts = live.posts(events + later, alias, None, p)
            assert len(c.requests) == len(posts) == 4 and live.within_budget(posts, 128)
            assert [r["limited"] for r in posts] == [False, False, True, False]
            assert all(
                r["providerStop"] == replay.CHAT_STOPS[p][r["limited"]]
                and r["cached"] == 90
                and r["reportedModelHash"] == hashlib.sha256(revision).hexdigest()
                for r in posts
            )
            assert not any(r.get("tools") for r in c.requests)
            c.reopen()
            assert c.rows[-1]["text"] == "One two"
            print(
                "NATIVE",
                json.dumps(
                    dict(
                        model=alias,
                        protocol=p,
                        source="loopback",
                        live="unknown",
                        revision=posts[0]["reportedModelHash"],
                        requested=live.effort_bands(
                            "deepseek", [r["requestedEffort"] for r in posts]
                        ),
                    )
                ),
                flush=True,
            )

        print("RUN", f"native_cold_pair_{p}_{alias}", flush=True)
        samples = []
        for window, tokens in ((32768, 6500), (12288, 630)):
            server.requests, server.times, server.plan = [], [], [reply("OK", tokens=tokens)]
            with live.project(cli, model, "deepseek", 512, server, window=window) as c:
                path = live.seed(c, [("A", "海岸 " * 4300), ("B", "2"), ("C", "3")])
                original = json.loads(path.read_bytes())
                for i, group in enumerate(original["groups"]):
                    group["runId"] = f"seed-{i}"
                path.write_text(json.dumps(original), encoding="utf-8")
                row, _, _, log = live.ask(c, "D")
                assert row["text"] == "OK" and len(server.requests) == 1
                posts = live.posts(log, alias, None, p)
                assert len(posts) == 1 and posts[0]["coldContext"]["reduced"] == (window == 12288)
                assert row["turnUsage"]["contextAttempts"][0]["unlinked"]
                samples.append(
                    dict(
                        source="mock",
                        route=spec["endpoint"],
                        version="loopback",
                        model=alias,
                        protocol=p,
                        posts=posts,
                    )
                )
        (results,) = calibration.report(samples)["buckets"]
        assert results["measured"] == 2 and results["paired"] == 1 and results["shape"] == "mixed"
        assert (
            results["earlyClipRate"] == 1
            and results["overflowRate"] == results["cacheLossTokens"] == 0
        )
        assert "海岸" not in str(samples)


def cold():
    for protocol in replay.PROTOCOLS:
        for text, shape in (
            ("abc", "latin"),
            ("旧記録", "unicode"),
            ("αβz", "mixed"),
            ("123", "numeric"),
        ):
            print("RUN", f"cold_shape_{protocol}_{shape}", flush=True)
            assert (
                calibration.text_shape(
                    dict(messages=[dict(role="user", content=[dict(text=text)])])
                )
                == shape
            )
        for mode in (
            "early",
            "necessary",
            "overflow",
            "no_cache",
            "duplicate",
            "route",
            "revision",
            "changed",
            "alias",
            "build",
            "mock",
            "hash",
            "missing",
        ):
            print("RUN", f"cold_control_{protocol}_{mode}", flush=True)
            meta = dict(fullHash="a" * 64, fullEstimate=10468, reduced=False, trigger=24000)
            full = dict(
                coldContext=meta,
                textShape="mixed",
                reportedModelHash="b" * 64,
                receipt=True,
                cached=300,
                input=9600 if mode == "necessary" else 6300,
                estimatedInput=10468,
                providerStop="stop",
            )
            row = dict(
                source="live",
                version="1",
                route="test",
                protocol=protocol,
                model="original",
                posts=[full],
            )
            other = deepcopy(row)
            cut = other["posts"][0]
            cut.update(cached=70, estimatedInput=1000, input=800)
            cut["coldContext"].update(trigger=9420, reduced=True)
            if mode == "hash":
                cut["coldContext"]["fullHash"] = "f" * 64
            if mode == "revision":
                cut["reportedModelHash"] = "e" * 64
            if mode == "route":
                other["route"] = "other"
            if mode == "alias":
                other["model"] = "alias"
            if mode == "mock":
                other["source"] = "mock"
            if mode == "build":
                other["version"] = "2"
            if mode == "changed":
                cut["reportedModelChanged"] = True
            if mode == "missing":
                cut["reportedModelHash"] = None
            if mode == "no_cache":
                del cut["cached"]
            if mode == "overflow":
                cut.update(contextExceeded=True, receipt=False, failed=True, providerStop=None)
            result = calibration.report([row, other] + ([row] if mode == "duplicate" else []))
            assert result["unversioned"] == int(mode in ("missing", "changed"))
            paired = mode in ("early", "necessary", "no_cache", "overflow")
            assert sum(b["paired"] for b in result["buckets"]) == int(paired)
            if paired:
                (b,) = result["buckets"]
                assert b["overflowRate"] == (0.5 if mode == "overflow" else 0)
                assert b["cacheLossTokens"] == (None if mode in ("overflow", "no_cache") else 230)
                assert b["earlyClipRate"] == int(mode != "necessary")
            else:
                assert all(
                    b["cacheLossTokens"] is None and b["earlyClipRate"] is None
                    for b in result["buckets"]
                )
