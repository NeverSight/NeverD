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
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Handler, Workspace, chat, response_item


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
        assert ready["passageThreads"] is True
        yield invoke, until, ready
        process.stdin.close()
        assert process.wait(timeout=10) == 0


def result(invoke, until, method, *arguments):
    # Correlate replies even when the caller has not read the responses
    # for preceding fire-and-forget commands. Neither operation may emit
    # an unsolicited navigation event: the UI might have moved on.
    request = invoke(method, *arguments)
    while True:
        reply = until("response", "navigate")
        assert reply["type"] == "response", reply
        if reply["id"] == request:
            return reply["result"]


def inspect(invoke, until, key, *, open_here=False, session=""):
    return result(invoke, until, "locateEvidence" if open_here else "previewEvidence", session, key)


def local_chats(cli, root, context):
    # New and history are local project operations. No model, attachment
    # or shared settings are required. The original session has an empty ID.
    home = root / "local"
    home.mkdir()
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready.get("chatControls") and ready["session"] == ""
        assert ready["goalControls"] and ready["advisorControls"]
        # Reading a form doesn't claim a writer, run a worker or contact a
        # provider. A missing model is an inline error, not a fatal binding.
        form = result(invoke, until, "chatGoal", "")["form"]
        assert form["status"] == "none" and form["defaultRoundLimit"] > 0
        assert "id" not in form and "evidence" not in form
        assert result(invoke, until, "chatAdvisor", "")["error"]
        for action in ("startGoal", "updateGoal", "pauseGoal", "askAdvisor"):
            assert result(invoke, until, action, "", {})["error"]
        assert not (home / "workbench").exists()
        invoke("listChats")
        choices = until("chats")
        assert choices["active"] == "" and len(choices["items"]) == 1
        assert ready["relatedChats"]
        invoke("listRelatedChats")
        assert until("chats")["items"] == []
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
    # Merely reopening a panel must not write recovery state or charge
    # pending tokens twice. Only a local writer can commit that recovery.
    state, = (home / "workbench").rglob(".nd-harness")
    goal = state / "sessions" / second / "router" / "goal.json"
    goal.parent.mkdir(parents=True, exist_ok=True)
    date = "2026-01-01T12:00:00.000Z"
    saved = dict(version=1, id="d26a9faa-9666-4150-a3e5-a61aff9b2281",
                 objective="Finish the notes", status="active",
                 summary="", nextStep="", evidence="private", error="",
                 createdAt=date, updatedAt=date, tokenBudget=10000,
                 usedTokens=40, pendingTokens=60, estimated=False,
                 rounds=2, roundLimit=10)
    original = json.dumps(saved).encode()
    goal.write_bytes(original)
    with conversation(cli, home, context) as (invoke, until, ready):
        assert ready["session"] == second and ready["number"] == 2
        assert ready["title"] == "Sketch & notes"
        assert ready["goalStatus"] == "interrupted" and ready["goalRounds"] == 2
        assert result(invoke, until, "chatGoal", "")["error"]
        assert result(invoke, until, "chatAdvisor", "")["error"]
        form = result(invoke, until, "chatGoal", second)["form"]
        assert form["objective"] == saved["objective"] and form["estimated"]
        assert form["usedTokens"] == 100 and "evidence" not in form
        assert goal.read_bytes() == original
        invoke("listChats")
        rows = until("chats")["items"]
        assert rows[0]["title"] == "Sketch & notes" and rows[0]["pinned"]
        invoke("pinChat", second, False)
        assert not until("chats")["items"][0]["pinned"]
        recovered = json.loads(goal.read_bytes())
        assert recovered["status"] == "interrupted" and recovered["usedTokens"] == 100
        assert recovered["pendingTokens"] == 0
    assert not (home / "config.json").exists()

    # The preview reads the same links as the live writer but never
    # publishes private captures, raw message IDs or a foreign draft.
    state = next(home.glob("workbench/*/.nd-harness"))
    source = state / "router" / "conversation.json"
    target = state / "sessions" / second / "router" / "conversation.json"
    item = dict(kind="selection", title="Context", text="private captured notes")
    originals = {}
    for path in (source, target):
        saved = json.loads(path.read_bytes())
        saved.update(draft="private draft", messages=[
            dict(id=str(uuid4()), role="user", text="Notes", status="saved",
                 objectId="", createdAt=date, context=[item]),
        ])
        originals[path] = json.dumps(saved).encode()
        path.write_bytes(originals[path])
    with conversation(cli, home, context) as (invoke, until, ready):
        invoke("listRelatedChats")
        result_set = until("chats")
        assert result_set["active"] == second and len(result_set["items"]) == 1
        hit = result_set["items"][0]
        assert hit["id"] == "" and hit["count"] == 1
        assert hit["detail"] == "Same workbench context"
        assert hit["question"] and hit["question"].encode() not in originals[source]
        assert "private" not in json.dumps(result_set)
        assert all(path.read_bytes() == data for path, data in originals.items())
        invoke("switchChat", second, "")
        restored = until("messages", "chats")
        assert restored["type"] == "messages" and restored["from"] == 0
        assert restored["entries"][0]["passageId"] == hit["question"]
        assert until("chats")["active"] == ""
        invoke("listRelatedChats")
        assert until("chats")["items"][0]["id"] == second


