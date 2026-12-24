#!/usr/bin/env python3
"""On-demand resume, source and request receipts; isolated loopback workspaces."""

from pathlib import Path
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatDelivery import declare
import ChatReplay as replay


def delivery(protocol, side, cap, edit):
    spec = dict(format="fields", separator=" ", range={"from": 1, "to": 3})
    question = declare(spec, "🌳")
    name = f"resume_source_{protocol}_{side}_{cap}_{edit}"
    plan = [replay.protocol_reply(protocol, a) for a in ("1 2 3", "OK")]
    with replay.case(
        name, plan, protocol=protocol, model=replay.chat_model(protocol), outputTokens=cap
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        row = c.ask(question, side)
        assert row["turnUsage"]["delivery"] == "verified"
        c.ask("🌊", side)
        c.invoke("side.setDraft" if side else "setDraft", "draft-private-marker")
        c.reopen()
        view = c.invoke("previewNextContext", side)
        resume = view["resume"]
        assert resume["draft"] and not resume["pending"] and not resume["review"]
        assert "draft-private-marker" not in str(view)
        assert resume["verified"] == 1
        q, a, _, b = view["sources"]
        assert a["delivery"] == "verified" and b["delivery"] == "unverified"
        assert a["timeline"][0]["ranges"] == [dict(first=1, last=1)]
        assert b["timeline"][0]["ranges"] == [dict(first=1, last=3)]
        assert view["contextAttempts"] == b["timeline"]
        if side:
            parent = c.invoke("previewNextContext", False)
            assert not parent["resume"]["verified"] and not parent["sources"]
        if edit:
            key = (q if edit == "user" else a)["id"]
            assert c.invoke("editMessage", key, "🔄", side)
            c.reopen()
            changed = c.invoke("previewNextContext", side)
            assert not changed["resume"]["verified"]
            assert changed["sources"][1]["delivery"] != "verified"
        assert len(c.requests) == 2


def paused_queue(protocol, side):
    captured = threading.Event()

    class Plan(list):
        def __getitem__(self, index):
            assert captured.wait(10)
            return super().__getitem__(index)

    question = declare(dict(format="fields", separator=" ", range={"from": 1, "to": 3}), "🍃")
    plan = Plan([replay.protocol_reply(protocol, "1 1 3")])
    with replay.case(
        f"resume_paused_{protocol}_{side}",
        plan,
        protocol=protocol,
        model=replay.chat_model(protocol),
        outputTokens=128,
    ) as c:
        assert c.invoke("updateToolAccess", "chat-only")
        if side:
            assert c.invoke("createSideChat")
        c.submit(question, side)
        try:
            c.submit("queued-marker", side)
        finally:
            captured.set()
        state = c.side if side else c.state
        while state["running"] or not state.get("queuePaused"):
            c.read()
        c.reopen()
        view = c.invoke("previewNextContext", side)
        assert view["resume"]["paused"] and view["resume"]["pending"] == ["queued-marker"]
        assert not view["resume"]["verified"]
        assert "queued-marker" not in str(view["sources"])
        assert len(c.requests) == 1
        if side:
            assert "queued-marker" not in str(c.invoke("previewNextContext", False))


def compression():
    for mode in ("accepted", "invalid", "busy"):
        replies = ([replay.BUSY] if mode == "busy" else []) + [replay.chat(replay.SUMMARY)]
        if mode == "invalid":
            replies = [replay.chat("private-invalid-summary")] * 2
        with replay.case(
            "resume_compression_" + mode, replay.capacity(False) + replies + [replay.chat("Done")]
        ) as c:
            replay.pressure(c)
            answer = c.ask()
            c.reopen()
            view = c.invoke("previewNextContext", False)
            *earlier, last = view["sources"]
            steps = last["timeline"]
            assert len(steps) == len(replies) + 1
            assert len(view["contextAttempts"]) == 1
            assert view["contextAttempts"] == [steps[-1]]
            for post in steps[:-1]:
                assert post["before"] == 0 and "followup" not in post
                assert not post["unlinked"] and not post["segment"]
                assert post["ranges"][0]["first"] == 1
                assert post["ranges"][-1]["last"] < last["number"] - 1
            assert "private-invalid-summary" not in str(view)
            assert replay.NOTES[0] not in str(steps) and replay.SUMMARY not in str(steps)
            assert steps[-1]["summary"] == (mode != "invalid")
            assert answer["status"] == "succeeded"
            assert view["resume"]["needsOriginal"] == sum(
                r["kind"] not in ("full", "request") and r["branchable"] for r in earlier
            )


def main():
    replay.args = type("Args", (), {"cli": Path(sys.argv[1]).resolve()})
    replay.passed = set()
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        replay.server = server
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for protocol in replay.PROTOCOLS:
                for side in (False, True):
                    paused_queue(protocol, side)
                    for cap in (128, 512):
                        for edit in ("", "user", "assistant"):
                            delivery(protocol, side, cap, edit)
            compression()
        finally:
            server.shutdown()
    print("PASS", len(replay.passed))


if __name__ == "__main__":
    main()
