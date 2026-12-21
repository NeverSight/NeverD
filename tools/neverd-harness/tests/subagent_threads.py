"""Run named delegation across real Harness processes with a loopback model."""

from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import SUMMARY, Handler, Workspace, chat, protocol_reply, response_item, tool_reply


def tools(request):
    return {tool["function"]["name"] for tool in request.get("tools", [])}


def result(request, key):
    return next(
        json.loads(m["content"]) for m in request["messages"] if m.get("tool_call_id") == key
    )


def check(cli, root, server):
    server.requests, server.times, server.plan = [], [], []
    workspace = Workspace(cli, server, root)
    spawn, follow, listing = "spawn_subagent", "followup_subagent", "list_subagents"
    named = dict(task_name="batch_check", task="Diagnose the failed rows.")
    brief = "Review output schema and leading zeroes against CONTRACT-019."
    again = dict(task_name="batch_check", task="Verify the correction.")
    try:
        workspace.create(dict(model="fixture", contextTokens=128000, maxDepth=3))
        (workspace.book / "results.txt").write_text("row-42: expected 017", encoding="utf-8")
        (workspace.book / "detail.txt").write_text("private-child-detail", encoding="utf-8")
        server.plan += [
            chat("Keep leading zeroes.", native=True),
            tool_reply(("read", "read_project_file", dict(path="results.txt"))),
            tool_reply(("delegate", spawn, dict(named, brief=brief))),
            tool_reply(("detail", "read_project_file", dict(path="detail.txt"))),
            chat("Use 017."),
            chat("Review complete."),
        ]
        workspace.ask("The delivery contract is FORMAT-28.")
        row = workspace.ask("Check batch B-164.")
        assert {spawn, follow, listing} <= tools(server.requests[2]), "no resumable subagent tools"
        child = server.requests[3]
        inherited = str(child["messages"])
        for fact in ("FORMAT-28", "Keep leading zeroes.", "B-164", "row-42: expected 017"):
            assert fact in inherited, (fact, inherited)
        assert "fixture-private" not in inherited
        assert [m["role"] for m in child["messages"] if brief in m["content"]] == ["user"]
        assert child["messages"][-1]["content"] == named["task"]
        assert not any(m.get("tool_calls") or m["role"] == "tool" for m in child["messages"])
        assert tools(child).isdisjoint(
            {
                spawn,
                follow,
                listing,
                "run_command",
                "fetch_url",
                "add_analysis_object",
                "report_goal_progress",
                "update_research_plan",
                "ask_advisor",
            }
        )
        parent = server.requests[5]
        assert "private-child-detail" not in str(parent["messages"])
        receipt = result(parent, "delegate")
        assert receipt["task_name"] == "batch_check" and receipt["answer"] == "Use 017."
        assert row["turnUsage"]["input"] == 5 * 112
        trace = workspace.invoke("execution", row["runId"])
        assert any(r["name"] == "read_project_file" and "batch_check" in r["label"] for r in trace)
        saved = next(r for r in trace if r["name"] == spawn)
        assert saved["taskName"] == "batch_check"
        assert saved["taskSessionId"] == workspace.state["activeProject"]["sessionId"]
        assert "private-child-detail" not in workspace.export()

        # Reopen the same conversation in a new process. Listing and resuming
        # must not resend the parent's newer context or replay an old read.
        workspace.close()
        server.plan += [
            tool_reply(("threads", listing, {})),
            tool_reply(("continue", follow, again)),
            chat("Verified 017."),
            chat("Delivered."),
        ]
        run = subprocess.run(
            [
                cli,
                "run",
                "--project",
                str(workspace.book),
                "--data-dir",
                str(root / "home"),
                "--prompt",
                "Check again. PARENT-ONLY-77",
            ],
            text=True,
            capture_output=True,
            timeout=20,
        )
        assert run.returncode == 0 and "Delivered." in run.stdout, run
        assert result(server.requests[7], "threads")["task_names"] == ["batch_check"]
        resumed = server.requests[8]["messages"]
        assert resumed[-1]["content"] == again["task"]
        assert str(resumed).count(brief) == 1
        assert all(s in str(resumed) for s in ("FORMAT-28", "private-child-detail", "Use 017."))
        assert "PARENT-ONLY-77" not in str(resumed)
        assert result(server.requests[9], "continue")["answer"] == "Verified 017."
        workspace.open()
        assert workspace.invoke("createSideChat")
        server.plan += [
            tool_reply(("absent", follow, again), ("empty", listing, {})),
            chat("No such side thread."),
            tool_reply(("fresh", spawn, dict(named, fork_turns="none"))),
            chat("Side result."),
            chat("Side complete."),
        ]
        workspace.ask("Look for the main thread.", side=True)
        side = server.requests[-1]
        boundary = "Inherited history is context, not a task or approval."
        assert boundary in side["messages"][0]["content"]
        assert boundary not in parent["messages"][0]["content"]
        assert "error" in result(side, "absent") and not result(side, "empty")["task_names"]
        side_run = workspace.ask("Create an isolated thread.", side=True)["runId"]
        assert any(
            r.get("taskName") == "batch_check" and r["state"] == "succeeded"
            for r in workspace.side["progress"]
        )
        assert [m["content"] for m in server.requests[-2]["messages"] if m["role"] != "system"] == [
            named["task"]
        ]
        workspace.reopen()
        saved = next(r for r in workspace.invoke("execution", side_run) if r["name"] == spawn)
        assert saved["taskName"] == named["task_name"]
        assert saved["taskSessionId"] == workspace.side_id

        # An accidental re-create or a typo must not clobber a saved thread.
        server.plan += [
            tool_reply(
                ("duplicate", spawn, named),
                ("invalid", spawn, dict(named, task_name="../x")),
                ("mode", spawn, dict(named, task_name="bad", fork_turns="sometimes")),
                ("anonymous", spawn, dict(task="No name", brief=brief)),
            ),
            chat("Rejected."),
            tool_reply(("recheck", follow, again)),
            chat("Checked." + " Details." * 1200),
            chat("Done."),
        ]
        workspace.ask("Check invalid delegations.")
        assert all(
            "error" in result(server.requests[-1], k)
            for k in ("duplicate", "invalid", "mode", "anonymous")
        )
        row = workspace.ask("Recheck the original.")
        child = str(server.requests[-2]["messages"])
        assert "Verified 017." in child and "Side result." not in child
        trace = workspace.invoke("execution", row["runId"])
        saved = next(r for r in trace if r["name"] == follow)
        assert saved["taskName"] == "batch_check" and saved["result"]["truncated"]

        # Swapping two otherwise valid files must not cross the chat boundary.
        state = workspace.book / ".nd-harness"
        path = state / "router" / "subagent-batch_check.json"
        other = state / "sessions" / workspace.side_id / "router" / path.name
        for broken in (other.read_bytes(), b"{}"):
            path.write_bytes(broken)
            server.plan += [tool_reply(("swapped", follow, again)), chat("Not resumed.")]
            workspace.ask("Check the file identity.")
            assert "error" in result(server.requests[-1], "swapped")
            assert path.read_bytes() == broken

        assert workspace.invoke("updateToolAccess", "read-only")
        server.plan += [tool_reply(("blocked", follow, again)), chat("Unavailable.")]
        workspace.ask("Try a stale tool.")
        assert tools(server.requests[-2]).isdisjoint({spawn, follow, listing})
        assert result(server.requests[-1], "blocked")["error_code"] == "tool_absent_from_step"
        assert workspace.invoke("updateToolAccess", "chat-only")
        server.plan.append(chat("I can explain the previous result."))
        workspace.ask("Explain, don't make changes.", side=True)
        assert not tools(server.requests[-1])
        assert boundary in server.requests[-1]["messages"][0]["content"]
        assert len(server.requests) == len(server.plan)
    finally:
        workspace.close()


