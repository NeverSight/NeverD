"""End-to-end Tool Hub grants, stdio discovery, NPH and session isolation."""

import contextlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


SCRIPT = Path(__file__).resolve()
SCHEMA = {
    "type": "object",
    "properties": {
        "query": {
            "type": "object",
            "properties": {"terms": {"type": "array", "items": {"type": "string"}}},
            "required": ["terms"],
        }
    },
    "required": ["query"],
}


def serve_mcp(source, marker):
    """Two pages, identical tool names on independent servers, delayed replies."""
    sys.stdin.reconfigure(encoding="utf-8")
    marker.touch()
    held = None
    cancelled = False

    def reply(key, result):
        print(json.dumps({"jsonrpc": "2.0", "id": key, "result": result}), flush=True)

    def output(terms):
        data = {"source": source, "pid": os.getpid(), "terms": terms, "cancelled": cancelled}
        return {"structuredContent": data, "content": [{"type": "text", "text": source}]}

    for line in sys.stdin:
        request = json.loads(line)
        method = request["method"]
        params = request.get("params", {})
        if method == "notifications/initialized":
            continue
        if method == "notifications/cancelled":
            assert held is not None and params["requestId"] == held
            cancelled = True
            reply(held, output(["late"]))
            held = None
            continue
        key = request["id"]
        if method == "initialize":
            reply(key, {
                "protocolVersion": params["protocolVersion"],
                "capabilities": {"tools": {}},
                "serverInfo": {"name": source, "version": "1"},
            })
        elif method == "tools/list":
            tool = {"description": "Find terms", "inputSchema": SCHEMA}
            if source == "invalid":
                reply(key, {"tools": [dict(tool, name="repeat")] * 2})
            elif "cursor" not in params:
                reply(key, {
                    "tools": [
                        dict(tool, name="find"),
                        dict(tool, name="erase", annotations={"destructiveHint": True}),
                    ],
                    "nextCursor": "more",
                })
            else:
                assert params["cursor"] == "more"
                reply(key, {"tools": [dict(tool, name="search")]})
        else:
            assert method == "tools/call" and params["name"] == "search"
            terms = params["arguments"]["query"]["terms"]
            if terms == ["hold"]:
                held = key
            elif terms == ["malformed"]:
                print("{", flush=True)
            else:
                reply(key, output(terms))


def serve_plugin():
    sys.path.insert(0, str(SCRIPT.parents[3] / "pluginsdk/gui"))
    from neverd_gui_plugin import run

    def square(task):
        assert task.action == "square"
        if task.parameters["value"] == 10:
            Path(sys.argv[2]).touch()
            time.sleep(20)  # Cancellation must retire the process before EOF returns.
        return {"views": [], "data": task.parameters["value"] ** 2}

    sys.exit(run(square))


def install_plugin(root, tools):
    actions = {"square": "read", "export": "artifact"}
    params = [dict(id="value", title="Value", type="integer", default=7, minimum=1, maximum=10)]
    manifest = {
        "schema": "neverd.gui-plugin.v1", "id": "test-plugin", "name": "Test", "version": "1",
        "program": sys.executable,
        "arguments": ["-B", str(SCRIPT), "--plugin", str(root / "running")], "queries": [],
        "actions": [dict(id=name, title=name, context="none", parameters=params) for name in actions],
    }
    catalog = {
        "schema": "neverd.tools.v1",
        "tools": [
            dict(id=name, action=name, description=name, effect=effect, output_schema={"type": "integer"})
            for name, effect in actions.items()
        ],
    }
    plugin_path = root / "plugin.json"
    catalog_path = root / "tools.json"
    plugin_path.write_text(json.dumps(manifest), encoding="utf-8")
    catalog_path.write_text(json.dumps(catalog), encoding="utf-8")
    tools("add-plugin", plugin_path, "--catalog", catalog_path, "--id", "math")


@contextlib.contextmanager
def gateway(program, home, *, env=None):
    with subprocess.Popen(
        [program, "gateway", "--stdio", "--data-dir", home], env=env,
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8",
    ) as process:
        def request(method, params=None, key=1, wait=True):
            frame = {"jsonrpc": "2.0", "method": method, "params": params or {}}
            if key is not None:
                frame["id"] = key
            print(json.dumps(frame), file=process.stdin, flush=True)
            if key is None or not wait:
                return
            line = process.stdout.readline()
            assert line, "gateway exited before replying"
            result = json.loads(line)
            assert result["id"] == key and "result" in result, result
            return result["result"]

        request("initialize", {
            "protocolVersion": "2025-06-18", "capabilities": {},
            "clientInfo": {"name": "fixture", "version": "1"},
        })
        request("notifications/initialized", key=None)
        yield request
        remaining, _ = process.communicate(timeout=10)
        assert not remaining and process.returncode == 0, remaining


def search(source, text):
    return {"name": source + "__search", "arguments": {"query": {"terms": [text]}}}


