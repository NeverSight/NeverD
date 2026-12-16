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

        metadata = json.loads(tool(client, "project_metadata"))
        assert metadata["path"] == "plain.bin", metadata
        overview = json.loads(tool(client, "inspect_binary_overview"))
        assert overview["metadata"]["path"] == "plain.bin", overview
        for name in sorted(names):
            definition = next(entry for entry in listed["tools"] if entry["name"] == name)
            if definition["inputSchema"].get("required"):
                continue
            reply = client.call("analysis_tool_call", {"name": name, "arguments": {}})
            # The unique directory name survives symlink resolution and JSON escaping.
            assert root.name not in json.dumps(reply, ensure_ascii=False), (name, reply)

        # The worker's own answer is for the program that opened the input.
        # Opening resolves symlinks, including /var on macOS.
        location = Path(ok(client, "metadata")["path"])
        assert location.is_absolute(), location
        assert location.resolve(strict=True) == image.resolve(strict=True), location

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


if __name__ == "__main__":
    run(sys.argv[1])
