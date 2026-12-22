#!/usr/bin/env python3
"""Hold back HTTP headers during optional chat compaction, on loopback only."""

from concurrent.futures import ThreadPoolExecutor
import itertools
import json
from pathlib import Path
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatLive as live
import ChatReplay as replay


def exercise(cli, protocol, mode):
    side = mode in ("queue", "margin", "cancel")
    cold = mode == "cold"
    cap = 1024 if cold else 128
    recover = cold or mode == "queue"
    timeout = 1 if mode == "transport" else live.TIMEOUT
    model = "text-fixture" if mode == "other" else replay.chat_model(protocol)
    question = live.QUESTION if cold else replay.QUESTION
    answer = live.MARK if cold else replay.TAIL
    started = threading.Event()
    release = threading.Event()
    failures = {"auth": (401, "denied"), "payment": (402, "denied"), "busy": (429, "120")}

    class Plan(list):
        def __getitem__(self, index):
            response = super().__getitem__(index)
            if response is None:
                started.set()
                release.wait(live.TIMEOUT)
                return replay.protocol_reply(protocol, replay.SUMMARY)
            return response

    plan = Plan()
    if not cold:
        # Exercise the measured input guard as well as the uncalibrated v1 case.
        final = 63750 if mode == "margin" else 53000
        for tokens in (18000, 32000, final):
            plan.append(replay.protocol_reply(protocol, "Noted.", tokens=tokens))
    plan.append(failures.get(mode))
    if recover:
        plan.append(replay.protocol_reply(protocol, answer))
    if mode == "queue":
        plan.append(replay.protocol_reply(protocol, "OK"))

    with (
        tempfile.TemporaryDirectory() as root,
        replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server,
    ):
        server.requests, server.times, server.plan = [], [], plan
        threading.Thread(target=server.serve_forever, daemon=True).start()
        c = replay.Workspace(cli, server, Path(root).resolve())
        try:
            c.create(
                dict(
                    model=model,
                    protocol=protocol,
                    url=f"http://127.0.0.1:{server.server_port}/{protocol}",
                    contextTokens=live.WINDOW if cold else 64000,
                    timeoutSeconds=timeout,
                    outputTokens=cap,
                )
            )
            assert c.invoke("updateToolAccess", "chat-only")
            if cold:
                path = live.seed(c)
            else:
                if side:
                    assert c.invoke("createSideChat")
                for note in replay.NOTES:
                    c.ask(note.rstrip(), side)
            state, rows = (c.side, c.side_rows) if side else (c.state, c.rows)
            first = len(rows)
            c.submit(question, side)
            if mode in ("queue", "cancel"):
                assert started.wait(10)
                if mode == "cancel":
                    c.invoke("side.cancel")
                else:
                    c.submit(replay.RULE, side)
            # Briefly idle between consecutive rows does not mean the queue drained.
            if mode == "queue":
                while len(rows) < first + 4 or rows[-1]["status"] == "running":
                    assert not state["queuePaused"]
                    c.read()
            c.idle(side)
            row = rows[first + 1]
            events = [e for e in c.events() if e.get("runId") == row["runId"]]
            kinds = [e["kind"] for e in events]
            assert kinds.count("context_summary_request") == 1, (mode, kinds)
            assert "context_compacted" not in kinds and "model_retry" not in kinds
            assert len(c.requests) == len(plan), (protocol, mode, row["status"], len(c.requests))
            assert kinds.count("model_request") == int(recover)
            assert not any(r.get("tools") for r in c.requests)
            if mode == "cancel":
                assert "context_preflight_timeout" not in kinds and row["status"] != "succeeded"
                return
            if mode not in failures:
                (clock,) = live.preflight_trace(events)
                assert clock["stage"] == "before_headers"
                assert clock["budgetMs"] == min(30000, timeout * 1000)
                if mode != "transport":
                    assert clock["deadline"]
            if not recover:
                status = "failed" if mode in ("auth", "payment") else "interrupted"
                assert row["status"] == status and state["draft"] == question
                return

            (skip,) = [e for e in events if e["kind"] == "context_compaction_skipped"]
            assert skip["reason"] == "preflight_deadline" and skip["cause"] == "transient"
            assert row["status"] == "succeeded" and row["text"] == answer
            phases = row["turnUsage"]["phases"]
            assert phases["summary"]["requests"] == phases["answer"]["requests"] == 1
            assert not state["queuePaused"] and not state["pendingInputs"]
            request = c.requests[1 if cold else 4]
            assert phases["summary"]["incomplete"] and not phases["answer"]["incomplete"]
            for wire in c.requests:
                limit = wire.get(
                    "max_output_tokens", wire.get("max_tokens", wire.get("max_completion_tokens"))
                )
                assert limit == cap
            messages = request.get("input", request.get("messages"))
            original = (
                live.BASE_TURNS if cold else [(note.rstrip(), "Noted.") for note in replay.NOTES]
            )
            public = [
                (role, text) for pair in original for role, text in zip(("user", "assistant"), pair)
            ]
            assert replay.public_turns(messages) == [*public, ("user", question)]
            if cold:
                groups = json.loads(path.read_bytes())["groups"]
                assert [(g["prompt"], g["answer"]) for g in groups] == [
                    *original,
                    (question, answer),
                ]
            else:
                assert rows[-1]["status"] == "succeeded" and rows[-1]["text"] == "OK"
            c.reopen()
            after = c.side_rows if side else c.rows
            assert after[-3 if side else -1]["text"] == answer
            if side:
                assert after[-1]["text"] == "OK"
            assert len(c.requests) == len(plan)
        finally:
            release.set()
            c.close()
            server.shutdown()


def cases():
    modes = ("cold", "queue", "other", "margin", "transport", "cancel", "auth", "payment", "busy")
    return itertools.product(modes, replay.PROTOCOLS)


if __name__ == "__main__":
    if not __debug__ or len(sys.argv) != 3 or sys.argv[2] != "--self-test":
        sys.exit("Use CLI --self-test; loopback only")
    cli = Path(sys.argv[1]).resolve()
    # Each instance owns a separate server, client and temporary workspace.
    # Exercise real 30-second deadlines concurrently without altering production timers.
    with ThreadPoolExecutor(max_workers=6) as pool:
        tests = [(m, p, pool.submit(exercise, cli, p, m)) for m, p in cases()]
        for mode, protocol, test in tests:
            print(f"RUN summary_deadline_{protocol}_{mode}", flush=True)
            test.result()
    print("PASS summary deadlines", len(tests))
