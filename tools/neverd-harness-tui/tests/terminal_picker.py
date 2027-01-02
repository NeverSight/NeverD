"""Manage a filtered conversation in place, keeping both drafts and the active chat."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, stream, terminal
from terminal_syntax import capture, highlighted
from terminal_workspace import CTRL_B, CTRL_K, CTRL_P, ESC, command

F6, RIGHT, CTRL_U = b"\x1b[17~", b"\x1b[C", b"\x15"


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("Current reply.")], [], []
    ws = Workspace(cli, server, root)
    title = "Meeting " + "long " * 6 + "sprint " + "long " * 6 + "zebra"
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
        view.resize(28, 8)
        view.expect("Current draft")
        view.write(CTRL_K + b"Meeting")
        view.expect("Meeting▎", re.compile(r"›[^\n]*Meeting[^\n]*…[^\n]*zebra"))
        view.write(CTRL_U + b"sprint")
        view.expect("sprint▎", re.compile(r"›[^\n]*sprint[^\n]*…[^\n]*zebra"))
        view.write(CTRL_U + b"zebra")
        view.expect("zebra▎", re.compile(r"›[^\n]*Meeting[^\n]*…[^\n]*zebra"))
        view.write(ESC)
        view.expect("Current draft")
        view.resize(64, 22)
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
        long_title = "Review " + "变更记录 " * 6 + "4.3"
        assert ws.invoke("renameSession", project, secondary, "", long_title)
        for version in ("4.2", "4.3"):
            assert ws.invoke("createSideChat")
            name = "Branch checklist for build " + version
            assert ws.invoke("renameSession", project, secondary, ws.side_id, name)
            ws.invoke("side.setDraft", "Draft " + version)
    finally:
        ws.close()
    with terminal(tui, root, columns=28, rows=12) as view:
        small = view.expect("Review", "…", "4.3", "Spare draft")
        header = small.splitlines()[0]
        assert "Review" in header and "…" in header and "4.3" in header
        view.resize(125)
        full = view.expect(long_title, "Spare draft")
        assert "Plan fixture  /  " + long_title in full.splitlines()[0]
        view.resize(28, 8)
        view.expect("Spare draft")
        view.write(CTRL_B)
        view.expect(*(re.compile(r"Branch[^\n]*…[^\n]*" + re.escape(v)) for v in ("4.2", "4.3")))
        view.write(b"4.2")
        filtered = view.expect("4.2▎", re.compile(r"›[^\n]*Branch[^\n]*4\.2"))
        assert not any("Branch" in line and "4.3" in line for line in filtered.splitlines())
        view.write(b"\r")
        view.expect("↳ Branch", "Draft 4.2", absent=("Spare draft", "Draft 4.3"))
        view.write(ESC)
        view.expect("Spare draft")
        view.quit()
    assert len(server.requests) == 1


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
