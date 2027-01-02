"""Open the matching question in a related chat without disturbing either draft."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, stream, terminal
from terminal_workspace import ESC, command


def exercise(tui, cli, root, server):
    server.plan = [stream(answer) for answer in (
        "First reply\n" * 28, "Matched reply\n" * 28, "Unrelated reply", "Similar reply", "Current reply"
    )]
    server.requests, server.times = [], []
    ws = Workspace(cli, server, root)

    def ask(selection, question):
        ws.invoke("attachSelection", selection, "Note", False)
        ws.ask(question)

    try:
        ws.create({}, title="Shared notes")
        project = ws.state["activeId"]
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.invoke("renameSession", project, "", "", "Original notes")
        ask("Room B", "First matching question")
        ask("Room B", "Latest matching question")
        target = ws.rows[-2]["id"]
        ask("Room C", "Different question")
        ws.invoke("setDraft", "Original draft")
        assert ws.invoke("createSession", project)
        ask("Room B annex", "Similar but different")
        ws.invoke("attachSelection", "Room B", "Unsent", False)
        assert ws.invoke("createSession", project)
        current = ws.state["activeProject"]["sessionId"]
        ws.invoke("renameSession", project, current, "", "Current notes")
        ask("Room B", "Where was this used?")
        ws.invoke("setDraft", "Keep this question")
        hits = ws.invoke("relatedChats")
        assert [(row["id"], row["question"]) for row in hits] == [("", target)]
    finally:
        ws.close()

    # Leave room for Ctrl-N when the terminal confirms bracketed paste.
    with terminal(tui, root, columns=108, rows=24) as view:
        view.expect("Current notes", "Keep this question", "Ctrl-T Conversation map")
        view.resize(94, rows=24)
        view.expect("Current notes", "Keep this question", "F4 Evidence")
        view.write(b"\x14")
        view.expect("Conversation map", "Where was this used?", "Enter", absent=("Different question", "F4 Evidence"))
        view.write(ESC)
        view.expect("Current notes", "F4 Evidence", "Keep this question")
        menu = command(view, "related Room", "Related chats", "Original notes", "Same excerpt", "Room B")
        assert "Original draft" not in menu and "Similar but different" not in menu
        view.write(ESC)
        view.expect("Current notes", "Keep this question", absent=("Related chats",))
        command(view, "related", "Related chats", "Original notes")
        view.write(b"excerpt orig\r")
        view.expect("Original notes", "Original draft", "Latest matching question", "Esc Latest",
                    absent=("First matching question", "Different question"))
        view.write(ESC)
        view.expect("Original draft", "Different question", absent=("Esc Latest", "Latest matching question"))
        view.write(b"\x14")
        view.expect("Conversation map", "Latest matching question", "Different question",
                    absent=("Where was this used?",))
        view.write(ESC)
        view.expect("Original draft", "F4 Evidence")
        command(view, "back", "Current notes", "Keep this question")
        view.write(b"\x14")
        view.expect("Conversation map", "Where was this used?", "Enter", absent=("Different question", "F4 Evidence"))
        view.write(ESC)
        view.expect("Keep this question", "F4 Evidence")
        view.quit()

    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == current
        assert ws.state["draft"] == "Keep this question"
        assert ws.invoke("archiveSession", project, "")
    finally:
        ws.close()
    with terminal(tui, root, columns=64, rows=19) as view:
        view.expect("Current notes", "Keep this question")
        menu = command(view, "related", "No other chats share these references")
        assert "Original notes" not in menu
        view.write(ESC)
        view.expect("Keep this question")
        view.quit()
    assert len(server.requests) == 5


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