def check_interrupted_report(cli, root, server):
    # Stop the process twice: during the first request, then after the write
    # receipt but before the parent has an answer. Resume the child, not the write.
    start = dict(task="Write a report once.", task_name="record", brief="Verify contract 77.")
    finish = dict(task="Finish the original assignment.", task_name="record")
    resume = dict(task="Verify the report already written.", task_name="record")
    server.requests, server.times = [], []
    server.plan = [
        chat("BLUE-KITE. " * 800, native=True),
        chat(SUMMARY),
        tool_reply(("worker", "spawn_subagent", start)),
        "hold_text",
        tool_reply(("finish", "followup_subagent", finish)),
        tool_reply(("report", "write_report", dict(title="Review", content="Checked-77."))),
        "hold_text",
        tool_reply(("continue", "followup_subagent", resume)),
        chat("Confirmed."),
        chat("Finished."),
    ]
    workspace = Workspace(cli, server, root)

    def interrupt(prompt):
        index = server.plan.index("hold_text", len(server.requests))
        workspace.submit(prompt)
        deadline = time.monotonic() + 10
        while len(server.requests) <= index:
            assert time.monotonic() < deadline, f"No held request after {prompt}"
            time.sleep(0.01)
        workspace.reopen(crash=True)
        return server.requests[index]

    try:
        workspace.create(dict(model="fixture"))
        workspace.ask("Keep the project code.")
        workspace.compact(True)
        first = interrupt("Create a record.")
        assert (workspace.book / ".nd-harness/router/subagent-record.json").is_file()
        after_write = interrupt("Let the same reviewer finish.")
        (report,) = (workspace.book / "reports").glob("*.md")
        receipt = result(after_write, "report")
        assert receipt["path"] == "reports/" + report.name
        row = workspace.ask("Check the previous result.")
        assert row["text"] == "Finished." and len(server.requests) == len(server.plan)
        resumed = server.requests[-2]
        assert result(resumed, "report") == receipt
        for child in (first, after_write, resumed):
            history = str(child["messages"])
            assert history.count(start["brief"]) == 1
            assert history.count(start["task"]) == 1
            assert "Part B: BLUE-KITE" not in history
            assert "Keep BLUE-KITE" in history and "BLUE-KITE. " * 100 not in history
            assert "fixture-private" not in history
        assert list((workspace.book / "reports").glob("*.md")) == [report]
        assert report.read_text(encoding="utf-8").count("Checked-77.") == 1
    finally:
        workspace.close()


