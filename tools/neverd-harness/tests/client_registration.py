"""Exercise both user-level registrations through Tool Center's workspace API."""

import contextlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


@contextlib.contextmanager
def workspace(cli, home, environment):
    with subprocess.Popen(
        [cli, "serve", "--stdio", "--data-dir", home],
        env=environment, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        text=True, encoding="utf-8",
    ) as server:
        def exchange(frame, kind):
            print(json.dumps(frame), file=server.stdin, flush=True)
            for line in server.stdout:
                event = json.loads(line)
                assert event["type"] != "error", event
                if event["type"] == kind:
                    return event
            raise AssertionError("workspace disconnected")

        exchange(dict(command="initialize", protocol=1, mode="workspace"), "ready")

        def manage(*args):
            frame = dict(command="invoke", method="manageTools", id=1, arguments=[args])
            return exchange(frame, "response")["result"]

        yield manage
        server.communicate(timeout=10)
        assert server.returncode == 0


def check(cli, root):
    home = root / "Harness 数据"
    codex = root / "Codex CLI" / "config.toml"
    claude = root / "Claude Code" / ".claude.json"
    env = dict(os.environ, HOME=str(root), USERPROFILE=str(root),
               CODEX_HOME=str(codex.parent), CLAUDE_CONFIG_DIR=str(claude.parent))

    with workspace(cli, home, env) as manage:
        config = json.loads(manage("list")["gateway"])["mcpServers"]["neverd"]
        assert config["args"] == ["gateway", "--stdio", "--data-dir", home.as_posix()]

        def connect(client, expected):
            result = manage("connect", client)
            assert result.get("registration") == expected, (client, expected, result)
            return result

        for client, path in (("codex", codex), ("claude-code", claude)):
            assert connect(client, "added")["path"] == path.as_posix()
            assert home.as_posix() in path.read_text(encoding="utf-8")
            assert not list(path.parent.glob("*.lock"))
            snapshot = path.read_bytes()
            connect(client, "existing")
            assert path.read_bytes() == snapshot
        assert not (home / "tools.json").exists()
        assert not (root / ".claude.json").exists()
        assert not (root / ".codex").exists()
        assert "error" in manage("connect", str(root / "unknown"))
        assert not (root / "unknown").exists()
        assert "error" in manage("connect", "codex", "extra")

        other = {"custom": [1, 2], "projects": {"p": {"trust": False}},
                 "mcpServers": {"other": {"command": "keep", "env": {"k": "test"}}}}
        claude.write_text(json.dumps(other), encoding="utf-8")
        connect("claude-code", "added")
        updated = json.loads(claude.read_text(encoding="utf-8"))
        assert updated["mcpServers"].pop("neverd") == dict(config, type="stdio")
        assert updated == other
        original = b'# preserve verbatim\r\n[mcp_servers.other]\r\ncommand = "keep" # comment'
        codex.write_bytes(original)
        connect("codex", "added")
        assert codex.read_bytes().startswith(original + b"\r\n")
        assert b"[mcp_servers.neverd]" in codex.read_bytes()

        # Even a recognized gateway can have disabled tools or user approvals.
        custom = codex.read_bytes() + b'\nenabled = false\n[mcp_servers.neverd.tools.demo]\napproval_mode = "prompt"\n'
        codex.write_bytes(custom)
        connect("codex", "existing")
        assert codex.read_bytes() == custom
        custom = json.loads(claude.read_text(encoding="utf-8"))
        custom["mcpServers"]["neverd"]["env"] = {"CUSTOM": "1"}
        claude.write_text(json.dumps(custom), encoding="utf-8")
        snapshot = claude.read_bytes()
        connect("claude-code", "existing")
        assert claude.read_bytes() == snapshot

        for client, path, contents, expected in (
            ("codex", codex, b"[mcp_servers.'neverd']\ncommand='other'\n", "conflict"),
            ("codex", codex, b'mcp_servers.neverd.url="https://example.org"\n', "conflict"),
            ("codex", codex, b'[oops\n', "invalid"),
            ("codex", codex, b'mcp_servers = {other = {command="other"}}', "invalid"),
            ("claude-code", claude, b'{"mcpServers":{"neverd":{"command":"else"}}}', "conflict"),
            ("claude-code", claude, b'{"mcpServers":0}', "invalid"),
            ("claude-code", claude, b'{"mcpServers":{},"mcpServers":{}}', "invalid"),
            ("claude-code", claude, b'{"broken"', "invalid"),
        ):
            path.write_bytes(contents)
            connect(client, expected)
            assert path.read_bytes() == contents
        if os.name != "nt":
            codex.unlink()
            codex.symlink_to(root / "target")
            connect("codex", "invalid")
            assert codex.is_symlink() and not codex.exists()

    defaults = dict(env, CODEX_HOME="", CLAUDE_CONFIG_DIR="")
    with workspace(cli, home, defaults) as manage:
        for client, path in (("codex", root / ".codex/config.toml"),
                             ("claude-code", root / ".claude.json")):
            assert manage("connect", client)["registration"] == "added"
            assert path.exists()
    with workspace(cli, root / "other home", defaults) as manage:
        for client in ("codex", "claude-code"):
            assert manage("connect", client)["registration"] == "conflict"


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="harness-clients-") as directory:
        check(sys.argv[1], Path(directory).resolve())
