#!/usr/bin/env python3
"""Replay a workbench conversation against HandoffTests' real local broker."""

from contextlib import contextmanager
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Handler, Workspace, response_item


@contextmanager
def conversation(cli, home, context):
    with subprocess.Popen(
        [cli, "serve", "--stdio", "--data-dir", str(home), "--language", "en"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8",
    ) as process:
        def send(**request):
            process.stdin.write(json.dumps(request) + "\n")
            process.stdin.flush()

        def until(*types):
            while True:
                message = json.loads(process.stdout.readline())
                if message["type"] in types:
                    return message
                assert message["type"] != "error", message["text"]

        counter = 0

        def invoke(method, *arguments):
            nonlocal counter
            counter += 1
            send(command="invoke", id=counter, method=method, arguments=arguments)
            return counter

        send(command="initialize", protocol=1, mode="workbench", context=context)
        ready = until("ready")
        assert ready["modelControls"] is True
        yield invoke, until, ready
        process.stdin.close()
        assert process.wait(timeout=10) == 0


def inspect(invoke, until, key, *, open_here=False, session=""):
    # Correlate replies even when the caller has not read the responses
    # for preceding fire-and-forget commands. Neither operation may emit
    # an unsolicited navigation event: the UI might have moved on.
    request = invoke("locateEvidence" if open_here else "previewEvidence", session, key)
    while True:
        reply = until("response", "navigate")
        assert reply["type"] == "response", reply
        if reply["id"] == request:
            return reply["result"]


def local_chats(cli, root, context):
    # New and history are local project operations. No model, attachment
    # or shared settings are required. The original session has an empty ID.
    home = root / "local"
    home.mkdir()
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready.get("chatControls") and ready["session"] == ""
        assert not (home / "workbench").exists()
        invoke("listChats")
        choices = until("chats")
        assert choices["active"] == "" and len(choices["items"]) == 1
        assert not (home / "workbench").exists()
        invoke("newChat", "")
        choices = until("chats")
        second = choices["active"]
        assert second and len(choices["items"]) == 2
        assert all(set(row) == {"id", "title", "number", "pinned"} for row in choices["items"])
        invoke("renameChat", second, "Sketch & notes")
        assert until("chats")["items"][0]["title"] == "Sketch & notes"
        invoke("pinChat", second, True)
        assert until("chats")["items"][0]["pinned"]
        invoke("switchChat", second, "not-a-chat")
        assert not until("error")["running"]
        invoke("switchChat", second, "")
        assert until("chats")["active"] == ""
        # Stale UI commands may not rename or edit a different chat.
        invoke("renameChat", second, "No")
        assert not until("error")["running"]
        invoke("switchChat", "", second)
        assert until("chats")["active"] == second
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["session"] == second and ready["number"] == 2
        assert ready["title"] == "Sketch & notes"
        invoke("listChats")
        rows = until("chats")["items"]
        assert rows[0]["title"] == "Sketch & notes" and rows[0]["pinned"]
        invoke("pinChat", second, False)
        assert not until("chats")["items"][0]["pinned"]
    assert not (home / "config.json").exists()


def run(cli, root, server, context, attachment):
    local_chats(cli, root, context)
    server.requests, server.times = [], []
    # Both an unmapped address and a real function with no incoming references
    # can give a complete, successful, empty page. Only the latter is a target.
    reads = [
        dict(type="function_call", call_id=f"read{i}", name=tool,
             arguments=json.dumps(dict(address=address)))
        for i, (tool, address) in enumerate((
            ("read_disassembly", "ValidatePacket"),
            ("read_disassembly", "0x100"),
            ("list_xrefs", "0x180200000"),
            ("list_xrefs", "ValidatePacket"),
        ))
    ]
    server.plan = [dict(status="completed", output=[item])
                   for item in (*reads, response_item("Read complete."))]
    workspace = Workspace(cli, server, root)
    workspace.create(dict(protocol="responses", model="mock", timeoutSeconds=30,
                          url=f"http://127.0.0.1:{server.server_port}/responses"))
    workspace.close()
    home = root / "home"
    with conversation(cli, home, context) as (invoke, until, ready):
        options = ready["options"]
        assert set(options) == {"model", "effort", "levels"}
        assert options["model"] == "mock" and options["levels"][0] == ""
        assert not server.requests and not (home / "workbench").exists()
        invoke("prepare", attachment)
        assert until("analysis_ready")["options"] == options

        # Saving a different model in the standalone dialog must reach the
        # next request without re-attaching the worker or saving a local pick.
        path = home / "config.json"
        settings = json.loads(path.read_text(encoding="utf-8"))
        # Do not advertise a profile that the normal workspace loader rejects.
        path.write_text(json.dumps(dict(settings, version=-1)), encoding="utf-8")
        invoke("modelOptions")
        assert until("model_options")["options"] == {} and not server.requests
        settings["model"].update(model="second", reasoningEffort="low",
                                 capabilities={"effort": {"supported_levels": ["low", "high"]}})
        path.write_text(json.dumps(settings), encoding="utf-8")
        expected = dict(model="second", effort="low", levels=["", "low", "high"])
        invoke("modelOptions")
        assert until("model_options")["options"] == expected
        invoke("refreshModel")
        assert until("analysis_ready")["options"] == expected
        invoke("send", "Unsupported setting", context, "xhigh")
        assert not until("error")["running"] and not server.requests
        # A rejected submission already has a terminal error. A trailing
        # idle state would clear the error and finish the next turn early.
        invoke("modelOptions")
        assert until("model_options", "state")["type"] == "model_options"
        invoke("send", "Read the disassembly of ValidatePacket.", context, "high")
        while until("state")["running"]:
            pass
        assert server.requests[0]["model"] == "second"
        assert server.requests[0]["reasoning"]["effort"] == "high"
        assert json.loads(path.read_text(encoding="utf-8")) == settings
        for request in server.requests:
            names = {tool["name"] for tool in request.get("tools", [])}
            assert names.isdisjoint({"run_command", "fetch_url"}), names
        records = {}
        for path in (home / "workbench").glob("*/.nd-harness/evidence/*/evidence.json"):
            record = json.loads(path.read_text(encoding="utf-8"))
            records[record["tool"], record["arguments"]["address"]] = path, record
        assert len(records) == len(reads), (list(records), len(server.requests))
        for query in (("read_disassembly", "0x100"), ("list_xrefs", "0x180200000")):
            _, empty = records[query]
            assert empty["successful"] and empty["complete"]
            invoke("evidence", empty["id"])
            reply = until("navigate", "error")
            assert reply["type"] == "error", (query, reply)
            assert "attachedLocation" not in empty and "location" not in empty
        path, evidence = records["read_disassembly", "ValidatePacket"]
        _, references = records["list_xrefs", "ValidatePacket"]
        invoke("evidence", references["id"])
        target = until("navigate", "error")
        assert target["type"] == "navigate" and target["address"] == evidence["address"], target
        assert evidence["successful"] and evidence["attachedSession"]
        assert "location" not in evidence  # not a durable desktop/edit proof
        key = evidence["id"]
        assert ready.get("evidencePreview")
        snapshot = inspect(invoke, until, key)
        assert set(snapshot) == {"text", "tool", "address", "revision", "hasMore"}
        assert snapshot["text"] and snapshot["tool"] == "read_disassembly"
        assert snapshot["address"] == evidence["address"]
        assert snapshot["revision"] == context["revision"]
        assert not snapshot["hasMore"]
        target = inspect(invoke, until, key, open_here=True)
        assert target == {k: snapshot[k] for k in ("address", "revision")}
        assert set(inspect(invoke, until, key, session="not-current")) == {"error"}
        assert set(inspect(invoke, until, "../bad-id")) == {"error"}
        invoke("evidence", key)
        link = until("navigate", "error")
        assert link["type"] == "navigate", link
        assert link["revision"] == context["revision"]
        assert link["address"].startswith("0x") and link["address"] == evidence["address"]
        # An ID from a different run must not become a location via an
        # explicit open or an older plugin, even if the location is valid.
        path.write_text(json.dumps({**evidence, "runId": "other-run"}), encoding="utf-8")
        for direct in (False, True):
            assert set(inspect(invoke, until, key, open_here=direct)) == {"error"}, direct
        invoke("evidence", key)
        assert until("navigate", "error")["type"] == "error"
        for invalid in (dict(complete=False), dict(successful=False),
                        dict(bytes=evidence["bytes"] + 1),
                        dict(revision="changed"), dict(analysisSession="expired"),
                        dict(address="neverd://result/42"), dict(attachedLocation={})):
            path.write_text(json.dumps({**evidence, **invalid}), encoding="utf-8")
            assert set(inspect(invoke, until, key, open_here=True)) == {"error"}, invalid
            saved = inspect(invoke, until, key)
            assert "address" not in saved and "hint" in saved, invalid
            invoke("evidence", key)
            assert until("navigate", "error")["type"] == "error", invalid
        path.write_text(json.dumps(evidence), encoding="utf-8")

    # The saved preview can display the chat and execution summary without
    # starting a worker. It is not a live provider, even at the same epoch.
    with conversation(cli, home, context) as (invoke, until, ready):
        assert "options" not in ready
        entries = until("messages")["entries"]
        allowed = {"role", "text", "status", "runId", "editKey", "edited"}
        for entry in entries:
            if entry["role"] != "assistant":
                assert set(entry) <= allowed
                continue
            # Only a running answer needs its start time. A saved one
            # carries a display summary, not the provider's usage record.
            assert set(entry) <= allowed | {"turnUsage"}, set(entry) - allowed
            usage = entry["turnUsage"]
            assert usage["elapsedMs"] >= 0 and usage["hasExecution"] is True
            assert set(usage) <= {
                "elapsedMs", "input", "output", "cached", "reasoningTokens", "executionRows",
                "failedTools", "hasExecution", "estimated", "incomplete", "cacheIncomplete",
                "effort", "phases",
            }
            effort = usage.get("effort", {})
            assert set(effort) <= {"level", "reason", "first"}
            assert set(effort.get("first", {})) <= {"level", "reason"}
            phases = usage.get("phases", {})
            assert set(phases) <= {"judge", "answer", "commentary", "summary", "retry"}
            assert all(set(phase) <= {"requests", "input", "output", "ms", "estimated", "incomplete"}
                       for phase in phases.values())
        question = next(row for row in entries if row["role"] == "user")
        original_count = len(server.requests)
        old_key = question["editKey"]
        invoke("editMessage", "", old_key, "Edited in the workbench")
        edited = until("messages")["entries"][0]
        assert edited["edited"] and edited["text"] == "Edited in the workbench"
        assert until("chats")["active"] == ""
        key_after_edit = edited.pop("editKey")
        assert old_key and key_after_edit and old_key != key_after_edit
        invoke("editMessage", "", old_key, "Stale edit")
        assert not until("error")["running"]
        assert len(server.requests) == original_count
        run_id = evidence["runId"]
        assert any(entry.get("runId") == run_id for entry in entries)
        invoke("execution", run_id)
        rows = until("execution")["rows"]
        assert rows and all("arguments" not in row and "result" not in row for row in rows)
        saved = inspect(invoke, until, key)
        assert set(saved) == {"text", "tool", "hint", "hasMore"}
        assert saved["text"] == snapshot["text"] and saved["hint"]
        assert set(inspect(invoke, until, key, open_here=True)) == {"error"}
        invoke("evidence", key)
        assert until("navigate", "error")["type"] == "error"
        invoke("prepare", attachment)
        until("analysis_ready")
        invoke("evidence", key)
        assert until("navigate", "error")["type"] == "error"
        invoke("newChat", "")
        empty = until("messages")
        assert empty["from"] == 0 and empty["entries"] == []
        second = until("chats")["active"]
        assert second
        for direct in (False, True):
            assert set(inspect(invoke, until, key, session=second, open_here=direct)) == {"error"}
        invoke("editMessage", second, key_after_edit, "Stale")
        assert not until("error")["running"]
        invoke("switchChat", second, "")
        restored = until("messages")
        new_key = restored["entries"][0].pop("editKey")
        assert restored["from"] == 0 and restored["entries"][0] == edited
        assert new_key and new_key != key_after_edit
        assert until("chats")["active"] == ""
        invoke("editMessage", "", key_after_edit, "Stale after switching back")
        assert not until("error")["running"]
        assert len(server.requests) == original_count

    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["session"] == ""
        restarted = until("messages")["entries"][0]
        assert restarted.pop("editKey") != new_key
        assert restarted == edited
        invoke("editMessage", "", new_key, "Stale after restart")
        assert not until("error")["running"]
        # A per-chat choice reaches the next request without a transient
        # effort argument. Neither the other chat nor config.json changes.
        invoke("switchChat", "", second)
        assert until("chats")["active"] == second
        local = dict(model="chat-model", effort="low")
        invoke("setSessionModel", second, local)
        assert until("model_options")["sessionModel"]["overrides"] == local
        invoke("prepare", attachment)
        assert until("analysis_ready")["options"]["model"] == local["model"]
        server.plan.append(dict(status="completed", output=[response_item("Done.")]))
        invoke("send", "Summarize my notes.", context)
        while until("state")["running"]:
            pass
        assert len(server.requests) == original_count + 1
        assert server.requests[-1]["model"] == local["model"]
        assert server.requests[-1]["reasoning"]["effort"] == local["effort"]
        invoke("switchChat", second, "")
        assert until("chats")["options"] == expected
        assert json.loads((home / "config.json").read_text(encoding="utf-8")) == settings


if __name__ == "__main__":
    fixture = json.loads(sys.stdin.buffer.readline())
    with tempfile.TemporaryDirectory() as directory, \
            ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            run(sys.argv[1], Path(directory), server, fixture["context"], fixture["attachment"])
        finally:
            server.shutdown()
