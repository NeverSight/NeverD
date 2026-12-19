"""Exercise Tool Center client registration and live workspace discovery."""

import base64
import contextlib
import hashlib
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
            if frame is not None:
                print(json.dumps(frame), file=server.stdin, flush=True)
            for line in server.stdout:
                event = json.loads(line)
                assert event["type"] != "error", event
                if event["type"] == kind:
                    return event
            raise AssertionError("workspace disconnected")

        exchange(dict(command="initialize", protocol=1, mode="workspace"), "ready")

        def manage(*args, wait=True):
            frame = dict(command="invoke", method="manageTools", id=1, arguments=[args])
            result = exchange(frame, "response")["result"]
            if wait and "requestId" in result:
                event = exchange(None, "gateway_tested" if args[0] == "test"
                                 else "backup_encryption_finished")
                assert event["requestId"] == result["requestId"]
                return event["result"]
            return result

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
        entry = updated["mcpServers"].pop("neverd")
        assert entry.pop("env")["NEVERD_HARNESS_REGISTRATION"]
        assert entry == dict(config, type="stdio")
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
            for name, path in (("codex", codex), ("claude-code", claude)):
                path.unlink()
                path.symlink_to(root / "target")
                for action in ("status", "connect", "disconnect"):
                    assert manage(action, name)["registration"] == "invalid"
                    assert path.is_symlink() and not path.exists()

    defaults = dict(env, CODEX_HOME="", CLAUDE_CONFIG_DIR="")
    with workspace(cli, home, defaults) as manage:
        for client, path in (("codex", root / ".codex/config.toml"),
                             ("claude-code", root / ".claude.json")):
            assert manage("connect", client)["registration"] == "added"
            assert path.exists()
    with workspace(cli, root / "other home", defaults) as manage:
        for client in ("codex", "claude-code"):
            assert manage("connect", client)["registration"] == "conflict"


def check_disconnect(cli, root):
    # Client and Harness directories are all separate. No home or lock should
    # be created by inspection or by disconnecting an absent server.
    home = root / "active"
    codex = root / "dev-codex/config.toml"
    claude = root / "dev-claude/.claude.json"
    clients = {"codex": codex, "claude-code": claude}
    env = dict(os.environ, HOME=str(root), USERPROFILE=str(root),
               CODEX_HOME=str(codex.parent), CLAUDE_CONFIG_DIR=str(claude.parent))
    with workspace(cli, home, env) as manage:
        copied = json.loads(manage("list")["gateway"])["mcpServers"]["neverd"]
        assert "env" not in copied
        for name, path in clients.items():
            for action in ("status", "disconnect"):
                result = manage(action, name)
                assert result == {"registration": "missing", "path": path.as_posix()}, result
                assert not path.parent.exists()
            assert manage("connect", name)["registration"] == "added"
            assert manage("status", name)["registration"] == "connected"
            if os.name != "nt":
                path.chmod(0o640)
        for action in ("status", "disconnect"):
            assert "error" in manage(action, "unknown")
            assert "error" in manage(action, "codex", "extra")

    # A new workspace process must detect ownership without starting providers.
    with workspace(cli, home, env) as manage:
        for name, path in clients.items():
            assert manage("status", name)["registration"] == "connected"
            assert manage("disconnect", name)["registration"] == "removed"
            assert manage("disconnect", name)["registration"] == "missing"
            if os.name != "nt":
                assert path.stat().st_mode & 0o777 == 0o640
        assert not (home / "tools.json").exists()

        # An unrelated sidecar is not an abandoned registration lock merely
        # because it is old. Do not delete it or write through it.
        lock = codex.with_name(codex.name + ".neverd.lock")
        lock.write_bytes(b"keep this file\n")
        os.utime(lock, (100, 100))
        previous = codex.read_bytes()
        assert manage("connect", "codex")["registration"] == "unavailable"
        assert lock.read_bytes() == b"keep this file\n" and codex.read_bytes() == previous
        lock.unlink()

        def protected(name, text, status):
            target = clients[name]
            target.write_bytes(text)
            for action in ("status", "disconnect"):
                reply = manage(action, name)
                assert reply == dict(registration=status, path=target.as_posix()), reply
                assert target.read_bytes() == text

        # An identical manual (or legacy) gateway is not proof of ownership.
        manual = json.dumps({"mcpServers": {"neverd": copied}}).encode()
        protected("claude-code", manual, "unmanaged")
        assert manage("connect", "claude-code")["registration"] == "existing"
        assert manage("disconnect", "claude-code")["registration"] == "unmanaged"
        command = json.dumps(copied["command"], ensure_ascii=False)
        args = json.dumps(copied["args"], ensure_ascii=False)
        protected("codex", f"[mcp_servers.neverd]\ncommand={command}\nargs={args}\n".encode(), "unmanaged")

        for name, text, status in (
            ("codex", b'[mcp_servers.neverd]\ncommand="elsewhere"', "conflict"),
            ("claude-code", b'{"mcpServers":{"neverd":{"url":"https://example.org"}}}', "conflict"),
            ("codex", b"not toml", "invalid"),
            ("claude-code", b'{"mcpServers":{},"mcpServers":{}}', "invalid"),
        ):
            protected(name, text, status)

        # Keep original settings verbatim, even if a different client writes
        # more settings after registration. Never restore a whole-file backup.
        prefix = '# 雪\r\n[mcp_servers.other]\r\ncommand="keep"# original'.encode()
        codex.write_bytes(prefix)
        assert manage("connect", "codex")["registration"] == "added"
        written = codex.read_bytes()
        assert manage("disconnect", "codex")["registration"] == "removed"
        assert codex.read_bytes() == prefix
        protected("codex", written + b'enabled = false\n', "disabled")
        protected("codex", written + b'[mcp_servers.neverd.tools.a]\napproval_mode="prompt"\n', "modified")
        protected("codex", written.replace(b"gateway", b"gate-altered", 1), "conflict")
        protected("codex", written.replace(b"env = ", b"# my note\r\nenv = "), "modified")
        suffix = b'# after\r\n[mcp_servers.more]\r\ncommand="keep"\r\n'
        codex.write_bytes(written + suffix)
        assert manage("disconnect", "codex")["registration"] == "removed"
        assert codex.read_bytes() == prefix + b"\r\n" + suffix

        for original in (
            b'{ "custom": 1.100, "projects": {"x":{"mcpServers":{"neverd":{"command":"app"}}}} }\n',
            b'{"mcpServers": {  }, "prefs" : [1,true]}\n',
            b'{ "mcpServers" : {"other":{"command":"keep"}}, "key":"{ }" }\n',
        ):
            claude.write_bytes(original)
            assert manage("connect", "claude-code")["registration"] == "added"
            assert manage("disconnect", "claude-code")["registration"] == "removed"
            assert claude.read_bytes() == original
        assert manage("connect", "claude-code")["registration"] == "added"
        servers = json.loads(claude.read_text(encoding="utf-8"))["mcpServers"]
        entry = servers["neverd"]
        assert manage("status", "claude-code")["registration"] == "connected"
        entry["env"]["USER_OPTION"] = "keep"
        protected("claude-code", json.dumps({"mcpServers": servers}).encode(), "modified")
        del entry["env"]["USER_OPTION"]
        entry["args"][-1] += "/other"
        protected("claude-code", json.dumps({"mcpServers": servers}).encode(), "conflict")
        entry["args"][-1] = copied["args"][-1]
        entry["extra"] = True
        protected("claude-code", json.dumps({"mcpServers": servers}).encode(), "modified")
        del entry["extra"]
        # The user may reformat the file and insert siblings before or after.
        servers["new"] = {"command": "added later"}
        document = {"custom": 3, "mcpServers": servers}
        claude.write_text(json.dumps(document, indent=4), encoding="utf-8")
        assert manage("disconnect", "claude-code")["registration"] == "removed"
        del servers["neverd"]
        assert json.loads(claude.read_text(encoding="utf-8")) == document
        for name in clients:
            assert manage("connect", name)["registration"] == "added"

    for directory, config, expected in (
        (root / "different", env, "conflict"),
        (home, dict(env, CODEX_HOME=str(root / "copy1"),
                    CLAUDE_CONFIG_DIR=str(root / "copy2")), "unmanaged"),
    ):
        with workspace(cli, directory, config) as manage:
            for name, path in clients.items():
                folder = Path(config["CODEX_HOME" if name == "codex" else "CLAUDE_CONFIG_DIR"])
                folder.mkdir(exist_ok=True)
                target = folder / path.name
                content = path.read_bytes()
                target.write_bytes(content)
                assert manage("disconnect", name)["registration"] == expected
                assert target.read_bytes() == content


