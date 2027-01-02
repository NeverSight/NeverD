"""Exercise the subscription code page on a private PTY with no provider calls."""

import json
import os
from pathlib import Path
import shlex
import shutil
import sys
import time
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import run_fixture, terminal
from terminal_workspace import ESC

F6, F9 = b"\x1b[17~", b"\x1b[20~"
URL, CODE = "https://signin.invalid/verify", "TEST-1234"


def serve(root):
    """The adjacent CLI fixture cannot contact providers or open a browser."""
    def emit(kind, **data):
        print(json.dumps(dict(type=kind, **data)), flush=True)

    attempts = 0
    for line in sys.stdin:
        call = json.loads(line)
        if call["command"] == "initialize":
            project = dict(id="project", title="Sign-in fixture", directory=str(root / "book"),
                           sessionTitle="Offline notes", sessionId="")
            profile = dict(protocol="chat-completions", url="http://127.0.0.1",
                           model="fixture", hasKey=True)
            emit("workspace_state", values=dict(activeId=project["id"], activeProject=project,
                 projects=[project], modelSettings=profile, subscriptionLogin=dict(status="idle")))
            emit("ready", protocol=1)
        elif call["command"] == "invoke":
            method = call["method"]
            if method in ("beginSubscriptionLogin", "cancelSubscriptionLogin"):
                with (root / "actions").open("a") as log:
                    print(method, file=log)
                if method == "cancelSubscriptionLogin":
                    login = dict(status="idle")
                else:
                    attempts += 1
                    assert call["arguments"] == ["opencode-go"]
                    login = dict(provider="opencode-go", status="waiting", code=CODE, url=URL)
                    if attempts == 1:
                        login = dict(provider="opencode-go", status="failed", message="Fixture expired")
                emit("workspace_state", changed=["subscriptionLoginChanged"],
                     values=dict(subscriptionLogin=login))
            emit("response", id=call["id"], result=True)
            if method == "beginSubscriptionLogin" and attempts == 3:
                # Simulate approval arriving while the copy confirmation
                # is still on screen. No real login or browser is involved.
                deadline = time.monotonic() + 35
                while not (root / "approve").exists():
                    assert time.monotonic() < deadline
                    time.sleep(0.05)
                settings = dict(profile, subscription="opencode-go",
                                subscriptionDraft=True, model="fixture-approved")
                login = dict(provider="opencode-go", status="approved", settings=settings)
                emit("workspace_state", changed=["subscriptionLoginChanged"],
                     values=dict(subscriptionLogin=login))
        elif call["command"] == "shutdown":
            break


def exercise(tui, cli, root, server):
    # Put only the local fixture next to a copy of the terminal. Use an
    # absolute Python path so the test does not need any programs on PATH.
    folder = root / "fixture" / "bin"
    folder.mkdir(parents=True)
    (root / "book").mkdir()
    for name in ("lib", "Frameworks"):
        source = tui.parent.parent / name
        if source.is_dir():
            (folder.parent / name).symlink_to(source, target_is_directory=True)
    program = folder / tui.name
    shutil.copy2(tui, program)
    backend = folder / "neverd-harness"
    command = shlex.join([sys.executable, "-IB", str(Path(__file__).resolve()), "--serve", str(root)])
    backend.write_text(f'#!/bin/sh\nexec {command}\n', encoding="utf-8")
    backend.chmod(0o700)
    with patch.dict(os.environ, PATH=str(folder)), terminal(program, root) as view:
        view.expect("Offline notes")
        # The fixture only reports that a key exists. Focusing the empty
        # input must leave the whole retention hint alongside the caret.
        view.write(F9)
        view.expect("Leave blank to keep the saved key")
        view.resize(28, 8)
        view.expect("chat-completions", "API key", "Blank keeps key")
        view.write(b"\t\t\t")
        view.expect("▎Blank keeps key")
        view.resize(125)
        view.expect("▎Leave blank to keep the saved key")

        view.write(F6 + b"remove saved key\r")
        view.expect("Remove saved key", "Y Confirm", "http://127.0.0.1")
        view.write(b"y")
        view.expect("F5 removes key", absent=("Leave blank to keep",))
        view.resize(28, 8)
        view.expect("Protocol", "chat-completions", "API key", "F5 removes key")
        view.write(b"\t")
        view.expect("▎F5 removes key")
        view.write(b"mask")
        view.expect("••••", absent=("mask", "F5 removes key"))
        view.write(b"\x15")
        view.expect("▎Blank keeps key", absent=("F5 removes key",))
        view.resize(125)
        view.expect("▎Leave blank to keep the saved key")
        view.write(F6)
        view.expect("Sign in with OpenCode Go")
        view.write(b"sign in with opencode go\r")
        view.expect("Fixture expired", "Enter Try again")
        view.write(b"\r")
        view.expect("Enter Open browser", URL, CODE, "Use balance", "Ctrl-Y Copy code")
        if sys.platform.startswith("linux"):
            # No xdg-open on this test's PATH. The original code and
            # cancellation must remain available after a failed launch.
            view.write(b"\r")
            view.expect("Could not open the link.", CODE)
        view.write(b"\x19")
        view.expect("OSC 52", CODE, "Y Confirm")
        view.write(ESC)
        view.expect("Enter Open browser", CODE)
        view.write(b"\x19")
        view.expect("Y Confirm", CODE)
        view.check_copy(CODE, "Enter Open browser", CODE)
        view.write(ESC)
        screen = view.expect("F3 Browse models", "fixture")
        assert CODE not in screen and URL not in screen

        view.write(F6 + b"sign in with opencode go\r")
        view.expect("Enter Open browser", URL, CODE)
        view.write(b"\x19")
        view.expect("Y Confirm", CODE)
        (root / "approve").touch()
        screen = view.expect("Save to use OpenCode Go.", "fixture-approved")
        assert all(stale not in screen for stale in (CODE, URL, "Y Confirm", "OSC 52"))
        view.write(ESC)
        view.expect("Offline notes", "F5 Send", "F4 Evidence")
        view.quit()
    assert (root / "actions").read_text().splitlines() == [
        "beginSubscriptionLogin", "beginSubscriptionLogin", "cancelSubscriptionLogin",
        "beginSubscriptionLogin", "cancelSubscriptionLogin",
    ]


if __name__ == "__main__":
    if sys.argv[1:2] == ["--serve"]:
        serve(Path(sys.argv[2]))
    else:
        run_fixture(exercise, __doc__)
