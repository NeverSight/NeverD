"""Exercise the stdio gateway without tools, a model or a Harness workspace."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path


def check(program, directory, version):
    command = [program, "gateway", "--stdio", "--data-dir", directory]
    with subprocess.Popen(
        command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8"
    ) as server:

        def send(frame):
            line = frame if isinstance(frame, str) else json.dumps(frame)
            print(line, file=server.stdin, flush=True)

        def receive(expected_id, error=None):
            line = server.stdout.readline()
            assert line, "gateway closed before replying"
            reply = json.loads(line)
            assert reply["jsonrpc"] == "2.0" and reply["id"] == expected_id, reply
            if error is not None:
                assert reply["error"]["code"] == error and "result" not in reply, reply
                return
            assert "error" not in reply, reply
            return reply["result"]

        def call(method, request_id, params=None, error=None):
            message = {"jsonrpc": "2.0", "method": method, "id": request_id}
            if params is not None:
                message["params"] = params
            send(message)
            return receive(request_id, error)

        send("{")
        receive(None, -32700)
        send('{"jsonrpc":"2.0","id":1,"method":"ping","method":"tools/call"}')
        receive(None, -32700)
        send([])
        receive(None, -32600)
        send({"jsonrpc": "2.0", "method": "ping", "id": False})
        receive(None, -32600)
        call("tools/list", 0, error=-32002)
        call("initialize", 1, {}, -32602)
        init = {
            "protocolVersion": version,
            "clientInfo": {"name": "fixture", "version": "1"},
            "capabilities": {},
        }
        send({"jsonrpc": "2.0", "method": "initialize", "params": init})
        result = call("initialize", "start", init)
        assert result["protocolVersion"] == version
        assert set(result["capabilities"]) == {"tools"}
        call("initialize", 2, init, -32600)
        call("notifications/initialized", "not-a-notification", error=-32601)
        call("tools/list", 3, error=-32002)
        send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        # Neither a notification nor an unsolicited response may elicit a reply.
        send({"jsonrpc": "2.0", "method": "tools/call", "params": {"name": "missing"}})
        send({"jsonrpc": "2.0", "id": 9, "result": {}})
        assert call("ping", 9007199254740993) == {}
        assert call("tools/list", "4") == {"tools": []}
        call("tools/list", 5, {"cursor": "missing"}, -32602)
        call("tools/call", 6, {"name": "missing"}, -32602)
        call("tools/call", 7, {"name": "missing", "arguments": []}, -32602)
        call("not-a-method", 8, error=-32601)
        for index, name in enumerate(("openEvidenceInGui", "proposeRename", "reviewInGui",
                                      "handoff", "read_evidence", "propose_change")):
            call(name, 100 + index, error=-32601)
            call("tools/call", 200 + index, {"name": name, "arguments": {}}, -32602)
        assert call("tools/list", 9) == {"tools": []}
        remaining, _ = server.communicate(timeout=10)
        assert not remaining and server.returncode == 0, remaining


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        for version in ("2025-06-18", "2025-11-25"):
            check(sys.argv[1], directory, version)
        assert not list(Path(directory).iterdir()), "gateway wrote Harness state"