def check_native_listing(manage, root, tools):
    # Client-side filtering must not be replaced by the raw tools/list response.
    # Use real child processes without depending on installed agents or accounts.
    folder = root / "bin"
    folder.mkdir()

    def executable(name, body):
        path = folder / name
        path.write_text(f"#!{sys.executable}\n" + """
import json, os, sys
from pathlib import Path
def read():
    return json.loads(input())
def emit(**frame):
    print(json.dumps(frame), flush=True)
assert Path.home() != Path.cwd()
assert Path.home().resolve().parent == Path.cwd()
for key in ("USERPROFILE", "APPDATA", "LOCALAPPDATA", "XDG_CONFIG_HOME",
            "CODEX_HOME", "CLAUDE_CONFIG_DIR", "PI_CODING_AGENT_DIR", "COPILOT_HOME"):
    if key in os.environ:
        assert Path(os.environ[key]).resolve().is_relative_to(Path.home().resolve())
""" + body, encoding="utf-8")
        path.chmod(0o700)

    editor = """
data = Path(sys.argv[sys.argv.index("--user-data-dir") + 1])
extensions = Path(sys.argv[sys.argv.index("--extensions-dir") + 1])
assert data.parent.resolve() == extensions.parent.resolve() == Path.cwd()
portable = Path(os.environ["VSCODE_PORTABLE"])
assert data == portable/"user-data" and extensions == portable/"extensions"
assert "--disable-extensions" in sys.argv and "--use-inmemory-secretstorage" in sys.argv
script = Path(next(a.split("=", 1)[1] for a in sys.argv if a.startswith("--extensionTestsPath=")))
assert script.is_file() and (script.parent/"package.json").is_file()
servers = json.loads((data/"User/mcp.json").read_bytes())["servers"]
assert list(servers) == ["neverd"] and "env" not in servers["neverd"]
(script.parent/"result.json").write_text(json.dumps(["docs__search"]))
"""
    executable("code", editor)
    assert manage("test", "vscode") == {"scope": "client", "tools": tools[1:2]}
    executable("code", editor.replace("docs__search", "unknown"))
    assert manage("test", "vscode") == {"scope": "changed", "tools": []}
    executable("code", 'emit(neverd=["math__square"])')
    assert manage("test", "vscode") == {"scope": "client-failed", "tools": tools}

    executable("codex", """
assert sys.argv[1:] == ["app-server"]
config = (Path(os.environ["CODEX_HOME"]) / "config.toml").read_text()
assert "neverd" in config and "custom" not in config
assert read()["method"] == "initialize"
emit(id=1, result={})
assert read()["method"] == "initialized"
assert read()["method"] == "mcpServerStatus/list"
emit(id=2, result={"data": [{"name":"other", "tools":{"private":{}}},
                            {"name":"neverd", "tools":{"docs__search":{}}}]})
""")
    assert manage("test", "codex") == {"scope": "client", "tools": tools[1:2]}

    executable("claude", """
assert "--strict-mcp-config" in sys.argv
profile = Path(sys.argv[sys.argv.index("--mcp-config") + 1])
assert list(json.loads(profile.read_bytes())["mcpServers"]) == ["neverd"]
def respond(request, data):
    emit(type="control_response", response={"subtype":"success",
         "request_id":request["request_id"], "response":data})
init = read()
assert init["request"]["subtype"] == "initialize"
respond(init, {})
for status in ("pending", "connected"):
    query = read()
    assert query["request"] == {"subtype":"mcp_status"}
    respond(query, {"mcpServers":[{"name":"neverd", "status":status,
                                    "tools":[{"name":"math__square"}]}]})
""")
    assert manage("test", "claude-code") == {"scope": "client", "tools": tools[-1:]}
    executable("grok", """
assert sys.argv[1:] == ["mcp", "list-tools", "neverd"]
print("Tools for neverd (1):")
print("- docs__find (query)")
""")
    assert manage("test", "grok") == {"scope": "client", "tools": tools[:1]}
    executable("cursor-agent", """
print("unrelated local diagnostics", file=sys.stderr)
sys.exit(1)
""")
    assert manage("test", "cursor") == {"scope": "client-failed", "tools": tools}
    executable("opencode", """
assert sys.argv[1:3] == ["--pure", "run"]
config = Path.home() / ".config/opencode/opencode.json"
assert list(json.loads(config.read_bytes())["mcp"]) == ["neverd"]
provider = json.loads(os.environ["OPENCODE_CONFIG_CONTENT"])
assert provider["enabled_providers"] == ["toolcenter"]
assert provider["provider"]["toolcenter"]["npm"].startswith("file:")
assert provider["model"] == provider["small_model"] == "toolcenter/probe"
emit(type="text", part={"text": json.dumps(["neverd_docs__search"])})
""")
    assert manage("test", "opencode") == {"scope": "client", "tools": tools[1:2]}
    # Older clients can still report a connection. Don't mislabel that as
    # an inventory when the local provider wasn't loaded.
    executable("opencode", """
if "run" in sys.argv:
    sys.exit(1)
assert sys.argv[1:] == ["--pure", "mcp", "list"]
print("✓ neverd connected")
""")
    assert manage("test", "opencode") == {"scope": "health", "tools": tools}

    executable("qwen", """
assert sys.argv[sys.argv.index("-p")+1] == "/about"
assert os.environ["OPENAI_API_KEY"] == "local-only"
assert json.loads((Path.home()/".qwen/settings.json").read_bytes()).keys() == {"mcpServers"}
emit(type="system", subtype="init", mcp_servers=[{"name":"neverd","status":"connected"}],
     tools=["read", "mcp__other__docs__find", "mcp__neverd__math__square"])
""")
    assert manage("test", "qwen") == {"scope": "client", "tools": tools[-1:]}
    executable("qwen", """
emit(type="system", subtype="init", mcp_servers=[{"name":"neverd","status":"disconnected"}],
     tools=["mcp__neverd__math__square"])
""")
    assert manage("test", "qwen") == {"scope": "client-failed", "tools": tools}

    # npm global bin links point into the matching installed package. Do
    # not load packages from the working directory or use a package runner.
    def package(name, package, entry):
        dest = root / "node_modules" / package / entry
        dest.parent.mkdir(parents=True)
        (folder / name).rename(dest)
        (folder / name).symlink_to(dest)
        return dest.parents[1]

    executable("omp", "raise AssertionError('do not start an interactive session')")
    omp = package("omp", "@oh-my-pi/pi-coding-agent", "dist/cli.js")
    assert manage("test", "omp") == {"scope": "omp-missing", "tools": tools}
    (omp / "src/mcp").mkdir(parents=True)
    for name in ("config.ts", "client.ts"):
        (omp / "src/mcp" / name).touch()
    executable("bun", """
assert sys.argv[1] == "--no-install"
assert Path(sys.argv[2]).is_file() and Path(sys.argv[3]).name == "mcp"
path = Path(os.environ["PI_CODING_AGENT_DIR"]) / "mcp.json"
assert path == Path.home()/".omp/agent/mcp.json"
assert list(json.loads(path.read_bytes())["mcpServers"]) == ["neverd"]
emit(neverd=["math__square"])
""")
    assert manage("test", "omp") == {"scope": "module", "tools": tools[-1:]}
    executable("bun", 'emit(neverd=["unknown"])')
    assert manage("test", "omp") == {"scope": "changed", "tools": []}
    executable("bun", 'emit(neverd=[None])')
    assert manage("test", "omp") == {"scope": "client-failed", "tools": tools}

    executable("gemini", """
assert sys.argv[1:] == ["mcp", "list"]
print("✓ neverd: gateway (stdio) - Connected", file=sys.stderr)
""")
    gemini = package("gemini", "@google/gemini-cli", "bundle/gemini.js")
    assert manage("test", "gemini") == {"scope": "health", "tools": tools}
    core = gemini.parent / "gemini-cli-core/dist/index.js"
    core.parent.mkdir(parents=True)
    core.touch()
    executable("node", """
assert Path(sys.argv[1]).is_file() and Path(sys.argv[2]).name == "index.js"
assert Path(sys.argv[3]) == Path.home()/".gemini/settings.json"
print("Registering notification handlers")
emit(neverd=["docs__find"])
""")
    assert manage("test", "gemini") == {"scope": "module", "tools": tools[:1]}

    executable("copilot", r"""
assert os.environ["COPILOT_OFFLINE"] == "true" and "--no-auto-login" in sys.argv
assert os.environ["COPILOT_MODEL"] == "local"
assert "--disable-builtin-mcps" in sys.argv and "--stdio" in sys.argv
assert list(json.loads((Path.home()/".copilot/mcp-config.json").read_bytes())["mcpServers"]) == ["neverd"]
def receive(method):
    incoming = sys.stdin.buffer
    size = int(incoming.readline().split(b":")[1])
    assert incoming.readline() == b"\r\n"
    frame = json.loads(incoming.read(size))
    assert frame["method"] == method and frame["jsonrpc"] == "2.0"
    if method != "session.create":
        assert frame["params"]["sessionId"] == "local"
    return frame
def write(**message):
    data = json.dumps(dict(jsonrpc="2.0", **message)).encode()
    sys.stdout.buffer.write(b"Content-Length: %d\r\n\r\n" % len(data) + data)
    sys.stdout.buffer.flush()
query = receive("session.create")
assert not query["params"]["enableFileHooks"]
write(id=query["id"], result={"sessionId":"local"})
for state in ("pending", "connected"):
    query = receive("session.mcp.list")
    write(method="session.event", params={})
    write(id=query["id"], result={"servers":[{"name":"neverd","status":state}]})
query = receive("session.mcp.listTools")
assert query["params"]["serverName"] == "neverd"
write(id=query["id"], result={"tools":[{"name":"docs__search"}]})
write(id=receive("session.destroy")["id"], result={"success":True})
""")
    assert manage("test", "copilot") == {"scope": "client", "tools": tools[1:2]}
    executable("copilot", r'print("Content-Length: -1\r\n\r\n")')
    assert manage("test", "copilot") == {"scope": "client-failed", "tools": tools}


