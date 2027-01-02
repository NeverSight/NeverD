"""Exercise local commands, side chat ownership, branches, archive and Markdown export."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal

ESC, CTRL_P, CTRL_K, CTRL_B, CTRL_S = b"\x1b", b"\x10", b"\x0b", b"\x02", b"\x13"


def command(view, name, *expected):
    view.write(CTRL_P + b"/" + name.encode() + b"\r")
    return view.expect(*expected)


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [
        stream("First answer."), stream("Side answer."),
    ], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Workspace fixture")
        project = ws.state["activeId"]
        main = ws.state["activeProject"]["sessionId"]
        ws.invoke("renameSession", project, main, "", "Original chat")
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.ask("First question")
    finally:
        ws.close()
    with terminal(tui, root) as view:
        view.expect("Original chat", "First answer.")
        view.write(b"/ren\t")
        view.expect("/rename")
        view.write(ESC)
        view.expect("Ask a follow-up")
        view.write(b"/rename Project notes\r")
        view.expect("Project notes", "First answer.")
        view.write(b"\x1b[A")
        view.expect("Search prompts in this chat", "First question")
        view.write(b"\r")
        view.expect("First question", "F4 Evidence")
        view.write(CTRL_S)
        view.expect("Restore draft")
        view.write("草稿🗂Z".encode() + b"\x1b[D" + CTRL_S)
        view.expect("First question", "Restore draft")
        view.write(CTRL_S + b"!")
        view.expect("草稿🗂!Z")
        command(view, "pin", "F4 Evidence")
        view.write(CTRL_K)
        # Wait for the actual conversation row. Pinned and Drafts also
        # appear in the filter strip while the list is still being drawn.
        view.expect(re.compile(r"Project notes[^\n]*Pinned[^\n]*Draft"), "F6 Conversation menu")
        view.write(ESC)
        view.expect("F4 Evidence", "草稿🗂!Z")
        view.write(CTRL_B)
        view.expect("Side chat history", "New side chat")
        view.write(b"\r")
        view.expect("Side chat", "Esc Main conversation")
        command(view, "rename Deliberations", "Deliberations", "Esc Main conversation")
        command(view, "inherited", "First question", "First answer.")
        view.write(ESC)
        view.expect("Esc Main conversation")
        view.submit("Secondary question")
        view.expect("Side answer.", "READY")
        view.write(b"independent draft")
        command(view, "export aside", "aside.md")
        view.write(ESC)
        view.expect("草稿🗂!Z", "Project notes")
        view.write(CTRL_B + b"Deliberations\r")
        view.expect("independent draft", "Side answer.")
        view.resize(28, 20)
        narrow = view.expect("↳ Deliberations", "independent draft")
        assert "↳ Deliberations" in narrow.splitlines()[0]
        view.resize(125)
        wide = view.expect("Side chat  /  Deliberations", "Project notes", "independent draft")
        assert "Side chat  /  Deliberations" in wide.splitlines()[0]
        command(view, "messages Side answer", "Message actions", "Side answer.")
        view.write(b"\r")
        view.expect("Quote in the main conversation draft")
        view.write(b"quote in the main\r")
        view.expect("Y Confirm", "Side answer.")
        view.write(b"y")
        view.expect("草稿🗂!Z", "> Side answer.")
        command(view, "export notes.md", "notes.md")
        original = (ws.book / "notes.md").read_bytes()
        assert b"First answer." in original and b"Side answer." not in original
        assert "Side answer." in (ws.book / "aside.md").read_text(encoding="utf-8")
        command(view, "export notes.md", "Cannot export")
        assert (ws.book / "notes.md").read_bytes() == original
        command(view, "fork", "First answer.")
        view.write(b"\r")
        view.expect("Y Confirm", "Completed turns: 1")
        view.write(b"y")
        view.expect("Fork", "First question", "First answer.", "Ask a follow-up")
        command(view, "rename Independent", "Independent")
        command(view, "archive", "Y Confirm", "Independent")
        view.write(b"y")
        view.expect("Project notes", "Archived.")
        command(view, "archived", "Independent")
        view.write(b"\r")
        view.expect("Restore conversation")
        view.write(b"\r")
        view.expect("Independent", "F4 Evidence")
        command(view, "delete", "Y Confirm", "permanently")
        view.write(ESC)
        view.expect("Independent", "First answer.")
        command(view, "rewind", "First question")
        view.write(b"\r")
        view.expect("Y Confirm", "unsent draft")
        view.write(b"y")
        view.expect("Rewind", "First question", "READY")
        view.write(CTRL_K + b"Project notes\r")
        view.expect("Project notes", "草稿🗂!Z", "> Side answer.")
        view.quit()

    assert len(server.requests) == 2
    assert "Secondary question" in str(server.requests[1])
    assert "草稿" not in str(server.requests[1])
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == main
        assert ws.state["activeProject"]["sessionPinned"]
        assert ws.state["activeProject"]["sessionTitle"] == "Project notes"
        assert "草稿🗂!Z" in ws.state["draft"] and "> Side answer." in ws.state["draft"]
        assert ws.side["draft"] == "independent draft"
        assert len(ws.state["projects"][0]["sessions"]) == 3
        assert [row["text"] for row in ws.rows] == ["First question", "First answer."]
        ws.invoke("setDraft", "FIRST-DRAFT\n界" + "A" * 59 + "finish")
    finally:
        ws.close()

    # A long final line must not push earlier lines out of the viewport.
    # 42 columns leave 37 cells for the draft. Up moves by one visual row,
    # preserving the display column across the two-cell character.
    with terminal(tui, root, columns=42, rows=23) as view:
        view.expect("FIRST-DRAFT", "界AAAA", "finish")
        view.write(b"\x1b[AX\x1b[B!")
        view.expect("FIRST-DRAFT", "AXAAA", "finish!")
        view.resize(112)
        view.expect("FIRST-DRAFT", "AXAAA", "finish!")
        view.quit()

    try:
        ws.open()
        assert ws.state["draft"] == "FIRST-DRAFT\n界" + "A" * 28 + "X" + "A" * 31 + "finish!"
        assert len(server.requests) == 2
    finally:
        ws.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
