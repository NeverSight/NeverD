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

        send(command="initialize", protocol=1, mode="workbench", context=context)
        until("ready")
        yield invoke, until
        process.stdin.close()
        assert process.wait(timeout=10) == 0


def run(cli, root, server, context, attachment):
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
    with conversation(cli, home, context) as (invoke, until):
        invoke("prepare", attachment)
        until("analysis_ready")
        invoke("send", "Read the disassembly of ValidatePacket.", context)
        while until("state")["running"]:
            pass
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
        invoke("evidence", key)
        link = until("navigate", "error")
        assert link["type"] == "navigate", link
        assert link["revision"] == context["revision"]
        assert link["address"].startswith("0x") and link["address"] == evidence["address"]
        for invalid in (dict(complete=False), dict(successful=False),
                        dict(bytes=evidence["bytes"] + 1),
                        dict(revision="changed"), dict(analysisSession="expired"),
                        dict(address="neverd://result/42"), dict(attachedLocation={})):
            path.write_text(json.dumps({**evidence, **invalid}), encoding="utf-8")
            invoke("evidence", key)
            assert until("navigate", "error")["type"] == "error", invalid
        path.write_text(json.dumps(evidence), encoding="utf-8")

    # The saved preview can display the chat and execution summary without
    # starting a worker. It is not a live provider, even at the same epoch.
    with conversation(cli, home, context) as (invoke, until):
        entries = until("messages")["entries"]
        assert all(set(entry) <= {"role", "text", "status", "runId"} for entry in entries)
        run_id = evidence["runId"]
        assert any(entry.get("runId") == run_id for entry in entries)
        invoke("execution", run_id)
        rows = until("execution")["rows"]
        assert rows and all("arguments" not in row and "result" not in row for row in rows)
        invoke("evidence", key)
        assert until("navigate", "error")["type"] == "error"
        invoke("prepare", attachment)
        until("analysis_ready")
        invoke("evidence", key)
        assert until("navigate", "error")["type"] == "error"


if __name__ == "__main__":
    fixture = json.loads(sys.stdin.buffer.readline())
    with tempfile.TemporaryDirectory() as directory, \
            ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            run(sys.argv[1], Path(directory), server, fixture["context"], fixture["attachment"])
        finally:
            server.shutdown()