def check_opencode_paths(manage, path):
    # Never guess which of the user's two default files to update, or
    # silently retarget a button drawn before the second file appeared.
    path.parent.mkdir(parents=True)
    alternate = path.with_suffix(".jsonc")
    prefs = b'{"theme":"dark"}'
    alternate.write_bytes(prefs)
    assert manage("connect", "opencode", path.as_posix())["registration"] == "invalid"
    assert alternate.read_bytes() == prefs and not path.exists()
    assert manage("connect", "opencode", alternate.as_posix())["registration"] == "added"
    saved = alternate.read_bytes()
    for action in ("test", "disconnect"):
        assert manage(action, "opencode", path.as_posix())["registration"] == "invalid"
        assert alternate.read_bytes() == saved
    assert manage("disconnect", "opencode", alternate.as_posix())["registration"] == "removed"
    other = b'{"mcp":{"neverd":{"type":"local","command":["keep"],"enabled":false}}}'
    path.write_bytes(other)
    for action in ("status", "connect", "test", "disconnect"):
        assert manage(action, "opencode")["registration"] == "invalid"
        assert path.read_bytes() == other and alternate.read_bytes() == prefs
    path.unlink()
    alternate.unlink()
    if os.name != "nt":
        alternate.symlink_to(path.parent / "absent")
        assert manage("connect", "opencode")["registration"] == "invalid"
        assert alternate.is_symlink() and not path.exists()
        alternate.unlink()


def client_env(root):
    search = [str(root / "bin")]
    if os.name == "nt" and os.environ.get("NEVERD_TEST_QT_BIN"):
        search.append(os.environ["NEVERD_TEST_QT_BIN"])
    return dict(os.environ, HOME=str(root), USERPROFILE=str(root),
                APPDATA=str(root / "AppData"), XDG_CONFIG_HOME=str(root / ".config"),
                CLAUDE_CONFIG_DIR="", CODEX_HOME="", PI_CODING_AGENT_DIR="",
                OPENCODE_CONFIG="", COPILOT_HOME="", PATH=os.pathsep.join(search))


def check_locked_keys(cli, root):
    # Exercise the actual asynchronous workspace path without a personal
    # keychain prompt. A malformed marker cannot authorize any key action.
    home = root / "Harness"
    marker = home / "client-backups" / "protection"
    marker.parent.mkdir(parents=True)
    data = b'{"version":3,"wrapped":"invalid"}'
    marker.write_bytes(data)
    path = (root / "key.ndkey").as_posix()
    folder = (root / "client-backups").as_posix()
    with workspace(cli, home, client_env(root)) as manage:
        overview = manage("backup-overview")
        assert overview["locked"] and overview["encrypted"]
        for args in (("create-backup-key", path), ("rotate-backups", path),
                     ("resume-rotation",), ("recover-backups", path),
                     ("export-backups", root.as_posix()), ("preview-import", folder, path),
                     ("import-backups", folder, path, "stale")):
            assert manage(*args) == {"registration": "key-blocked"}
        for row in manage("clients")["clients"]:
            assert Path(row["path"]).is_relative_to(root)
            assert manage("connect", row["id"])["registration"] == "backup-locked"
            assert not Path(row["path"]).exists()
        assert marker.read_bytes() == data
        assert not Path(path).exists() and not Path(folder).exists()


def undo(manage, name, index=0):
    row = next(item for item in manage("clients")["clients"] if item["id"] == name)
    if not row.get("hasHistory"):
        return None
    args = (name, row["path"])
    versions = manage("history", *args).get("versions", [])
    if not versions:
        return None
    selected = versions[index]["id"]
    preview = manage("preview", *args, selected)
    if preview["registration"] != "preview":
        return None
    assert "neverd" in preview["diff"] and "NEVERD_HARNESS_REGISTRATION" not in preview["diff"]
    return ("restore", *args, selected, preview["revision"])


def check_backups(cli, root):
    home = root / "Harness"
    env = client_env(root)
    directory = home / "client-backups"
    path = root / ".claude.json"
    name = "claude-code"
    before = b'{"preferences":{"local":"preserve-me"},"number":1.100}\r\n'
    root.mkdir()
    path.write_bytes(before)
    with workspace(cli, home, env) as manage:
        assert not undo(manage, name) and not directory.exists()
        directory.parent.mkdir(exist_ok=True)
        directory.write_bytes(b"not a directory")
        assert manage("connect", name)["registration"] == "backup-failed"
        assert path.read_bytes() == before and directory.read_bytes() == b"not a directory"
        directory.unlink()
        if os.name != "nt":
            elsewhere = root / "shared"
            elsewhere.mkdir()
            directory.symlink_to(elsewhere, target_is_directory=True)
            assert manage("connect", name)["registration"] == "backup-failed"
            assert path.read_bytes() == before and not list(elsewhere.iterdir())
            directory.unlink()
        assert manage("connect", name)["registration"] == "added"
        request = undo(manage, name)
        assert request and "preserve-me" not in json.dumps(manage("clients"))
        backup, = directory.glob("*.json")
        saved = backup.read_bytes()
        assert base64.b64decode(json.loads(saved)["content"]) == before
        if os.name != "nt":
            assert backup.stat().st_mode & 0o777 == 0o600
        assert manage("connect", name)["registration"] == "existing"
        assert manage("test", name)["scope"] == "not-installed"
        assert backup.read_bytes() == saved

    with workspace(cli, home, env) as manage:
        assert undo(manage, name) == request
        connected = path.read_bytes()
        # The same settings copied to another profile are not a restore target.
        assert manage("restore", name, str(root / "other"), *request[-2:])["registration"] == "invalid"
        assert path.read_bytes() == connected and not (root / "other").exists()
        changed = json.loads(connected)
        changed["mcpServers"]["neverd"]["disabled"] = True
        custom = json.dumps(changed).encode()
        path.write_bytes(custom)
        assert not undo(manage, name)
        assert manage(*request)["registration"] != "restored"
        assert path.read_bytes() == custom and backup.read_bytes() == saved
        # A valid marker from the other group layout is not the one we wrote.
        relabelled = connected.replace(b'-group"', b'"')
        assert relabelled != connected
        path.write_bytes(relabelled)
        assert manage(*request)["registration"] == "restore-blocked"
        assert path.read_bytes() == relabelled and backup.read_bytes() == saved
        path.write_bytes(connected)
        backup.write_bytes(saved.replace(b'"content":"', b'"content":"AAAA'))
        assert not undo(manage, name)
        assert manage(*request)["registration"] != "restored"
        assert manage("disconnect", name)["registration"] == "backup-failed"
        assert path.read_bytes() == connected
        backup.write_bytes(saved)
        assert manage("disconnect", name)["registration"] == "removed"
        # A stale click cannot undo the opposite change, even at the same path.
        assert manage(*request)["registration"] != "restored"
        assert path.read_bytes() == before
        newer = undo(manage, name)
        assert newer and newer != request
        occupied = b'{"mcpServers":{"neverd":{"command":"mine"}}}'
        path.write_bytes(occupied)
        assert manage(*newer)["registration"] != "restored"
        assert path.read_bytes() == occupied
        path.unlink()
        assert not undo(manage, name) and manage(*newer)["registration"] != "restored"
        assert not path.exists()
        path.write_bytes(before)
        assert manage(*newer)["registration"] == "restored"
        assert path.read_bytes() == connected and undo(manage, name)
        assert manage(*newer)["registration"] != "restored"
        assert backup.exists()

        # An absent file is distinct from a pre-existing empty TOML file.
        for client, target in (("cursor", root / ".cursor/mcp.json"),
                               ("codex", root / ".codex/config.toml")):
            assert manage("connect", client)["registration"] == "added"
            request = undo(manage, client)
            if os.name != "nt":
                target.chmod(0o400)
                assert manage(*request)["registration"] == "unavailable"
                assert target.exists() and undo(manage, client) == request
                target.chmod(0o600)
            assert manage(*request)["registration"] == "restored"
            assert not target.exists()
            assert manage(*undo(manage, client))["registration"] == "restored"
            assert target.exists()
            assert manage(*undo(manage, client))["registration"] == "restored"
            assert not target.exists()
        target.touch()
        assert manage("connect", "codex")["registration"] == "added"
        assert manage(*undo(manage, "codex"))["registration"] == "restored"
        assert target.read_bytes() == b""

        # A file created by Tool Center now holds the user's own server,
        # too. Removing it wholesale would lose that server and the new key.
        cursor = root / ".cursor/mcp.json"
        assert manage("connect", "cursor")["registration"] == "added"
        added = json.loads(cursor.read_bytes())
        added["theme"] = "new"
        added["mcpServers"]["other"] = {"command": "keep"}
        cursor.write_text(json.dumps(added, indent=2), encoding="utf-8")
        assert manage(*undo(manage, "cursor"))["registration"] == "restored"
        del added["mcpServers"]["neverd"]
        assert json.loads(cursor.read_bytes()) == added

        # An exact restore can put back the original "-group" marker even
        # when another server now shares that group. Undo must recognize it.
        assert manage(*undo(manage, "cursor"))["registration"] == "restored"
        assert manage(*undo(manage, "cursor"))["registration"] == "restored"
        assert json.loads(cursor.read_bytes()) == added