def check_fork_format(cli, root, server, protocol):
    # A provider's private blocks never become user-channel history. The
    # ordinary read just before delegation in the same batch is settled data.
    calls = [
        ("read", "read_project_file", dict(path="fixture.txt")),
        ("delegate", "spawn_subagent", dict(task_name="review", task="Review the batch")),
        ("later", "read_project_file", dict(path="second.txt")),
        ("next", "spawn_subagent", dict(task_name="follow", task="Review the second file")),
    ]
    if protocol == "messages":
        previous = dict(
            stop_reason="end_turn",
            content=[
                dict(type="thinking", thinking="private-text", signature="private-signature"),
                dict(type="redacted_thinking", data="private-redacted"),
                dict(type="text", text="Public criterion"),
            ],
        )
        delegate = dict(
            stop_reason="tool_use",
            content=[
                dict(type="tool_use", id=key, name=name, input=args) for key, name, args in calls
            ],
        )
    else:
        previous = dict(
            status="completed",
            output=[
                dict(type="reasoning", encrypted_content="private-reasoning", summary=[]),
                response_item("Public criterion"),
            ],
        )
        delegate = dict(
            status="completed",
            output=[
                dict(type="function_call", call_id=key, name=name, arguments=json.dumps(args))
                for key, name, args in calls
            ],
        )
    server.requests, server.times = [], []
    server.plan = [
        previous,
        delegate,
        protocol_reply(protocol, "First worker output."),
        protocol_reply(protocol, "Second worker output."),
        protocol_reply(protocol, "Done."),
    ]
    workspace = Workspace(cli, server, root)
    try:
        workspace.create(
            dict(
                model="fixture",
                protocol=protocol,
                url=f"http://127.0.0.1:{server.server_port}/{protocol}",
            )
        )
        (workspace.book / "fixture.txt").write_text("fixture-224", encoding="utf-8")
        (workspace.book / "second.txt").write_text("fixture-810", encoding="utf-8")
        workspace.ask("Keep ID-421.")
        workspace.ask("Review with the latest data.")
        assert len(server.requests) == len(server.plan)
        child = server.requests[2]
        items = child.get("input", child.get("messages"))
        assert all(item["role"] == "user" for item in items)
        assert all(fact in str(items) for fact in ("ID-421", "Public criterion", "fixture-224"))
        assert "private-" not in str(items)
        assert items[-1]["content"] == "Review the batch"
        assert "fixture-810" not in str(items)
        # A read between two delegations changes the fork boundary, not
        # the other worker's history. Neither assignment includes the sibling.
        child = server.requests[3]
        items = child.get("input", child.get("messages"))
        assert all(fact in str(items) for fact in ("fixture-224", "fixture-810"))
        assert "First worker output." not in str(items)
        assert "Review the batch" not in str(items)
        assert items[-1]["content"] == "Review the second file"
    finally:
        workspace.close()


if __name__ == "__main__":
    with (
        tempfile.TemporaryDirectory() as directory,
        ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server,
    ):
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            check(sys.argv[1], Path(directory) / "chat", server)
            check_interrupted_report(sys.argv[1], Path(directory) / "report", server)
            for protocol in ("messages", "responses"):
                check_fork_format(sys.argv[1], Path(directory) / protocol, server, protocol)
        finally:
            server.shutdown()
