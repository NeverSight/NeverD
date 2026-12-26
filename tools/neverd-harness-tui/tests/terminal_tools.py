"""Check gateway registration, discovery and restore in an empty temporary profile."""

import os
from pathlib import Path
import shutil
from unittest.mock import patch
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, terminal
from terminal_workspace import command, ESC


def isolated_registration(tui, cli, root, clients):
    # Both the profile path and the executable search path must stay local.
    # The gateway can list sources, but no user client is started.
    grok = next(item for item in clients if item["id"] == "grok")
    path = Path(grok["path"])
    if path.resolve() != root.resolve() / ".grok" / "config.toml" or path.exists():
        raise AssertionError("Registration escaped its empty temporary profile")
    search = [str(cli.resolve().parent)]
    if os.name == "nt":
        # A build tree can load Qt from PATH before the PTY is opened.
        search.extend(folder for folder in os.get_exec_path()
                      if (Path(folder) / "Qt6Core.dll").is_file())
    with patch.dict(os.environ, PATH=os.pathsep.join(search)):
        if shutil.which("grok"):
            raise AssertionError("An unexpected client was found in the runtime directory")
        with terminal(tui, root) as view:
            view.expect("Still unsent")
            command(view, "tools", "Connect external clients")
            view.write(b"connect external\rgrok\r")
            view.expect("Connect Grok Build")
            view.write(b"\r")
            view.expect("config.toml", "Y Confirm")
            view.write(b"y")
            result = view.expect("Grok Build: gateway registered", "Restart the client")
            assert "revision" not in result and path.is_file()
            view.write(ESC)
            view.expect("Connect external clients", "Registered")
            view.write(b"grok\r")
            view.expect("Test connection", "Backup history")
            view.write(b"test connection\r")
            view.expect("Discovery only", "Y Confirm")
            view.write(b"y")
            result = view.expect("Client not found on PATH", "No tools listed")
            assert '"scope"' not in result
            view.write(ESC)
            view.expect("Connect external clients", "Registered")
            view.write(b"grok\rbackup history\r")
            view.expect("Before connecting")
            view.write(b"\rpreview restore\r")
            result = view.expect("Remove the unchanged file created by Tool Center", "Y Confirm")
            assert "revision" not in result and "environment" not in result
            view.write(b"y")
            view.expect("selected gateway setting restored", "Restart the client")
            assert not path.exists()
            view.write(ESC)
            view.expect("Connect external clients", "Not registered")
            view.write(ESC)
            view.expect("Tool Center")
            view.write(ESC)
            view.expect("Still unsent")
            view.quit()


def cancel_source_changes(tui, cli, root, ws):
    # This provider is never granted to either consumer or launched.
    name = "fixture_docs_for_project"
    try:
        ws.open()
        assert "error" not in ws.invoke("manageTools", ["add-mcp", name, "--", sys.executable])
        saved = ws.invoke("manageTools", ["list"])["providers"]
        assert len(saved) == 1 and not saved[0]["agent"] and not saved[0]["external"]
    finally:
        ws.close()
    with terminal(tui, root, columns=48, rows=16) as view:
        view.expect("Still unsent")
        command(view, "tools", "Tool Center", name)
        view.write(name.encode() + b"\r")
        view.expect("Enabled", "NeverD Harness", "External clients", "Remove")
        view.write(b"\x1b[B\x1b[B\r")
        view.expect(name, "External clients", "[✓]", "Y Confirm")
        view.write(ESC)
        view.expect("[ ] External clients", "Remove")
        # Cancelling returns to the same source and the same action.
        view.write(b"\r")
        view.expect("External clients", "[✓]", "Y Confirm")
        view.write(ESC)
        view.expect("[ ] External clients", "Remove")
        view.write(b"remove\r")
        view.expect("Remove " + name, "will be kept.", "Y Confirm")
        view.resize(96, 20)
        view.expect("Remove " + name + " from the list? Its files will be kept.")
        view.resize(48, 16)
        view.expect("Remove " + name, "will be kept.", "Y Confirm")
        view.write(ESC)
        view.expect("Remove", name)
        view.write(b"\r")
        view.expect("will be kept.", "Y Confirm")
        view.write(ESC)
        view.expect("Remove", name)
        view.quit()
    try:
        ws.open()
        assert ws.invoke("manageTools", ["list"])["providers"] == saved
        assert ws.state["toolAccess"] == "chat-only" and ws.state["draft"] == "Still unsent"
    finally:
        ws.close()


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    os.environ.update(HOME=str(root), USERPROFILE=str(root), APPDATA=str(root / "appdata"),
                      LOCALAPPDATA=str(root / "localappdata"))
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Tools fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.invoke("setDraft", "Still unsent")
        listing = ws.invoke("manageTools", ["list"])
        clients = ws.invoke("manageTools", ["clients"])["clients"]
        assert clients
        assert not listing["providers"]
    finally:
        ws.close()
    with terminal(tui, root) as view:
        view.expect("Still unsent")
        command(view, "tools", "Tool Center", "MCP configuration", "Backup overview")
        view.write(b"add mcp server\r")
        view.expect("Source ID", "Server executable", "One argument per line")
        view.write(b"\rfixture_docs\r")
        view.expect("fixture_docs")
        view.write(b"\x1b[B\r" + os.fsencode(sys.executable) + b"\r" + F5)
        view.expect("Adding a source does not grant access.", "fixture_docs", "Y Confirm")
        view.write(ESC)
        view.expect("Source ID", "fixture_docs")
        command(view, "tools", "Tool Center")
        view.write(b"connect external\r")
        view.expect("Connect external clients", clients[0]["title"])
        view.write(ESC)
        view.expect("MCP configuration")
        view.write(b"mcp configuration\r")
        view.expect("Copy configuration")
        view.write(ESC)
        view.expect("Tool Center")
        command(view, "backups", "Backup overview", "Set limit")
        view.write(ESC)
        view.expect("Tool Center")
        command(view, "updates", "Current version", "Update channel", "Check for Updates")
        view.write(ESC)
        view.expect("Workspace settings")
        view.write(ESC)
        view.expect("Still unsent")
        view.quit()
    isolated_registration(tui, cli, root, clients)
    assert not server.requests
    try:
        ws.open()
        assert ws.state["toolAccess"] == "chat-only"
        assert ws.state["draft"] == "Still unsent"
        assert ws.invoke("manageTools", ["list"]) == listing
        assert [(c["id"], c["registration"]) for c in ws.invoke("manageTools", ["clients"])["clients"]] == [
            (c["id"], c["registration"]) for c in clients
        ]
    finally:
        ws.close()

    cancel_source_changes(tui, cli, root, ws)
    assert not server.requests


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