def check_history(cli, root):
    root.mkdir()
    home = root / "Harness"
    args = ("claude-code", (root / ".claude.json").as_posix())
    path = Path(args[1])
    before = b'{"preferences":"private-setting","number":1.100}\r\n'
    path.write_bytes(before)
    with workspace(cli, home, client_env(root)) as manage:
        assert manage("connect", *args)["registration"] == "added"
        backup, = (home / "client-backups").glob("*.json")
        # A v1 single-slot installation has no date or history index.
        record = json.loads(backup.read_bytes())
        legacy = {key: record[key] for key in
                  ("version", "registration", "id", "action", "existed", "content")}
        canonical = json.dumps(legacy, sort_keys=True, separators=(",", ":")).encode()
        legacy["sha256"] = hashlib.sha256(canonical).hexdigest()
        backup.write_text(json.dumps(legacy), encoding="utf-8")
        first, = manage("history", *args)["versions"]
        assert first["id"] == legacy["id"] and first["created"] > 0
        assert manage("disconnect", *args)["registration"] == "removed"
        assert manage("connect", *args)["registration"] == "added"

    with workspace(cli, home, client_env(root)) as manage:
        history = manage("history", *args)
        latest, middle, oldest = history["versions"]
        assert first == oldest and latest["id"] != oldest["id"]
        assert manage("preview", *args, middle["id"])["registration"] == "unchanged"
        assert manage("preview", *args, "../missing")["registration"] == "restore-blocked"
        request = undo(manage, args[0], 2)
        assert request[3] == oldest["id"]
        preview = manage("preview", *args, request[3])
        assert preview["operation"] == "remove" and preview["diff"].startswith("- ")
        assert "private-setting" not in json.dumps([history, preview])
        assert "gateway" in preview["diff"]
        saved = backup.read_bytes()
        assert manage(*request[:-1])["registration"] == "restore-blocked"
        assert manage(*request[:3], latest["id"], request[-1])["registration"] == "restore-blocked"
        # A later edit makes confirmation stale, not a reason to overwrite it.
        path.write_bytes(path.read_bytes().replace(b"private-setting", b"new-setting"))
        current = path.read_bytes()
        assert manage(*request)["registration"] == "restore-blocked"
        assert path.read_bytes() == current and backup.read_bytes() == saved
        request = undo(manage, args[0], 2)
        archive = Path(str(backup) + ".history") / (oldest["id"] + ".json")
        archived = archive.read_bytes()
        if os.name != "nt":
            assert archive.stat().st_mode & 0o777 == 0o600
            archive.unlink()
            archive.symlink_to(backup)
            assert not undo(manage, args[0], 2)
            archive.unlink()
        archive.write_bytes(b"{}")
        assert manage(*request)["registration"] == "restore-blocked"
        assert path.read_bytes() == current and backup.read_bytes() == saved
        archive.write_bytes(archived)
        assert manage(*request)["registration"] == "restored"
        assert path.read_bytes() == before.replace(b"private-setting", b"new-setting")
        versions = manage("history", *args)["versions"]
        assert versions[0]["restore"] and versions[1:] == history["versions"]
        path.write_bytes(b'{"mcpServers":{"later":{"command":"keep"}},"n":1.100}')
        preview = manage("preview", *args, middle["id"])
        assert preview["operation"] == "add" and preview["diff"].startswith("+ ")
        assert "later" not in preview["diff"]
        assert manage(*undo(manage, args[0], 2))["registration"] == "restored"
        assert b'"later":{"command":"keep"}' in path.read_bytes() and b'1.100' in path.read_bytes()
        for _ in range(5):
            assert manage("disconnect", *args)["registration"] == "removed"
            assert manage("connect", *args)["registration"] == "added"
        assert len(manage("history", *args)["versions"]) == 10
        assert len(list(archive.parent.glob("*.json"))) == 9 and not archive.exists()
        assert manage("preview", *args, oldest["id"])["registration"] == "restore-blocked"


