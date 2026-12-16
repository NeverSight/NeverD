#!/usr/bin/env python3
"""An agent's tool session over the worker protocol.

Its tools answer a reader that was not given the host's file system, so they
name the input and leave out the directory the host keeps it in. The program
that opened the session still reads the location from the worker's own
metadata.
"""
from contextlib import ExitStack
from pathlib import Path
import json
import sys
import tempfile

from transport_test import Client


def ok(client, operation, payload=None):
    reply = client.call(operation, payload)
    assert reply["status"] == "ok", reply
    return reply["payload"]


def tool(client, name, arguments=None):
    result = ok(client, "analysis_tool_call", {"name": name, "arguments": arguments or {}})
    assert not result.get("isError"), result
    return result["content"][0]["text"]


def run(executable):
    with tempfile.TemporaryDirectory(prefix="neverd-tool-session-") as directory, ExitStack() as clients:
        root = Path(directory)
        image = root / "plain.bin"
        image.write_bytes(b"\0" * 64)

        probe = Client(executable)
        clients.callback(probe.close)
        ok(probe, "open", {"path": str(image), "read_only": True})
        identity = ok(probe, "metadata")["sha256"]

        client = Client(executable)
        clients.callback(client.close)
        assert "analysis_tools_open" in client.hello["capabilities"]
        listed = ok(client, "analysis_tools_open", {"path": str(image), "sha256": identity})
        names = {entry["name"] for entry in listed["tools"]}
        assert {"project_metadata", "inspect_binary_overview"} <= names, names
        unavailable = {"solve_constraints", "emulate_process", "emulate_driver_init"}
        assert unavailable.isdisjoint(client.hello["capabilities"]), client.hello
        assert unavailable.isdisjoint(names), names
        # This fixture's older ABI has no solver: it must surface a tool
        # error, not report the constraint as undecidable or unsatisfiable.
        missing = ok(client, "analysis_tool_call", {
            "name": "solve_constraints", "arguments": {"expression": "x == 0"},
        })
        assert missing["isError"], missing
        assert json.loads(missing["content"][0]["text"])["error"]["code"] == "unsupported", missing

        metadata = json.loads(tool(client, "project_metadata"))
        assert metadata["path"] == "plain.bin", metadata
        overview = json.loads(tool(client, "inspect_binary_overview"))
        assert overview["metadata"]["path"] == "plain.bin", overview
        for name in sorted(names):
            definition = next(entry for entry in listed["tools"] if entry["name"] == name)
            if definition["inputSchema"].get("required"):
                continue
            reply = client.call("analysis_tool_call", {"name": name, "arguments": {}})
            assert str(root) not in json.dumps(reply, ensure_ascii=False), (name, reply)

        # The worker opens the canonical path (e.g. /var -> /private/var on
        # macOS). Only the program that opened the input sees the directory.
        assert Path(ok(client, "metadata")["path"]) == image.resolve()

        # A call that failed leaves the engine's error set until the next
        # call that reports through it. The layout views do not, so they
        # still answer and do not repeat that error as their own.
        failed = client.call("call_paths", {"waypoints": ["function_0"]})
        assert failed["status"] == "error", failed
        for view in ("sections", "segments", "exports", "headers"):
            assert ok(client, "binary_layout", {"view": view})["view"] == view
        assert client.call("call_paths", {"waypoints": ["function_0"]})["status"] == "error"
        assert "status" not in json.loads(tool(client, "inspect_binary", {"view": "sections"}))

        # A second session in one process is refused, and so is another
        # input's identity.
        again = client.call("analysis_tools_open", {"path": str(image), "sha256": identity})
        assert again["error"]["code"] == "session_already_open", again
        other = Client(executable)
        clients.callback(other.close)
        stale = other.call("analysis_tools_open", {"path": str(image), "sha256": "0" * 64})
        assert stale["error"]["code"] == "stale_project", stale

        unloadable(executable, root, clients)


def mock_identity(data):
    """The test engine's stand-in for SHA-256 (64-bit FNV-1a)."""
    value = 0xcbf29ce484222325
    for byte in data:
        value = ((value ^ byte) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return f"{value:016x}"


def unloadable(executable, root, clients):
    """A file the engine cannot load still opens: its identity and bytes
    answer, and every image query says why there is no image."""
    data = b"Not an image at all"
    path = root / "bad-input.dat"
    path.write_bytes(data)
    client = Client(executable)
    clients.callback(client.close)
    listed = ok(client, "analysis_tools_open", {"path": str(path), "sha256": mock_identity(data)})
    # No image and no optional analysis ABI in this fixture. Direct calls
    # below must still return the provider's specific errors.
    assert {entry["name"] for entry in listed["tools"]} == {
        "project_metadata", "inspect_binary_overview", "read_file_bytes"
    }, listed
    metadata = json.loads(tool(client, "project_metadata"))
    assert metadata["path"] == "bad-input.dat" and metadata["file_size"] == str(len(data)), metadata
    assert metadata["load_error"] == "mock load failure", metadata
    assert listed["load_error"] == metadata["load_error"], listed
    read = json.loads(tool(client, "read_file_bytes", {"file_offset": "0x4", "size": 2}))
    assert read["data"] == data[4:6].hex() and read["bytes_read"] == 2, read
    overview = json.loads(tool(client, "inspect_binary_overview"))
    assert set(overview) <= {"metadata", "revision"}, overview
    refused = ok(client, "analysis_tool_call",
                 {"name": "read_disassembly", "arguments": {"address": "0x0"}})
    text = refused["content"][0]["text"]
    assert refused.get("isError") and "read_file_bytes" in text and str(root) not in text, refused
    # A query that reads no image goes to the engine, whatever it answers.
    solved = ok(client, "analysis_tool_call",
                {"name": "solve_constraints", "arguments": {"expression": "x == 1"}})
    assert "not_loaded" not in json.dumps(solved), solved


if __name__ == "__main__":
    run(sys.argv[1])
