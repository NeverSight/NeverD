"""Keep unacknowledged input available without repeating a model request."""

import os
from pathlib import Path
import signal
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F10, Workspace, run_fixture, stream, terminal


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("Saved answer.")], [], []
    store = Workspace(cli, server, root)
    try:
        store.create({})
        assert store.invoke("createSession", store.state["activeId"])
        store.invoke("updateToolAccess", "chat-only")
        assert store.ask("Save this turn.")["text"] == "Saved answer."
        session_id = store.state["activeProject"]["sessionId"]
    finally:
        store.close()
    draft = "Interrupted input from the terminal."
    with terminal(tui, root) as view:
        view.expect("Saved answer.")
        pids = subprocess.check_output(["pgrep", "-P", str(view.process.pid)]).split()
        assert len(pids) == 1, "Expected the workspace transport to be the only child"
        backend = int(pids[0])
        os.kill(backend, signal.SIGSTOP)
        try:
            view.submit(draft)
            view.expect("SENDING")
            # F2 must work in the interval between a queue update and its
            # receipt. Browsing is safe, switching chats is not yet safe.
            view.write(b"\x1bOQ")
            view.expect("Workspace", "New conversation", "Waiting for the submitted input")
            view.write(b"new conversation\r")
            view.expect("Filter  new conversation", "SENDING")
            view.write(b"\x1b")
            view.expect(draft, "SENDING")
        finally:
            os.kill(backend, signal.SIGKILL)
        view.expect("Ctrl-R Reconnect")
        view.write(b"\x06saved answer")
        view.expect("1 match", "Saved answer")
        view.write(b"\r")
        view.expect("DISCONNECTED", "Saved answer", "Ctrl-R Reconnect")
        view.write(F10)
        view.expect("Interrupted input will be discarded.", "Ctrl-R Reconnect")
        view.write(b"\x12")
        view.expect("Reconnected.", "Saved answer.")
        view.write(b"\x10restore interrupted input\r")
        view.expect(draft, "READY")
        view.quit()
    try:
        store.open()
        assert store.state["activeProject"]["sessionId"] == session_id
        assert store.state["draft"] == draft
        assert store.rows[-1]["text"] == "Saved answer."
        assert len(server.requests) == 1
    finally:
        store.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