def check_retention(cli, root):
    root.mkdir()
    home = root / "Harness"
    name = "claude-code"
    path = root / ".claude.json"
    args = (name, path.as_posix())
    path.write_bytes(b'{"prefs":"private-setting","n":1.100}\r\n')
    with workspace(cli, home, client_env(root)) as manage:
        assert manage("connect", *args)["registration"] == "added"
        head, = (home / "client-backups").glob("*.json")
        directory = Path(str(head) + ".history")
        initial = manage("history", *args)
        assert initial["retention"] == 10 and initial["maxRetention"] > 10
        for value in ("0", "-1", "2.5", "bad", str(initial["maxRetention"] + 1)):
            assert manage("set-retention", *args, value, initial["revision"])["registration"] == "history-blocked"
        assert manage("history", *args) == initial
        assert manage("set-retention", *args, "12", initial["revision"])["registration"] == "history-updated"
        for _ in range(6):
            assert manage("disconnect", *args)["registration"] == "removed"
            assert manage("connect", *args)["registration"] == "added"
        assert manage("connect", "cursor")["registration"] == "added"
        other = manage("status", "cursor")["path"]
        other_history = manage("history", "cursor", other)
        assert other_history["retention"] == 10
        other_bytes = Path(other).read_bytes()

    with workspace(cli, home, client_env(root)) as manage:
        def history():
            return manage("history", *args)

        def edit(action, value, listing):
            return manage(action, *args, value, listing["revision"])["registration"]

        full = history()
        assert full["retention"] == len(full["versions"]) == 12
        assert len(list(directory.glob("*.json"))) == 11
        assert "private-setting" not in json.dumps(full)
        # History management is independent of the current client settings.
        saved = path.read_bytes().replace(b'private-setting', b'latest-choice')
        path.write_bytes(saved)
        stale_restore = undo(manage, name)
        versions = full["versions"]
        assert edit("delete-backup", "../outside", full) == "history-blocked"
        assert edit("delete-backup", other_history["versions"][0]["id"], full) == "history-blocked"
        assert edit("clear-old", versions[1]["id"], full) == "history-blocked"
        assert history() == full
        removed = versions[3]["id"]
        assert edit("delete-backup", removed, full) == "history-updated"
        assert not (directory / (removed + ".json")).exists()
        assert history()["versions"] == versions[:3] + versions[4:]
        assert manage(*stale_restore)["registration"] == "restore-blocked"
        assert edit("clear-old", versions[0]["id"], full) == "history-blocked"
        assert edit("set-retention", "1", full) == "history-blocked"
        assert manage("preview", *args, removed)["registration"] == "restore-blocked"
        assert path.read_bytes() == saved

        # An unrecognized sibling is never part of cleanup. A damaged or
        # linked indexed archive must block removal, not be followed.
        unrelated = directory / "untouched.json"
        unrelated.write_bytes(b"keep")
        victim = directory / (versions[-1]["id"] + ".json")
        archived = victim.read_bytes()
        current = history()
        victim.write_bytes(b"{}")
        assert edit("set-retention", "2", current) == "history-blocked"
        assert edit("clear-old", versions[0]["id"], current) == "history-blocked"
        assert history() == current and victim.read_bytes() == b"{}"
        if os.name != "nt":
            victim.unlink()
            victim.symlink_to(path)
            assert edit("delete-backup", versions[-1]["id"], current) == "history-blocked"
            assert victim.is_symlink() and path.read_bytes() == saved
            victim.unlink()
        victim.write_bytes(archived)
        if os.name != "nt" and os.geteuid() != 0:
            directory.chmod(0o500)
            try:
                assert edit("clear-old", versions[0]["id"], current) == "history-blocked"
                assert history() == current and victim.read_bytes() == archived
            finally:
                directory.chmod(0o700)
        assert edit("set-retention", "4", current) == "history-updated"
        assert history()["versions"] == versions[:3] + versions[4:5]
        assert len(list(directory.glob("*.json"))) == 4
        # Deleting the current head must not bring back entries that were
        # present in older indexes, or give them exact-file restore rights.
        assert edit("delete-backup", versions[0]["id"], history()) == "history-updated"
        assert history()["versions"] == versions[1:3] + versions[4:5]
        assert "content" not in json.loads(head.read_bytes())
        assert path.read_bytes() == saved
        assert undo(manage, name, 1)
        assert edit("clear-old", versions[1]["id"], history()) == "history-updated"
        assert history()["versions"] == versions[1:2] and history()["retention"] == 4
        assert edit("delete-backup", versions[1]["id"], history()) == "history-updated"
        assert history()["versions"] == [] and history()["retention"] == 4
        assert list(directory.iterdir()) == [unrelated] and unrelated.read_bytes() == b"keep"
        assert path.read_bytes() == saved
        assert manage("history", "cursor", other) == other_history and Path(other).read_bytes() == other_bytes

    with workspace(cli, home, client_env(root)) as manage:
        empty = manage("history", *args)
        assert empty["retention"] == 4 and not empty["versions"]
        assert manage("set-retention", *args, "1", empty["revision"])["registration"] == "history-updated"
        assert manage("disconnect", *args)["registration"] == "removed"
        assert manage(*undo(manage, name))["registration"] == "restored"
        assert path.read_bytes() == saved
        assert len(manage("history", *args)["versions"]) == 1
        assert list(directory.iterdir()) == [unrelated]

        # Once the latest edit is deleted, the newest *remaining* version
        # must not remove a file created since that earlier edit.
        cursor = ("cursor", other)
        assert manage("disconnect", *cursor)["registration"] == "removed"
        assert manage("connect", *cursor)["registration"] == "added"
        listing = manage("history", *cursor)
        for _ in range(2):
            assert manage("delete-backup", *cursor, listing["versions"][0]["id"],
                          listing["revision"])["registration"] == "history-updated"
            listing = manage("history", *cursor)
        assert listing["versions"] == other_history["versions"]
        assert Path(other).read_bytes() == other_bytes
        assert manage("preview", *cursor, listing["versions"][0]["id"])["operation"] == "remove"
        assert manage(*undo(manage, "cursor"))["registration"] == "restored"
        assert json.loads(Path(other).read_bytes()) == {}


def check_overview(cli, root):
    root.mkdir()
    home = root / "Harness"
    directory = home / "client-backups"
    with workspace(cli, home, client_env(root)) as manage:
        def overview():
            data = manage("backup-overview")
            return {row["id"]: row for row in data["clients"]}

        def select(rows, *names):
            return [arg for name in names for arg in (name, rows[name]["revision"])]

        agents = {r["id"]: Path(r["path"]) for r in manage("clients")["clients"]}
        rows = overview()
        assert set(rows) == set(agents) and len(rows) == 13
        assert all(r["count"] == r["bytes"] == r["latest"] == 0 for r in rows.values())
        assert not directory.exists()
        names = ("codex", "claude-code", "cursor")
        # A policy can be configured before a client has ever been connected.
        selected = select(rows, *names)
        plan = manage("preview-backups", "6", *selected)
        assert plan["registration"] == "batch-preview" and not directory.exists()
        assert manage("apply-backups", "6", plan["revision"], *selected)["updated"] == 3
        assert all(not p.exists() for p in agents.values())
        for name in names:
            path = agents[name]
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'# private-setting\n' if name == "codex" else b'{"private-setting":1.100}')
            for _ in range(2):
                assert manage("connect", name)["registration"] == "added"
                assert manage("disconnect", name)["registration"] == "removed"
            path.write_bytes(path.read_bytes().replace(b"private-setting", b"later-setting"))
        live = {name: agents[name].read_bytes() for name in names}

        def files():
            return {f:f.read_bytes() for f in directory.rglob("*") if f.is_file()}

        def size(name):
            return sum(len(b) for p, b in files().items()
                       if p.relative_to(directory).parts[0].startswith(name + "-v1-"))

        saved = files()
        rows = overview()
        assert rows["omp"]["retention"] == 10
        for name in names:
            versions = manage("history", name, agents[name].as_posix())["versions"]
            assert rows[name]["latest"] == versions[0]["created"]
            assert rows[name]["count"] == 4 and rows[name]["bytes"] == size(name)
        selected = select(rows, *names[:2])
        for args in ([], selected[:-1], selected * 2, ["unknown", "x"]):
            assert manage("preview-backups", "clear-old", *args)["registration"] == "batch-blocked"
        assert manage("preview-backups", "0", *selected)["registration"] == "batch-blocked"
        plan = manage("preview-backups", "2", *selected)
        assert plan["deleted"] == 4 and all(r["remaining"] == 2 for r in plan["clients"])
        assert not any(s in json.dumps([rows, plan]) for s in ("private-setting", "later-setting", "content"))
        for choice, group in (("clear-old", selected), ("2", selected[:2])):
            assert manage("apply-backups", choice, plan["revision"], *group)["registration"] == "batch-blocked"
        assert files() == saved
        # Even a stale last row must block the *first* write.
        assert manage("set-retention", "claude-code", agents["claude-code"].as_posix(),
                      "5", manage("history", "claude-code", agents["claude-code"].as_posix())["revision"])["registration"] == "history-updated"
        changed = files()
        assert manage("apply-backups", "2", plan["revision"], *selected)["registration"] == "batch-blocked"
        assert files() == changed
        selected = select(overview(), *names[:2])
        plan = manage("preview-backups", "2", *selected)
        assert manage("apply-backups", "2", plan["revision"], *selected)["registration"] == "batch-applied"
        rows = overview()
        assert all(rows[n]["retention"] == rows[n]["count"] == 2 for n in names[:2])
        assert rows["cursor"]["count"] == 4 and rows["cursor"]["retention"] == 6
        selected = select(rows, *names[:2], "omp")
        before = files()
        plan = manage("preview-backups", "clear-old", *selected)
        assert plan["deleted"] == 2 and plan["freedBytes"] > 0 and files() == before
        victim = next(directory.glob("claude-code-*.history/*.json"))
        victim.write_bytes(b"x" * len(before[victim]))
        broken = files()
        assert manage("apply-backups", "clear-old", plan["revision"], *selected)["registration"] == "batch-blocked"
        assert files() == broken
        victim.unlink()
        assert not overview()["claude-code"]["available"]
        assert overview()["codex"]["available"]
        victim.write_bytes(before[victim])
        assert manage("apply-backups", "clear-old", plan["revision"], *selected)["updated"] == 2
        after = overview()
        assert sum(rows[n]["bytes"] - after[n]["bytes"] for n in names) == plan["freedBytes"]
        for row in plan["clients"]:
            assert row.get("freedBytes", 0) == row["bytes"] - after[row["id"]]["bytes"]
        assert all(after[n]["count"] == 1 and after[n]["retention"] == 2 for n in names[:2])
        assert after["cursor"] == rows["cursor"] and after["omp"] == rows["omp"]
        assert all(agents[name].read_bytes() == live[name] for name in names)
        # Changing the default destination invalidates even a zero-count
        # selection. Setting a limit must never create client folders.
        empty = select(after, "opencode")
        pending = manage("preview-backups", "5", *empty)
        alternate = Path(str(agents["opencode"]) + "c")
        alternate.parent.mkdir(parents=True, exist_ok=True)
        alternate.write_bytes(b"{}")
        assert manage("apply-backups", "5", pending["revision"], *empty)["registration"] == "batch-blocked"
        assert not agents["opencode"].exists() and alternate.read_bytes() == b"{}"


