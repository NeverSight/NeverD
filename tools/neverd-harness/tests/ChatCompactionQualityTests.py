#!/usr/bin/env python3
"""Use public corrections only; never read a saved model profile."""

import json
from pathlib import Path
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ChatCompaction as quality  # noqa: E402
import ChatHoldout as holdout  # noqa: E402
import ChatLive as live  # noqa: E402
import ChatReplay as replay  # noqa: E402


def schedule(cli, server, task, text, visible, correct):
    name = task["case"]
    print("RUN", f"trace_{name}_{visible}_{correct}", flush=True)
    model = dict(url="https://api.morphllm.com", model=replay.MORPH_FLASH, protocol="responses")
    summary = replay.SUMMARY.replace("Keep BLUE-KITE", text)
    stale = "09:10/P" if name == "schedule-en" else "14:20/西厅"
    answer = task["expected"] if correct else stale
    server.plan = [
        replay.protocol_reply("responses", v) for v in (task["answers"][0], summary, answer)
    ]
    server.requests, server.times = [], []
    with live.project(cli, model, "morph", 1024, server) as c:
        # Exercise the recording path rather than the default all-correct fixture.
        row = holdout.play(c, task, None)
    assert len(server.requests) == 3 and holdout.exact(task, row) == correct
    step = row["trace"][-1]
    item = step["compactionQuality"]
    assert item["link"] == "verified" and item["origin"] == "manual"
    assert item["summary"] == visible and item["retained"] == "both"
    assert item["answerCorrect"] == correct and item["incoming"] == "neither"
    assert item["answer"] == ("current" if correct else "previous")
    assert step["historyChecks"][0]["sourceValid"]
    assert text not in json.dumps(item, ensure_ascii=False)
    return item


def automatic(cli, server):
    # Real capacity-triggered compaction. The verification turn deliberately
    # replaces the checkpoint; it must never overwrite the first receipt.
    routes = (
        (service, protocol, host, alias)
        for (service, protocol), (host, models) in live.ROUTES.items()
        for alias in models
    )
    for service, protocol, host, alias in routes:
        model = dict(url=host, model=alias, protocol=protocol)
        for visible, text in (("current", live.MARK), ("previous", live.OLD_NAME)):
            summary = replay.SUMMARY.replace("Keep BLUE-KITE", text)
            for correct in (False, True):
                print(
                    "RUN",
                    f"trace_auto_{service}_{protocol}_{alias}_{visible}_{correct}",
                    flush=True,
                )

                class Plan(list):
                    def __getitem__(self, index):
                        body = server.requests[-1]
                        last = body.get("input", body.get("messages"))[-1]["content"]
                        if last in (live.QUESTION, live.CHECK):
                            answer = live.MARK if correct else live.OLD_NAME
                            return replay.protocol_reply(protocol, answer)
                        return super().__getitem__(index)

                server.plan = Plan([replay.protocol_reply(protocol, summary)] * 6)
                server.requests, server.times = [], []
                row = live.trial(cli, "fixture", model, service, "compaction", server)
                item = row["turns"]["primary"]["compactionQuality"]
                assert row["passed"] == correct and item["answerCorrect"] == correct
                assert item["link"] == "verified" and item["origin"] == "foreground"
                assert item["summary"] == visible and item["retained"] == "both"
                assert item["answer"] == ("current" if correct else "previous")
                assert ("verification" in row["turns"]) == correct


