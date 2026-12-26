"""Manage a filtered conversation in place, keeping both drafts and the active chat."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, stream, terminal
from terminal_syntax import capture, highlighted
from terminal_workspace import CTRL_K, CTRL_P, ESC, command

F6, RIGHT, CTRL_U = b"\x1b[17~", b"\x1b[C", b"\x15"


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("Current reply.")], [], []
    ws = Workspace(cli, server, root)
    title = "Meeting " + "long " * 12 + "zebra"
    try:
        ws.create({}, title="Plan fixture")
        project = ws.state["activeId"]
        secondary = ws.state["activeProject"]["sessionId"]
        assert ws.invoke("updateToolAccess", "chat-only")
        assert ws.invoke("renameSession", project, secondary, "", title)
        ws.invoke("setDraft", "Spare draft")
        assert ws.invoke("createSession", project)
        primary = ws.state["activeProject"]["sessionId"]
        assert ws.invoke("renameSession", project, primary, "", "Current chat")
        ws.ask("Current question")
        ws.invoke("setDraft", "Current draft")
    finally:
        ws.close()
    with terminal(tui, root, columns=64, rows=22) as view:
        view.expect("Current chat", "Current draft")
        keys = capture(view, CTRL_P + b"/pre", "/preview", "/pre▎")
        highlighted(keys, b"pre")
        view.write(ESC)
        view.expect("Current draft")
        view.write(CTRL_K + b"zebra plan")
        view.expect("zebra plan", "…", "F6", "zebra", "book")
        view.write(b" unrelated")
        view.expect("No matches.")
        view.write(b"\x17")
        view.expect("zebra plan", "F6", "zebra")
        view.write(F6)
        view.expect("Pin conversation", "Rename conversation")
        view.write(b"pin conversation\r")
        view.expect("zebra plan", "F6")
        view.write(RIGHT + CTRL_U)
        pinned = view.expect("Meeting long", "Pinned", "zebra", "#" + secondary[:8])
        assert "Current chat  ·" not in pinned
        view.write(F6 + b"rename\r")
        view.expect("Rename conversation")
        view.write(CTRL_U + b"Workshop checklist\r")
        view.expect("Workshop checklist", "Pinned")
        view.write(RIGHT)
        view.expect("Workshop checklist", "Current chat", "Drafts")
        view.write(RIGHT)
        view.expect("Running", "No matches.")
        view.write(ESC)
        view.expect("Current draft", "Current chat")
        command(view, "export", "clipboard", "Markdown")
        view.write(b"copy\r")
        view.expect("OSC 52", "Current question", "Current reply.")
        view.write(ESC)
        view.expect("Current draft")
        view.quit()
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == primary
        assert ws.state["draft"] == "Current draft"
        assert ws.invoke("selectSession", project, secondary)
        assert ws.state["activeProject"]["sessionPinned"]
        assert ws.state["activeProject"]["sessionTitle"] == "Workshop checklist"
        assert ws.state["draft"] == "Spare draft"
    finally:
        ws.close()
    assert len(server.requests) == 1


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