def check_batch_restore(cli, root):
    root.mkdir()
    home = root / "Harness"
    with workspace(cli, home, client_env(root)) as manage:
        def overview():
            return {row["id"]: row for row in manage("backup-overview")["clients"]}

        names = ("codex", "cursor", "opencode", "omp", "gemini", "claude-code")
        paths = {r["id"]: Path(r["path"]) for r in manage("clients")["clients"] if r["id"] in names}
        for name, path in paths.items():
            assert path.is_relative_to(root)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'# private-setting\r\n' if name == "codex" else
                             b'{"pref":"private-setting","n":1.100}\r\n')
            for action in ("connect", "disconnect", "connect"):
                assert manage(action, name)["registration"] in ("added", "removed")
        assert manage("disconnect", "claude-code")["registration"] == "removed"
        # Both the JSON and TOML client have new unrelated settings.
        later = b'{"pref":"new","mcpServers":{"personal":{"command":"keep"}},"n":1.100}\r\n'
        paths["claude-code"].write_bytes(later)
        paths["codex"].write_bytes(paths["codex"].read_bytes() + b'[mcp_servers.personal]\r\ncommand="keep"\r\n')
        safe_cursor = paths["cursor"].read_bytes()
        paths["cursor"].write_bytes(b'{"mcpServers":{"neverd":{"command":"mine"}}}')

        rows = overview()

        def choose(name, index):
            row = rows[name]
            assert row["path"] == paths[name].as_posix()
            return [name, row["path"], row["versions"][index]["id"]]

        picks = (choose("codex", 2) + choose("cursor", 0) + choose("opencode", 0) +
                 choose("omp", 1) + choose("gemini", 2) + choose("claude-code", 2))
        for invalid in ([], picks[:-1], picks + picks[:3], ["unknown", *picks[1:]],
                        ["codex", "relative", *picks[2:]]):
            assert manage("preview-backups", "restore", *invalid)["registration"] == "batch-blocked"
        original = {name: path.read_bytes() for name, path in paths.items()}
        plan = manage("preview-backups", "restore", *picks)
        assert plan["changes"] == 4 and plan["skipped"] == plan["unchanged"] == 1
        review = {item["id"]: item for item in plan["clients"]}
        assert review["codex"]["diff"].startswith("- ") and review["claude-code"]["diff"].startswith("+ ")
        assert "diff" not in review["cursor"] and "diff" not in review["omp"]
        assert not any(word in json.dumps(plan) for word in
                       ("private-setting", "personal", "mine", "NEVERD_HARNESS_REGISTRATION"))
        confirm = ["apply-backups", "restore", plan["revision"], *plan["decisions"]]
        assert manage(*confirm[:-1])["registration"] == "batch-blocked"
        changed = confirm.copy()
        changed[5] = rows["codex"]["versions"][0]["id"]
        assert manage(*changed)["registration"] == "batch-blocked"
        assert overview() == rows and all(paths[n].read_bytes() == original[n] for n in names)
        # A previewed conflict must not become eligible even if now resolved.
        # Changes to a live file or the selected history only skip that client.
        paths["cursor"].write_bytes(safe_cursor)
        stale = original["opencode"].replace(b"private-setting", b"later")
        paths["opencode"].write_bytes(stale)
        args = choose("gemini", 2)
        history = manage("history", *args[:2])
        assert manage("delete-backup", *args, history["revision"])["registration"] == "history-updated"
        gemini = overview()["gemini"]
        result = manage(*confirm)
        assert result["updated"] == 2 and result["skipped"] == 3
        assert result["unchanged"] == 1 and result["failed"] == 0
        assert paths["cursor"].read_bytes() == safe_cursor and paths["opencode"].read_bytes() == stale
        assert paths["gemini"].read_bytes() == original["gemini"]
        assert paths["codex"].read_bytes() == b'# private-setting\r\n[mcp_servers.personal]\r\ncommand="keep"\r\n'
        assert manage("status", "claude-code")["registration"] == "connected"
        assert b'"personal":{"command":"keep"}' in paths["claude-code"].read_bytes()
        assert b'"n":1.100' in paths["claude-code"].read_bytes()
        after = overview()
        assert after["gemini"] == gemini
        for name in ("cursor", "opencode", "omp"):
            assert after[name] == rows[name]
        for name in ("codex", "claude-code"):
            assert after[name]["versions"][0]["restore"]
            assert after[name]["versions"][1:] == rows[name]["versions"]
        assert manage(*confirm)["updated"] == 0 and overview() == after
        for name in ("codex", "claude-code"):
            assert manage(*undo(manage, name))["registration"] == "restored"
            assert paths[name].read_bytes() == original[name]


def check_batch_undo(cli, root):
    root.mkdir()
    home = root / "Harness 数据"
    log = home / "client-restore-history.json"
    env = client_env(root)

    def batches():
        return manage("backup-overview")["batches"]

    def restore(names):
        rows = {row["id"]: row for row in manage("backup-overview")["clients"]}
        args = [arg for name in names for arg in
                (name, rows[name]["path"], rows[name]["versions"][0]["id"])]
        plan = manage("preview-backups", "restore", *args)
        return ["apply-backups", "restore", plan["revision"], *plan["decisions"]]

    def preview(batch, *selected):
        plan = manage("preview-backups", "undo", batch, *selected)
        assert plan["registration"] == "batch-preview" and plan["undo"]
        return plan, ["apply-backups", "undo", batch, plan["revision"], *plan["decisions"]]

    def snapshot():
        return {p: (p.read_bytes(), p.stat().st_mtime_ns) for p in root.rglob("*")
                if p.is_file() and (p in paths.values() or p == log or "client-backups" in p.parts)}

    names = ("codex", "claude-code", "cursor", "opencode", "gemini", "omp", "grok", "kiro")
    with workspace(cli, home, env) as manage:
        paths = {r["id"]: Path(r["path"]) for r in manage("clients")["clients"] if r["id"] in names}
        assert batches() == [] and not log.exists()
        for name, path in paths.items():
            assert path.is_relative_to(root)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b'# private-setting\r\n' if path.suffix == ".toml" else
                             b'{"pref":"private-setting","n":1.100}\r\n')
            assert manage("connect", name)["registration"] == "added"
        assert manage("disconnect", "claude-code")["registration"] == "removed"
        # Conflict and unchanged before review; locked after review.
        cursor = paths["cursor"].read_bytes()
        paths["cursor"].write_bytes(b'{"mcpServers":{"neverd":{"command":"other"}}}')
        connected = paths["omp"].read_bytes()
        paths["omp"].write_bytes(b'{}')
        first = restore(names[:-1])
        lock = Path(str(paths["grok"]) + ".neverd.lock")
        lock.mkdir()
        result = manage(*first)
        lock.rmdir()
        assert (result["updated"], result["skipped"], result["unchanged"], result["failed"]) == (4, 1, 1, 1)
        batch = result["batchId"]
        paths["cursor"].write_bytes(cursor)
        paths["omp"].write_bytes(connected)
        second = manage(*restore(["kiro"]))["batchId"]
        assert [b["id"] for b in batches()] == [second, batch]
        assert not any(s in log.read_bytes() for s in
                       (b"private-setting", b"content", b"command", b"NEVERD_HARNESS", str(root).encode()))
        if os.name != "nt":
            assert log.stat().st_mode & 0o077 == 0

    with workspace(cli, home, env) as manage:
        assert [b["id"] for b in batches()] == [second, batch]
        assert batches()[1]["updated"] == 4 and batches()[1]["undone"] == 0
        actions = {row["id"]: row["action"] for row in batches()[1]["clients"]}
        assert actions["codex"] == "disconnect" and actions["claude-code"] == "connect"
        assert not any(actions[name] for name in ("cursor", "omp", "grok"))
        # Later manual preferences and servers must survive both inverse edits.
        paths["codex"].write_bytes(b'# later\r\n[mcp_servers.personal]\r\ncommand="keep"\r\n')
        paths["claude-code"].write_bytes(paths["claude-code"].read_bytes().replace(
            b'"mcpServers":{', b'"mcpServers":{"personal":{"command":"keep"},'))
        # Even an identical later gateway state must not be undone by an older batch.
        for action in ("connect", "disconnect"):
            manage(action, "gemini")
        before = snapshot()
        for wrong in (["cursor"], ["codex", "codex"], ["codex", "unknown"], ["kiro"]):
            assert manage("preview-backups", "undo", batch, *wrong)["registration"] == "batch-blocked"
        subset, partial = preview(batch, "codex", "opencode")
        assert {r["id"] for r in subset["clients"]} == {"codex", "opencode"}
        assert manage(*partial[:-4])["registration"] == "batch-blocked"
        plan, apply = preview(batch)
        rows = {r["id"]: r for r in plan["clients"]}
        assert set(rows) == {"codex", "claude-code", "opencode", "gemini"}
        assert plan["changes"] == 3 and plan["skipped"] == 1
        assert rows["codex"]["diff"].startswith("+ ") and rows["claude-code"]["diff"].startswith("- ")
        assert "diff" not in rows["gemini"] and "personal" not in json.dumps(plan)
        for invalid in (["preview-backups", "undo", "missing"], apply[:-1],
                        [*apply[:2], second, *apply[3:]], [*apply[:4], "cursor", *apply[5:]]):
            assert manage(*invalid)["registration"] == "batch-blocked"
        assert snapshot() == before
        paths["opencode"].write_bytes(b'{"late":true}')
        before = snapshot()
        result = manage(*partial)
        assert result["updated"] == result["skipped"] == 1
        assert snapshot()[paths["claude-code"]] == before[paths["claude-code"]]
        assert batches()[1]["undone"] == 1
        assert manage("preview-backups", "undo", batch, "codex")["registration"] == "batch-blocked"
        result = manage(*preview(batch, "claude-code")[1])
        assert result["updated"] == 1
        assert paths["codex"].read_bytes().startswith(b'# later\r\n[mcp_servers.personal]\r\ncommand="keep"\r\n')
        assert manage("status", "codex")["registration"] == "connected"
        assert paths["claude-code"].read_bytes() == (
            b'{"mcpServers":{"personal":{"command":"keep"}},"pref":"private-setting","n":1.100}\r\n')
        after = snapshot()
        for name in names[2:]:
            assert before[paths[name]] == after[paths[name]]
        assert batches()[1]["undone"] == 2
        assert not manage(*apply).get("updated") and snapshot() == after
        plan, retry = preview(batch)
        assert {r["id"] for r in plan["clients"]} == {"gemini", "opencode"}
        assert manage(*retry)["updated"] == 1
        assert b'"late":true' in paths["opencode"].read_bytes()
        assert batches()[1]["undone"] == 3
        # Deleted preimage: never fall back to a remaining older version.
        args = ("kiro", paths["kiro"].as_posix())
        history = manage("history", *args)
        assert manage("delete-backup", *args, history["versions"][0]["id"],
                      history["revision"])["registration"] == "history-updated"
        plan, apply = preview(second)
        assert not plan["changes"] and plan["skipped"] == 1
        before = snapshot()
        assert not manage(*apply).get("updated") and snapshot() == before
        pending = restore(["grok"])
        log.write_bytes(b'{"invalid":true}')
        before = snapshot()
        assert manage("backup-overview")["historyUnavailable"]
        assert manage(*pending)["registration"] == "batch-blocked"
        assert manage("preview-backups", "undo", batch)["registration"] == "batch-blocked"
        assert snapshot() == before


