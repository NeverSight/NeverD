"""Filter chat results, search across wraps and revisit the original draft without sending links."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import command, CTRL_P, ESC

CTRL_F, F6 = b"\x06", b"\x1b[17~"


def exercise(tui, cli, root, server):
    reply = (
        "Needle answer.\n[My notes](notes.md#L2C2)\n"
        '[Second copy](<version (2).md#L2C3> "show file")\n'
        r"[Escaped copy](version \(2\).md#L2C1)" "\n"
        "[External](https://example.invalid/a(b))"
    )
    server.plan, server.requests, server.times = [stream(reply)], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Navigation fixture")
        project = ws.state["activeId"]
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.invoke("renameSession", project, "", "", "Spare chat")
        ws.invoke("setDraft", "Second draft")
        assert ws.invoke("createSession", project)
        session = ws.state["activeProject"]["sessionId"]
        ws.invoke("renameSession", project, session, "", "Current chat")
        ws.ask("needle question")
        ws.invoke("setDraft", "First draft")
    finally:
        ws.close()
    (ws.book / "version (2).md").write_bytes("line one\n第二版\n".encode())
    note = ws.book / "notes.md"
    with note.open("w", encoding="utf-8") as file:
        file.write("Opening\n中间\n")
        for n in range(125):
            file.write("word " * 20 + f"sentinel-{n}\n")

    with terminal(tui, root, columns=98, rows=28) as view:
        view.expect("Current chat", "First draft")
        view.write(CTRL_P)
        quick = view.expect("Quick access", "/resume", "/evidence", "/context")
        assert "/delete" not in quick
        view.write(b"\x1b[C")
        chat_tab = view.expect("/next", "/previous", "/links")
        assert "/forward" not in chat_tab and "/back " not in chat_tab
        # Search crosses tabs, Tab completes a name and Ctrl-U restores the tab.
        view.write(b"proje\t")
        view.expect("/project", "Filter  project")
        view.write(b"\x15")
        view.expect("/next", "/previous")
        view.write(b"\x1b[D")
        view.expect("/resume", "/evidence")
        view.write(ESC)
        view.expect("First draft")
        view.write(CTRL_F + b"needle")
        view.expect("Needle answer", "needle question")
        view.write(F6)
        view.expect("Search options", "Match case")
        view.write(b"\rreplies\r")
        view.expect("Replies only")
        view.write(F5)
        result = view.expect("Replies only", "Needle answer")
        assert "needle question" not in result
        view.write(F6 + b"match case\r" + F5)
        view.expect("No matches.", "Replies only")
        view.write(ESC)
        view.expect("First draft")
        command(view, "project", "Copy", "Project folder")
        view.write(b"copy\r")
        view.expect("OSC 52", "book", "Y Confirm")
        view.write(ESC)
        view.expect("Project folder", "Project files")
        view.write(ESC)
        view.expect("First draft")
        command(view, "links", "My notes", "External")
        view.write(b"External\r")
        view.expect("Open in browser?", "Y Confirm", "example.invalid")
        view.write(ESC)
        view.expect("First draft")
        command(view, "links", "Second copy", "version (2).md#L2C3")
        view.write(b"second copy\r")
        view.expect("Ln 2, Col 3", "第二版")
        view.write(ESC)
        view.expect("First draft")
        command(view, "links", "Escaped copy", "version (2).md#L2C1")
        view.write(b"escaped copy\r")
        view.expect("Ln 2, Col 1", "第二版")
        view.write(ESC)
        view.expect("First draft")
        command(view, "links", "My notes")
        view.write(b"My notes\r")
        view.expect("Ln 2, Col 2", "中间")
        view.write(ESC)
        view.expect("First draft")
        command(view, "files notes", "notes.md")
        view.write(b"\r")
        view.expect("Opening")
        view.write(CTRL_F + b"sentinel-11")
        view.expect("1/11", "sentinel-11")
        view.write(b"\r")
        view.expect("2/11", "sentinel-110")
        view.write(ESC)
        view.expect("sentinel-110", "Ctrl-F Find", "F6 Select text")
        view.write(ESC)
        view.expect("Project files")
        command(view, "next", "Spare chat", "Second draft")
        command(view, "back", "Current chat", "First draft")
        command(view, "forward", "Spare chat", "Second draft")
        command(view, "previous", "First draft", "Current chat")
        view.quit()
    assert len(server.requests) == 1
    assert note.read_text(encoding="utf-8").startswith("Opening\n中间\n")
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == session
        assert ws.state["draft"] == "First draft"
    finally:
        ws.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
