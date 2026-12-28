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
        wasm(executable, root, clients)
        python(executable, root, clients)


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
    assert "readers" not in listed and "readers" not in metadata, listed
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


def wasm(executable, root, clients):
    """A WebAssembly module the engine cannot load as an image lists its
    functions and data, and reads as the C the engine recovers from it:
    page by page, whole or one function at a time."""
    data = b"\0asm\x01\0\0\0 a module"
    path = root / "bad-input.wasm"
    path.write_bytes(data)
    client = Client(executable)
    clients.callback(client.close)
    listed = ok(client, "analysis_tools_open", {"path": str(path), "sha256": mock_identity(data)})
    names = {entry["name"] for entry in listed["tools"]}
    assert {"read_wasm_source", "list_wasm_module"} <= names, listed
    # The open answer names the readers beside the reason it has no image.
    assert listed["readers"] == ["list_wasm_module", "read_wasm_source"], listed
    metadata = json.loads(tool(client, "project_metadata"))
    assert metadata["format"] == "WebAssembly", metadata
    assert metadata["readers"] == ["list_wasm_module", "read_wasm_source"], metadata
    overview = json.loads(tool(client, "inspect_binary_overview"))
    assert overview["metadata"]["readers"] == metadata["readers"], overview
    functions = json.loads(tool(client, "list_wasm_module"))
    assert functions["part"] == "functions" and functions["total"] == 2, functions
    assert functions["columns"] == ["index", "name", "body_size", "code_offset"], functions
    assert functions["rows"][1] == [1, "wide", 40, "0x30"], functions
    filtered = json.loads(tool(client, "list_wasm_module", {"filter": "ad"}))
    assert [row[1] for row in filtered["rows"]] == ["add"], filtered
    segments = json.loads(tool(client, "list_wasm_module", {"part": "data"}))
    assert segments["rows"] == [[0, "0x400", 2, "0x8", data[8:10].hex()]], segments
    first = tool(client, "read_wasm_source", {"limit": 2})
    header, text = first.split("\n", 1)
    header = json.loads(header)
    assert header["total_lines"] == 3 and header["next_offset"] == 2 and not header["complete"], header
    assert header["left_out"] == [{"name": "wide", "index": 1, "refusal": "reads v128 values"}], header
    assert text == "int32_t add(int32_t a0, int32_t a1) {\n    return a0 + a1;\n", text
    header, text = tool(client, "read_wasm_source", {"offset": 2}).split("\n", 1)
    header = json.loads(header)
    assert header["complete"] and "left_out" not in header, header
    assert text == "}\n", text
    header, text = tool(client, "read_wasm_source", {"function": "add"}).split("\n", 1)
    header = json.loads(header)
    assert header["function"] == "add" and header["total_lines"] == 3 and "left_out" not in header, header
    missing = ok(client, "analysis_tool_call",
                 {"name": "read_wasm_source", "arguments": {"function": "mul"}})
    said = missing["content"][0]["text"]
    assert missing.get("isError") and "not_found" in said and "list_wasm_module" in said, missing
    refused = ok(client, "analysis_tool_call",
                 {"name": "read_disassembly", "arguments": {"address": "0x0"}})
    said = refused["content"][0]["text"]
    assert "read_wasm_source" in said and "list_wasm_module" in said, refused
    # A module that changed since it was opened is not read as if it had not.
    path.write_bytes(data + b"more")
    changed = ok(client, "analysis_tool_call",
                 {"name": "read_wasm_source", "arguments": {"function": "wide"}})
    assert changed.get("isError") and "input_changed" in changed["content"][0]["text"], changed


def python(executable, root, clients):
    """Python bytecode the engine cannot load as an image lists its code
    objects and reads as their source or instructions, operands named."""
    data = b"\xf3\x0d\x0d\x0a\0\0\0\0 bytecode"
    path = root / "bad-input.pyc"
    path.write_bytes(data)
    client = Client(executable)
    clients.callback(client.close)
    listed = ok(client, "analysis_tools_open", {"path": str(path), "sha256": mock_identity(data)})
    names = {entry["name"] for entry in listed["tools"]}
    assert {"read_python_code", "list_python_code"} <= names, listed
    assert not {"read_wasm_source", "list_wasm_module"} & names, listed
    assert listed["document"] == "python" and "load_error" not in listed, listed
    assert listed["readers"] == ["list_python_code", "read_python_code",
                                 "list_script_code", "read_script_code"], listed
    assert set(listed["readers"]) <= names
    metadata = json.loads(tool(client, "project_metadata"))
    assert metadata["format"] == "Python bytecode", metadata
    assert metadata["readers"] == listed["readers"]
    assert metadata["document"] == "python" and "load_error" not in metadata
    # This older mock recovery report lacks input_sha256. Keep its legacy
    # reader usable, but never turn an unverified report into a citation.
    unchecked = ok(client, "analysis_tool_call",
                   {"name": "read_script_code", "arguments": {"function": 0}})
    assert unchecked.get("isError") and "unavailable" in unchecked["content"][0]["text"], unchecked
    listing = json.loads(tool(client, "list_python_code"))
    assert listing["columns"] == ["id", "name", "first_line", "status", "instructions"], listing
    assert listing["rows"] == [["0", "<module>", 1, "reconstructed_source", 0],
                               ["1", "check", 2, "disassembly_only", 4]], listing
    header, text = tool(client, "read_python_code").split("\n", 1)
    header = json.loads(header)
    assert header["status"] == "disassembly_only" and header["complete"], header
    lines = text.splitlines()
    assert lines[0] == "# <module>, code object 0, line 1, reconstructed_source", lines
    assert lines[1] == "KEY = [19, 55]", lines
    assert "# check, code object 1, line 2, disassembly_only" in lines, lines
    assert "     2     3  LOAD_GLOBAL 1 (KEY)" in lines, lines
    assert "    14     3  POP_JUMP_IF_FALSE 3 -> 22" in lines, lines
    assert "     0        RESUME" in lines, lines
    assert "  [0] (not shown: constant text budget)" in lines, lines
    assert "  [1] b'uU|:' ... (cut)" in lines, lines
    assert "! unproved at offset 40" in lines, lines
    header, text = tool(client, "read_python_code", {"function": "1", "limit": 2}).split("\n", 1)
    header = json.loads(header)
    assert header["function"] == "1" and header["next_offset"] == 2 and "status" not in header, header
    assert text.splitlines()[0].startswith("# check,"), text
    missing = ok(client, "analysis_tool_call",
                 {"name": "read_python_code", "arguments": {"function": "nope"}})
    assert missing.get("isError") and "not_found" in missing["content"][0]["text"], missing
    refused = ok(client, "analysis_tool_call",
                 {"name": "read_disassembly", "arguments": {"address": "0x0"}})
    said = refused["content"][0]["text"]
    assert "read_python_code" in said and "list_python_code" in said, refused


if __name__ == "__main__":
    run(sys.argv[1])