def check_interrupted_batch(cli, root):
    # Reproduce both sides of the atomic profile commit using real receipts,
    # including undo of a restore that deleted a Tool Center-created file.
    def digest(data):
        return hashlib.sha256(data).hexdigest() if data is not None else "absent"

    def state(path):
        return (path.read_bytes(), path.stat().st_mtime_ns) if path.exists() else (None, None)

    for phase in ("before", "after", "conflict", "undo"):
        folder = root / phase
        home = folder / "Harness"
        env = client_env(folder)
        log = home / "client-restore-history.json"
        with workspace(cli, home, env) as manage:
            path = Path(manage("connect", "codex")["path"])
            assert path.is_relative_to(folder)
            head = next((home / "client-backups").glob("codex-*.json"))
            prior, original = head.read_bytes(), path.read_bytes()
            row = json.loads(prior)
            plan = manage("preview-backups", "restore", "codex", path.as_posix(), row["id"])
            batch = manage("apply-backups", "restore", plan["revision"], *plan["decisions"])["batchId"]
            assert not path.exists()
            doing_undo = phase == "undo"
            if doing_undo:
                prior, original = head.read_bytes(), None
                plan = manage("preview-backups", "undo", batch, "codex")
                assert manage("apply-backups", "undo", batch, plan["revision"], *plan["decisions"])["updated"] == 1
                assert path.exists()
            before, after = json.loads(prior), json.loads(head.read_bytes())
            record = json.loads(log.read_bytes())
            rows = record["batches"][0]["clients"]
            if doing_undo:
                del rows[0]["undone"]
            else:
                rows[0] = {"id": "codex", "status": "not-run"}
                rows.append({"id": "cursor", "status": "not-run"})
            record["pending"] = dict(batch=batch, client="codex", snapshot=after["id"],
                                     prior=before["id"], priorDigest=before["sha256"],
                                     before=digest(original), after=digest(state(path)[0]), undo=doing_undo)
            del record["sha256"]
            record["sha256"] = digest(json.dumps(record, sort_keys=True, separators=(",", ":")).encode())
            log.write_text(json.dumps(record), encoding="utf-8")
            if phase == "before":
                path.write_bytes(original)
            elif phase == "conflict":
                path.write_bytes(b'# changed before restart\n')
        live = state(path)
        with workspace(cli, home, env) as manage:
            assert "pending" not in json.loads(log.read_bytes())
            receipt = state(log)
            summary = manage("backup-overview")["batches"][0]
            assert summary["interrupted"] and summary["id"] == batch
            assert summary["updated"] == int(phase in ("after", "undo"))
            assert summary["undone"] == int(doing_undo)
            if not doing_undo:
                assert summary["clients"][1]["registration"] == "not-run"
            if phase == "before":
                assert head.read_bytes() == prior
                assert summary["clients"][0]["registration"] == "not-run"
            if phase == "conflict":
                assert summary["clients"][0]["registration"] == "uncertain"
            plan = manage("preview-backups", "undo", batch)
            assert bool(plan.get("changes")) == (phase == "after")
            assert state(path) == live and state(log) == receipt