def controls():
    previous, current = "A-24", "A-248"
    question = "Correction: use NEW-117."
    checkpoint = replay.SUMMARY.replace("Keep BLUE-KITE", "Private note: A-248")
    commit = dict(kind="context_compacted", checkpoint=checkpoint, prepared=True)
    current_row = dict(status="succeeded", text="NEW-117")

    def check(protocol, tag, events, saved, link):
        print("RUN", f"trace_{protocol}_{tag}", flush=True)
        item = quality.observe(
            events, saved, question, current_row, "NEW-117", previous, current, update="NEW-117"
        )
        assert item["link"] == link
        wire = json.dumps(item)
        assert all(s not in wire for s in ("Private note", current, previous, question, "NEW-117"))
        if link == "verified":
            assert item["summary"] == "current" and item["origin"] == "prepared"
            assert item["retained"] == "previous" and item["answerCorrect"]
            assert item["latestInQuestion"] and item["incoming"] == "neither"
        return item

    for protocol in ("responses", "chat-completions"):
        key = "messages" if protocol == "chat-completions" else "input"
        first = dict(role="user", content=quality.HEADER + checkpoint)
        old = dict(role="user", content=previous)
        # Neither hidden reasoning nor assistant echoes are retained user evidence.
        distractor = dict(role="assistant", content=current, reasoning_content="Private note")
        last = dict(role="user", content=question)

        def request(*items):
            return dict(kind="model_request", request={key: list(items)})

        event = request(first, old, distractor, last)
        ok = check(protocol, "commit", [commit, event], checkpoint, "verified")
        again = check(protocol, "retry", [commit, event, event], checkpoint, "verified")
        assert ok["checkpointDigest"] == again["checkpointDigest"] and again["answerRequests"] == 2
        changed = request(dict(first, content=quality.HEADER + replay.SUMMARY), old, last)
        check(
            protocol,
            "different_retry",
            [commit, event, changed],
            checkpoint,
            "mismatch",
        )
        check(protocol, "before", [event, commit], checkpoint, "unknown")
        check(protocol, "missing", [event], checkpoint, "unknown")
        check(protocol, "duplicate", [commit, commit, event], checkpoint, "unknown")
        check(protocol, "saved", [commit, event], replay.SUMMARY, "mismatch")
        check(protocol, "no_wire", [commit], checkpoint, "unknown")
        check(protocol, "prompt", [commit, request(first, old)], checkpoint, "mismatch")
        check(
            protocol,
            "role",
            [commit, request(dict(first, role="assistant"), last)],
            checkpoint,
            "mismatch",
        )
        check(
            protocol,
            "skipped",
            [dict(kind="context_compaction_skipped"), event],
            checkpoint,
            "skipped",
        )
        check(
            protocol,
            "bad_json",
            [dict(commit, checkpoint="bad"), event],
            "bad",
            "unknown",
        )
    for i, (text, previous, current, expected) in enumerate(
        (
            ("A-2480 A-248-X", "A-24", "A-248", "neither"),
            ("109:25;09:100", "09:10", "09:25", "neither"),
            ("From 09:10 to 09:25.", "09:10", "09:25", "both"),
            ("原定西厅，最新更正为南厅。", "西厅", "南厅", "both"),
            ("X318、改为647。", "318", "647", "current"),
        )
    ):
        print("RUN", f"trace_literal_{i}_{expected}", flush=True)
        assert quality.mentions([text], previous, current) == expected


def main(cli):
    controls()
    records = []
    with replay.ThreadingHTTPServer(("127.0.0.1", 0), replay.Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            automatic(cli, server)
            for task in holdout.regression_tasks():
                if not task["case"].startswith("schedule-"):
                    continue
                old, new = holdout.CORRECTIONS[task["case"]]
                for visible, text in (
                    ("current", new),
                    ("previous", old),
                    ("both", old + " -> " + new),
                    ("neither", "Neutral note"),
                ):
                    for correct in (False, True):
                        records.append(schedule(cli, server, task, text, visible, correct))
        finally:
            server.shutdown()
    print("RUN trace_report_legacy", flush=True)
    stats = quality.report([*records, None])
    assert stats["links"] == {"verified": 16, "unknown": 1}
    assert stats["answersBySummary"] == {
        k: {"correct": 2, "incorrect": 2} for k in ("current", "previous", "both", "neither")
    }


if __name__ == "__main__":
    if not __debug__:
        sys.exit("enable assertions")
    main(Path(sys.argv[1]).resolve())