def document(cli, root, server, context, attachment):
    """Read the selected file, not arbitrary paths or a native session."""
    server.requests, server.times = [], []
    reads = [
        dict(type="function_call", call_id=key, name=tool, arguments=json.dumps(arguments))
        for key, tool, arguments in (
            ("overview", "inspect_binary_overview", {}),
            ("names", "list_script_code", {}),
            ("lines", "list_script_code", dict(part="matches", filter="N + n", view="source")),
            ("read", "read_script_code", dict(function=0, view="source", offset=1, limit=1)),
        )
    ]
    server.plan = [dict(status="completed", output=[item])
                   for item in (*reads, response_item("The selected line doubles n."))]
    workspace = Workspace(cli, server, root)
    workspace.create(dict(protocol="responses", model="mock", timeoutSeconds=30,
                          url=f"http://127.0.0.1:{server.server_port}/responses"))
    workspace.close()
    binding = {name: context[name] for name in ("loaded", "epoch", "project_id",
                                               "input_path", "document", "sha256")}
    home = root / "home"
    with conversation(cli, home, binding) as (invoke, until, ready):
        invoke("prepare", attachment)
        until("analysis_ready")
        chosen = dict(context["document_selection"], diagnostic="local_only_probe",
                      input_path=context["input_path"], address="private_native_address")
        invoke("send", "Read my selected line.", dict(
            context, document_selection=chosen, selection_text="selected_span_marker"))
        while until("state")["running"]:
            pass
        assert len(server.requests) >= 5, len(server.requests)
        request = json.dumps(server.requests[0], ensure_ascii=False)
        assert "position" in request and "offset" in request and "selected_span_marker" in request
        for hidden in (context["input_path"], "local_only_probe", "private_native_address"):
            assert hidden not in request, "unexpected local metadata in a document turn"
        names = {tool["name"] for tool in server.requests[1]["tools"]}
        assert {"list_script_code", "read_script_code"} <= names, names
        assert names.isdisjoint({"read_disassembly", "read_decompilation", "list_xrefs", "propose_rename"}), names
        records = {}
        for path in (home / "workbench").glob("*/.nd-harness/evidence/*/evidence.json"):
            record = json.loads(path.read_text(encoding="utf-8"))
            key = "lines" if record.get("arguments", {}).get("part") == "matches" else record["tool"]
            records[key] = path, record
        assert "read_script_code" in records, list(records)
        path, record = records["read_script_code"]
        assert record["successful"] and record["complete"] and record["attachedSession"]
        assert record["sha256"] == context["sha256"] and not record["address"]
        assert "location" not in record
        page = inspect(invoke, until, record["id"])
        assert page["text"].strip() == "return n + n;" and "address" not in page, page
        expected = dict(document="web", function=0, view="source", offset=1)
        assert page["documentLocation"] == expected and page["revision"] == context["revision"]
        target = inspect(invoke, until, record["id"], open_here=True)
        assert target == dict(documentLocation=expected, revision=context["revision"])
        # A changed descriptor or request must not navigate even within this chat.
        saved = path.read_bytes()
        try:
            changed = dict(record)
            changed["attachedLocation"] = dict(record["attachedLocation"], offset=0)
            path.write_text(json.dumps(changed), encoding="utf-8")
            assert "error" in inspect(invoke, until, record["id"], open_here=True)
            unmatched = inspect(invoke, until, record["id"])
            assert unmatched["text"] == page["text"] and unmatched["hint"]
            assert not any(key.startswith("document") for key in unmatched)
        finally:
            path.write_bytes(saved)
        listing = inspect(invoke, until, records["list_script_code"][1]["id"])
        assert not listing.get("documentLocation") and "address" not in listing["hint"]
        assert page["documentLabel"] == page["documentDialect"] == "JavaScript"
        assert listing["text"].splitlines()[0] == "0  ·  JavaScript", listing
        assert "rows" not in listing["text"] and "columns" not in listing["text"]
        # An index hit may be previewed, but only the subsequent read
        # carries a location verified against the active attachment.
        hit_record, hits = records["lines"]
        assert not hits.get("attachedLocation") and not hits.get("documentLocation")
        preview = inspect(invoke, until, hits["id"])
        assert "L2" in preview["text"] and "return n + n;" in preview["text"], preview
        assert not preview.get("documentLocation") and "N + n" not in str(preview)
        assert "error" in inspect(invoke, until, hits["id"], open_here=True)
        # A bad column name must not leak a raw transport row into the
        # preview, even when the saved byte count and revision still match.
        content = hit_record.with_name("content.txt")
        saved = content.read_bytes()
        malformed = saved.replace(b'"offset","text"', b'"offset","junk"')
        assert malformed != saved and len(malformed) == len(saved)
        try:
            content.write_bytes(malformed)
            refused = inspect(invoke, until, hits["id"])
            assert "error" in refused and "text" not in refused
        finally:
            content.write_bytes(saved)
        assert inspect(invoke, until, hits["id"]) == preview

        # With the context chip off, even a stray selection cannot export
        # text, a position, or metadata from a previous task.
        invoke("newChat", "")
        second = until("chats")["active"]
        assert second
        before = len(server.requests)
        server.plan = [dict(status="completed", output=[response_item("Ready.")])]
        invoke("send", "Check the document type.", dict(binding, selection_text="not_attached_marker"))
        while until("state")["running"]:
            pass
        assert len(server.requests) > before
        clean = json.dumps(server.requests[before], ensure_ascii=False)
        assert "not_attached_marker" not in clean and "selected_span_marker" not in clean
        assert context["input_path"] not in clean
        invoke("switchChat", second, "")
        assert until("chats")["active"] == ""

    # Reopening a saved citation keeps the verified display label, line
    # and syntax without an attachment, a navigation target or a model turn.
    before = len(server.requests)
    with conversation(cli, home, binding) as (invoke, until, ready):
        assert ready["session"] == "" and "options" not in ready
        saved = inspect(invoke, until, record["id"])
        assert "Historical evidence only" in saved["hint"]
        assert saved == dict(text=page["text"], tool="read_script_code", hasMore=False,
                             documentLabel="JavaScript", documentDialect="JavaScript",
                             documentLanguage="web", documentView="source", documentFunction=0,
                             documentRow=2, originalLine=2, hint=saved["hint"]), saved
        assert set(inspect(invoke, until, record["id"], open_here=True)) == {"error"}
        # Minified JSON-formatted source can exceed the first 256 KiB.
        # Check the historical viewer without changing the original fixture.
        content = path.with_name("content.txt")
        original, descriptor = content.read_bytes(), path.read_bytes()
        header = json.loads(original.split(b"\n", 1)[0])
        code = 'const sample = "' + '例🧭' * 48000 + '";'
        packed = json.dumps(dict(header, text=code), ensure_ascii=False).encode()
        try:
            changed = dict(record, arguments=dict(record["arguments"], format="json"), bytes=len(packed))
            path.write_text(json.dumps(changed), encoding="utf-8")
            content.write_bytes(packed)
            large = inspect(invoke, until, record["id"])
            assert large.get("hasMore") and 0 < len(large["text"]) < len(code)
            assert code.startswith(large["text"]) and large["originalLine"] == 2
            assert large["hint"] and not large.get("documentLocation")
            assert "error" in inspect(invoke, until, record["id"], open_here=True)
            # Same length, invalid final byte: don't trust even a complete-looking prefix.
            content.write_bytes(packed[:-1] + b"!")
            assert "error" in inspect(invoke, until, record["id"])
        finally:
            content.write_bytes(original)
            path.write_bytes(descriptor)
    assert len(server.requests) == before

    # The floating workbench chat uses its own runtime process. Check that
    # a field rejected by a gateway is corrected here as well, including
    # subsequent questions, without modifying the shared profile.
    server.requests, server.times = [], []
    server.plan = [(400, dict(code="unsupported_parameter", param="max_tokens")),
                   chat("OK"), chat("Ready")]
    probe = root / "chat"
    probe.mkdir()
    workspace = Workspace(cli, server, probe)
    workspace.create(dict(model="notes", completionTokenField="max_tokens",
                          reasoningEffort="xhigh", timeoutSeconds=30))
    workspace.close()
    home = probe / "home"
    saved = (home / "config.json").read_bytes()
    with conversation(cli, home, binding) as (invoke, until, ready):
        invoke("prepare", attachment)
        until("analysis_ready")
        for question in ("mock下试试", "Ready?"):
            invoke("send", question, context)
            while until("state")["running"]:
                pass
        first, retry, followup = server.requests
        assert first["max_tokens"] == retry["max_completion_tokens"]
        assert "max_tokens" not in retry and "max_tokens" not in followup
        assert retry["messages"] == first["messages"]
        assert retry["reasoning_effort"] == "xhigh"
        assert "OK" in str(followup["messages"])
        assert (home / "config.json").read_bytes() == saved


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
        advisor = result(invoke, until, "chatAdvisor", ready["session"])["form"]
        assert advisor == {"advisorModel": "", "model": "mock"}
        assert not server.requests and not (home / "workbench").exists()
        invoke("prepare", attachment)
        assert until("analysis_ready")["options"] == options

        # A file-bound action must not target a different session after
        # preparation. Typed text alone never submits a goal or opinion.
        for action in ("chatGoal", "chatAdvisor"):
            assert result(invoke, until, action, "wrong-chat")["error"]
        assert result(invoke, until, "chatGoal", "")["form"]["status"] == "none"
        invalid = {"objective": "Review notes", "tokenBudget": -1, "roundLimit": 2}
        assert result(invoke, until, "startGoal", "", invalid)["error"]
        question = {"requestId": "one", "model": "mock", "text": "How?"}
        assert result(invoke, until, "askAdvisor", "wrong-chat", question)["error"]
        assert not server.requests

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
        allowed = {"role", "text", "status", "runId", "editKey", "edited", "passageId"}
        for entry in entries:
            if entry["role"] != "assistant":
                assert entry["canResend"] and set(entry) <= allowed | {"canResend"}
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
        # The saved preview resolves an opaque handle, not the persistent
        # row ID or the authority to edit. Draft changes are independent of
        # the main transcript, and never prepare or request a model.
        assert question["passageId"] and question["passageId"] != old_key
        anchor = dict(messageId=question["passageId"], version=1,
                      start=0, text=question["text"], prefix="", suffix="")

        def passage(action, **fields):
            return result(invoke, until, "passageThread", "",
                          dict(action=action, anchor=anchor, **fields))

        opened = passage("open")
        assert not opened["history"] and not opened["draft"] and not opened["busy"]
        assert passage("send", draft="Not prepared")["error"]
        assert passage("save", id=opened["id"], draft="Clarify")["draft"] == "Clarify"
        assert passage("open")["draft"] == "Clarify"
        assert not passage("save", id=opened["id"], draft="")["draft"]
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
            test = document if fixture["context"].get("document") else run
            test(sys.argv[1], Path(directory), server, fixture["context"], fixture["attachment"])
        finally:
            server.shutdown()