def check_clients(cli, root):
    # Keep all client profiles and optional native executables isolated.
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import tool_hub

    home = root / "Harness"
    env = client_env(root)
    groups = {"codex": None, "claude-code": "mcpServers", "opencode": "mcp",
              "grok": None, "omp": "mcpServers", "cursor": "mcpServers",
              "gemini": "mcpServers", "copilot": "mcpServers", "kiro": "mcpServers",
              "qwen": "mcpServers", "vscode": "servers", "windsurf": "mcpServers",
              "claude-desktop": "mcpServers"}
    with workspace(cli, home, env) as manage:
        initial = {row["id"]: row for row in manage("clients")["clients"]}
        assert set(initial) == set(groups)
        assert all(Path(row["path"]).is_relative_to(root) for row in initial.values())
        assert "error" in manage("test", "unknown")
        assert "error" in manage("test", "codex", "extra")
        check_opencode_paths(manage, Path(initial["opencode"]["path"]))
        omp = Path(initial["omp"]["path"])
        omp.parent.mkdir(parents=True)
        disabled = b'{"disabledServers":["neverd"],"mcpServers":{}}'
        omp.write_bytes(disabled)
        assert manage("connect", "omp")["registration"] == "existing"
        for action in ("test", "disconnect"):
            assert manage(action, "omp")["registration"] == "disabled"
            assert omp.read_bytes() == disabled
        omp.unlink()
        if os.name != "nt":
            shared = root / "shared"
            shared.mkdir()
            (root / ".codeium").symlink_to(shared, target_is_directory=True)
            assert manage("connect", "windsurf")["registration"] == "invalid"
            assert not list(shared.iterdir())
            (root / ".codeium").unlink()

        registered = {}
        for name, group in groups.items():
            path = Path(initial[name]["path"])
            assert not path.exists()
            assert manage("test", name)["registration"] == "missing"
            assert not path.exists()
            path.parent.mkdir(parents=True, exist_ok=True)
            if group:
                for invalid in (b"", b'{}\x00{"settings":true}'):
                    path.write_bytes(invalid)
                    for action in ("status", "connect", "test", "disconnect"):
                        assert manage(action, name)["registration"] == "invalid", name
                        assert path.read_bytes() == invalid
            before = b'# custom\r\n[ui]\r\nname = "Keep"' if not group else (
                '{ "theme": "dark", "' + group + '": {"other":{"command":"keep"}} }').encode()
            conflict = (before.replace(b'"other"', b'"neverd"') if group else
                        b'[mcp_servers.neverd]\ncommand = "keep"\n')
            path.write_bytes(conflict)
            for action in ("connect", "test", "disconnect"):
                assert manage(action, name)["registration"] == "conflict", name
                assert path.read_bytes() == conflict
            path.write_bytes(before)
            if os.name != "nt":
                shared = path.with_suffix(".shared")
                os.link(path, shared)
                assert manage("connect", name)["registration"] == "invalid", name
                assert path.samefile(shared) and path.read_bytes() == before
                shared.unlink()
            assert manage("connect", name)["registration"] == "added"
            original = path.read_bytes()
            assert manage("connect", name)["registration"] == "existing"
            assert path.read_bytes() == original
            if group:
                data = json.loads(original)
                entry = data[group]["neverd"]
                if name == "opencode":
                    assert entry["type"] == "local" and entry["command"][1:3] == ["gateway", "--stdio"]
                    assert "NEVERD_HARNESS_REGISTRATION" in entry["environment"]
                else:
                    assert entry["args"][:2] == ["gateway", "--stdio"]
                entry["custom"] = True
                path.write_text(json.dumps(data), encoding="utf-8")
            else:
                path.write_bytes(original + b"enabled = false\n")
            modified = path.read_bytes()
            for action in ("test", "disconnect"):
                assert manage(action, name)["registration"] == ("modified" if group else "disabled")
                assert path.read_bytes() == modified
            path.write_bytes(original)
            if os.name != "nt":
                os.link(path, shared)
                for action in ("test", "disconnect"):
                    assert manage(action, name)["registration"] == "invalid", name
                    assert path.samefile(shared) and path.read_bytes() == original
                shared.unlink()
            assert manage("disconnect", name)["registration"] == "removed"
            assert path.read_bytes() == before
            # Undo both directions after an unrelated edit, preserving
            # the new bytes rather than restoring a whole old profile.
            later = (before.replace(b'"dark"', b'"light"') if group else
                     before + b'\r\n[other]\r\nkey = "later"\r\n')
            path.write_bytes(later)
            assert manage(*undo(manage, name))["registration"] == "restored"
            assert manage("status", name)["registration"] == "connected"
            assert manage("disconnect", name)["registration"] == "removed"
            assert path.read_bytes() == later
            assert manage("connect", name)["registration"] == "added"
            current = path.read_bytes()
            changed = (current.replace(b'"light"', b'"auto"') if group else
                       current.replace(b'"later"', b'"changed"'))
            path.write_bytes(changed)
            # Select the state before the first restore, not the latest connect.
            assert not undo(manage, name, 1)
            assert manage(*undo(manage, name, 2))["registration"] == "restored"
            expected = later.replace(b'"light"', b'"auto"').replace(b'"later"', b'"changed"')
            assert path.read_bytes() == expected and undo(manage, name)
            assert manage("connect", name)["registration"] == "added"
            registered[path] = path.read_bytes()

        assert all(row["testable"] for row in manage("clients")["clients"])
        # The action must return a request id before discovery finishes. Back
        # cancels the probe; a new probe has its own completion.
        pending = manage("test", "omp", wait=False)
        assert pending["requestId"] > 0
        assert manage("cancel-test") == {"cancelled": True}
        for name in ("omp", "opencode", "gemini", "copilot", "qwen"):
            assert manage("test", name) == {"scope": "not-installed", "tools": []}, name
        assert manage("test", "kiro") == {"scope": "gateway", "tools": []}
        assert manage("test", "codex") == {"scope": "not-installed", "tools": []}

        def add(*args):
            result = manage(*(str(x) for x in args))
            assert "providers" in result, result

        add("add-mcp", "docs", "--", sys.executable, "-B", tool_hub.SCRIPT, "--mcp", "docs", root / "docs")
        tool_hub.install_plugin(root, add)
        add("grant", "docs", "agent")
        assert manage("test", "omp")["tools"] == [] and not (root / "docs").exists()
        add("grant", "docs", "external")
        add("grant", "math", "external")
        grants = (home / "tools.json").read_bytes()
        visible = [{"type": "mcp", "name": "docs__find"},
                   {"type": "mcp", "name": "docs__search"},
                   {"type": "process-plugin", "name": "math__square"}]
        # The destructive MCP tool and ungranted plugin action are not listed.
        assert manage("test", "omp") == {"scope": "not-installed", "tools": visible}
        assert manage("test", "claude-code") == {"scope": "not-installed", "tools": visible}
        if os.name != "nt":
            check_native_listing(manage, root, visible)

        # A successful list through this registration is live evidence, not
        # confirmation of client-side filtering. Handshake alone is insufficient.
        def session(name):
            config = json.loads(Path(initial[name]["path"]).read_bytes())
            server = config[groups[name]]["neverd"]
            # Registration identifies the exact command. Passing a Path to
            # Popen on Windows would rewrite the saved directory separators.
            assert server["args"] == ["gateway", "--stdio", "--data-dir", home.as_posix()]
            return tool_hub.gateway(server["command"], server["args"][-1],
                                    env={**env, **server["env"]})

        gateway = {"scope": "gateway", "tools": visible}
        listed = {"scope": "observed", "tools": visible}
        if os.name != "nt":
            # The editor stub now fails. A real live request is stronger
            # evidence, but must not be reported as an editor API result.
            with session("vscode") as request:
                request("tools/list")
                assert manage("test", "vscode") == listed
            assert manage("test", "vscode")["scope"] == "client-failed"

        for name in ("windsurf", "claude-desktop", "kiro"):
            with session(name) as request:
                assert manage("test", name) == gateway
                assert len(request("tools/list")["tools"]) == len(visible)
                assert manage("test", name) == listed
                other = "kiro" if name == "windsurf" else "windsurf"
                assert manage("test", other) == gateway
            assert manage("test", name) == gateway

        with session("kiro") as first:
            first("tools/list")
            with session("kiro") as second:
                second("tools/list")
            assert manage("test", "kiro") == listed
            # An otherwise identical manual entry has no provenance.
            path = Path(initial["kiro"]["path"])
            original = path.read_bytes()
            data = json.loads(original)
            del data["mcpServers"]["neverd"]["env"]
            path.write_text(json.dumps(data), encoding="utf-8")
            assert manage("test", "kiro") == gateway
            path.write_bytes(original)
            assert grants == (home / "tools.json").read_bytes()
            add("disable", "docs")
            assert manage("test", "kiro") == {"scope": "gateway", "tools": visible[-1:]}
        assert manage("test", "kiro")["tools"] == visible[-1:]
        add("add-mcp", "bad", "--", sys.executable, "-B", tool_hub.SCRIPT, "--mcp", "invalid", root / "bad")
        add("grant", "bad", "external")
        assert manage("test", "omp") == {"scope": "failed", "tools": []}
        for path, original in registered.items():
            assert path.read_bytes() == original, path
            assert not path.with_name(path.name + ".neverd.lock").exists()

    # An explicit selection must not edit either default file.
    default = Path(initial["opencode"]["path"])
    alternate = default.with_suffix(".jsonc")
    alternate.write_bytes(b"// user settings\n{}")
    chosen = root / "custom" / "opencode.json"
    with workspace(cli, home, dict(env, OPENCODE_CONFIG=chosen.as_posix())) as manage:
        assert manage("connect", "opencode")["registration"] == "added"
        assert manage("disconnect", "opencode")["registration"] == "removed"
        assert chosen.read_bytes() == b"{}\n"
        assert default.read_bytes() == registered[default]
        assert alternate.read_bytes() == b"// user settings\n{}"


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="harness-clients-") as directory:
        check_backups(sys.argv[1], Path(directory).resolve() / "backups")
        check_history(sys.argv[1], Path(directory).resolve() / "history")
        check_retention(sys.argv[1], Path(directory).resolve() / "retention")
        check_overview(sys.argv[1], Path(directory).resolve() / "overview")
        check_batch_restore(sys.argv[1], Path(directory).resolve() / "batch-restore")
        check_batch_undo(sys.argv[1], Path(directory).resolve() / "batch-undo")
        check_interrupted_batch(sys.argv[1], Path(directory).resolve() / "interrupted")
        check_locked_keys(sys.argv[1], Path(directory).resolve() / "locked-keys")
        check_clients(sys.argv[1], Path(directory).resolve() / "agents")
        check_disconnect(sys.argv[1], Path(directory).resolve())
        check(sys.argv[1], Path(directory).resolve())