def check(program, root):
    home = root / "isolated home"

    def tools(*args, reject=False):
        command = [program, "tools", "--data-dir", home, *args]
        result = subprocess.run(command, capture_output=True, timeout=10)
        if reject:
            assert result.returncode and result.stderr and not result.stdout, result
            return
        assert result.returncode == 0, result.stderr
        return json.loads(result.stdout)["providers"]

    tools("add-mcp", "bad__id", "--", sys.executable, reject=True)
    tools("add-mcp", "self", "--", Path(program).resolve(), reject=True)
    tools("add-mcp", "relative", "--", "program", reject=True)
    invalid = subprocess.run(
        [program, "--language", "zh-CN", "tools", "--data-dir", home,
         "add-mcp", "relative", "--", "program"],
        capture_output=True, timeout=10,
    )
    assert invalid.returncode == 1 and not invalid.stdout, invalid
    assert "绝对路径" in invalid.stderr.decode("utf-8"), invalid.stderr
    assert not (home / "tools.json").exists()
    for source in ("a", "b"):
        tools("add-mcp", source, "--", sys.executable, "-B", SCRIPT,
              "--mcp", source, root / source, "--data-dir", "provider option",
              "--language", "provider language")
    saved = json.loads((home / "tools.json").read_text(encoding="utf-8"))
    for provider in saved["providers"]:
        assert provider["args"][-4:] == [
            "--data-dir", "provider option", "--language", "provider language"
        ]
    install_plugin(root, tools)
    installed = tools("list")
    assert {row["id"] for row in installed} == {"a", "b", "math"}
    assert all(not row["agent"] and not row["external"] and "args" not in row for row in installed)
    assert tools("doctor") == installed
    tools("grant", "a", "agent")
    with gateway(program, home) as request:
        assert request("tools/list") == {"tools": []}
    assert not (root / "a").exists() and not (root / "b").exists()

    for source in ("a", "b", "math"):
        tools("grant", source, "external")
    with gateway(program, home) as first:
        listed = {tool["name"]: tool for tool in first("tools/list")["tools"]}
        assert set(listed) == {"a__find", "a__search", "b__find", "b__search", "math__square"}, listed
        assert listed["a__search"]["inputSchema"] == SCHEMA
        plugin = first("tools/call", {"name": "math__square", "arguments": {"value": 3}})
        assert plugin["structuredContent"] == {"data": 9}, plugin
        a = first("tools/call", search("a", "例"))["structuredContent"]
        b = first("tools/call", search("b", "test"))["structuredContent"]
        assert a["terms"] == ["例"] and a["source"] == "a" and b["source"] == "b"
        with gateway(program, home) as second:
            other = second("tools/call", search("a", "check"))["structuredContent"]
            assert a["pid"] != other["pid"]
            first("tools/call", search("a", "hold"), key="slow", wait=False)
            first("notifications/cancelled", {"requestId": "slow"}, key=None)
            resumed = first("tools/call", search("a", "next"), key="slow")["structuredContent"]
            assert resumed["cancelled"] and resumed["terms"] == ["next"], resumed
            assert not second("tools/call", search("a", "check"))["structuredContent"]["cancelled"]
            assert second("tools/call", search("a", "malformed"))["isError"]
            assert second("tools/call", search("b", "ok"))["structuredContent"]["source"] == "b"

        # The first process survives the second one's shutdown, but not a
        # withdrawal of its external grant (even with an active Harness grant).
        assert first("tools/call", search("a", "check"))["structuredContent"]["pid"] == a["pid"]
        tools("revoke", "a", "external")
        denied = first("tools/call", search("a", "revoked"))
        assert denied["isError"] and "structuredContent" not in denied, denied
        assert first("tools/call", search("b", "ok"))["structuredContent"]["pid"] == b["pid"]
    with gateway(program, home) as request:
        request("tools/call", {"name": "math__square", "arguments": {"value": 10}},
                key="plugin", wait=False)
        deadline = time.monotonic() + 8
        while not (root / "running").exists():
            assert time.monotonic() < deadline, "process tool did not start"
            time.sleep(0.02)
        request("notifications/cancelled", {"requestId": "plugin"}, key=None)
    tools("disable", "b")
    tools("remove", "math")
    (root / "b").unlink()
    with gateway(program, home) as request:
        assert request("tools/list") == {"tools": []}
    assert not (root / "b").exists()

    # Fail the handshake as a whole, rather than publishing a partial catalog.
    tools("enable", "b")
    tools("add-mcp", "invalid", "--", sys.executable, "-B", SCRIPT,
          "--mcp", "invalid", root / "invalid")
    tools("grant", "invalid", "external")
    init = {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {}}
    frame = {"jsonrpc": "2.0", "method": "initialize", "id": 1, "params": init}
    with subprocess.Popen([program, "gateway", "--stdio", "--data-dir", home],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as server:
        print(json.dumps(frame), file=server.stdin, flush=True)
        failure = json.loads(server.stdout.readline())["error"]
        assert failure["code"] == -32603 and "invalid" in failure["message"], failure
        remaining, _ = server.communicate(timeout=10)
        assert not remaining and server.returncode == 0

    catalog = home / "tools.json"
    data = json.loads(catalog.read_text(encoding="utf-8"))
    data["providers"][0]["agent"] = "false"
    catalog.write_text(json.dumps(data), encoding="utf-8")
    tools("list", reject=True)


if __name__ == "__main__":
    if sys.argv[1] == "--mcp":
        serve_mcp(sys.argv[2], Path(sys.argv[3]))
    elif sys.argv[1] == "--plugin":
        serve_plugin()
    else:
        with tempfile.TemporaryDirectory(prefix="tool-hub-") as directory:
            check(sys.argv[1], Path(directory).resolve())
