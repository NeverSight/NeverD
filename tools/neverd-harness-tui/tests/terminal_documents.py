"""Exercise local editing, explicit file context and conflict recovery in a real PTY."""

import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_mouse import click
from terminal_session import F5, F10, Workspace, run_fixture, terminal
from terminal_workspace import command, CTRL_K, CTRL_P, CTRL_S, ESC

CTRL_F, CTRL_G, CTRL_O, CTRL_R, CTRL_T, CTRL_Z, CTRL_Y = (
    b"\x06", b"\x07", b"\x0f", b"\x12", b"\x14", b"\x1a", b"\x19",
)


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="File fixture")
        ws.invoke("setDraft", "Unsent question")
    finally:
        ws.close()
    note = ws.book / "notes.txt"
    original = b"\xef\xbb\xbf" + "first\r\n第二行\r\nlast".encode()
    note.write_bytes(original)
    folder = ws.book / "chapter"
    folder.mkdir()
    lines = [f"Line {n:03d} 😀界\tend" for n in range(1, 81)]
    (folder / "leaf.txt").write_bytes("\r\n".join(lines).encode())
    if os.name != "nt":
        (ws.book / "colon.txt").write_bytes(b"ordinary\nother\n")
        (ws.book / "colon.txt:2").write_bytes(b"literal\nspecific\n")
    external = root / "external.txt"
    external.write_text("external only", encoding="utf-8")
    (ws.book / "escape.txt").write_bytes(b"one\x1b]8;;no\n")
    if os.name != "nt":
        (ws.book / "linked.txt").symlink_to(external)

    with terminal(tui, root, mouse=True) as view:
        view.expect("Unsent question")
        # Only expanded folders are searchable. Preserve the filter when
        # opening a folder and returning from a preview or the file menu.
        closed = command(view, "files chapter", "Project files", "chapter")
        assert "leaf.txt" not in closed and "F6 Details" not in closed
        view.write(b"\r")
        view.expect("leaf.txt", "chapter", "Filter")
        view.write(b" leaf:62-63")
        view.expect("leaf.txt:62-63", "F6 Details")
        click(view, "leaf.txt:62-63")
        preview = view.expect("chapter/leaf.txt:62-63", "Line 062", "Line 063")
        assert "Line 001" not in preview
        view.write(CTRL_G + b"45:2\r")
        view.expect("chapter/leaf.txt:45:2", "Line 045", "A Attach", "Ctrl-O")
        view.write(ESC)
        view.expect("Project files", "chapter leaf:62-63", "leaf.txt:62-63", "F6 Details")
        view.write(b"\x1b[17~")
        view.expect("chapter/leaf.txt:62-63", "Edit file", "Copy relative path")
        view.write(ESC)
        view.expect("chapter leaf:62-63")
        view.write(b"\r")
        view.expect("chapter/leaf.txt:62-63", "A Attach", "Line 062")
        view.write(b"A")
        view.expect("Unsent question")
        command(view, "context", "leaf.txt:62-63")
        view.write(ESC)
        view.expect("Unsent question")
        if os.name != "nt":
            command(view, "files colon.txt:2", "Project files", "colon.txt:2")
            view.write(b"\r")
            preview = view.expect("literal", "specific")
            assert "ordinary" not in preview
            view.write(ESC)
            view.expect("Project files")
            view.write(ESC)
            view.expect("Unsent question")
            command(view, "open colon.txt:2:2", "Ln 2, Col 1", "specific")
            view.write(ESC)
            view.expect("Unsent question")
        command(view, "files notes", "Project files", "notes.txt")
        view.write(b"\r")
        view.expect("first", "第二行", "last")
        view.write(b"\r")
        view.expect("Copy original text", "Copy file location")
        view.write(b"copy original text\r")
        view.expect("first", "第二行", "last", "OSC 52", "Y Confirm")
        view.check_copy("first\n第二行\nlast", "第二行", "A Attach")
        view.write(b"\r")
        view.expect("Attach as reference", "Edit file")
        view.write(b"\r")
        view.expect("Unsent question", "F4 Evidence")
        command(view, "context", "notes.txt")
        view.write(ESC)
        view.expect("Unsent question")
        command(view, "open notes.txt:2:2", "Ln 2, Col 2", "第二行")
        view.write("✨".encode())
        view.expect("第✨二行")
        view.write(CTRL_O + b"copy file location\r")
        view.expect("OSC 52", "notes.txt:2:3", "Y Confirm")
        view.check_copy("notes.txt:2:3", "第✨二行", "Ln 2, Col 3", "* notes.txt")
        view.write(b"\x1bOP")
        view.expect("Keyboard", "Code editor", "Ctrl-Z", "Undo")
        view.write(b"word wrap")
        view.expect("Alt-Z", "Word wrap")
        view.write(ESC)
        view.expect("第✨二行", "* notes.txt")
        assert note.read_bytes() == original
        # The editor picker goes straight to the selected location. Bad
        # input stays editable instead of opening a stray buffer.
        view.write(CTRL_P + b"chapter leaf:900\r")
        view.expect("No such line or column", "Project files")
        view.write(b"\x15leaf:62:11\r")
        view.expect("Ln 62, Col 11", "Line 062")
        view.write(CTRL_P + b"notes:2:3\r")
        view.expect("Ln 2, Col 3", "第✨二行", "* notes.txt")
        view.write(CTRL_Z)
        view.expect("第二行")
        view.write(CTRL_Y + CTRL_S)
        view.expect("Saved notes.txt", "第✨二行")
        assert note.read_bytes() == original.replace("第".encode(), "第✨".encode())
        view.write(CTRL_F + b"\rlast\r" + F5)
        view.expect("Ln 3, Col 1", "last")
        view.write(CTRL_R + b"\x1b[B\rfinal" + F5 + F5)
        view.expect("Replaced: 1", "final")
        view.write(CTRL_G + b"1:3\r")
        view.expect("Ln 1, Col 3")
        view.write(ESC)
        view.expect("Unsent question")
        command(view, "create journal.md", "Ln 1, Col 1", "journal.md")
        view.submit("line one\nline two", chat=False)
        view.expect("Saved journal.md")
        assert (ws.book / "journal.md").read_bytes() == b"line one\nline two"
        view.write(CTRL_T)
        view.expect("Code editor", "notes.txt", "journal.md")
        view.write(b"notes\r")
        view.expect("final", "Ln 1, Col 3")
        note.write_bytes(b"new on disk")
        view.write(CTRL_S)
        view.expect("The file changed on disk", "final")
        assert note.read_bytes() == b"new on disk"
        view.write(F10)
        view.expect("Unsaved file edits will be discarded")
        # Ctrl-K dismisses the quit confirmation. A Y in the search box
        # must not discard unsaved edits or close the terminal.
        view.write(CTRL_K + b"y")
        view.expect("F6 Conversation menu")
        view.write(ESC)
        view.expect("Unsent question")
        view.write(F10)
        view.expect("Unsaved file edits will be discarded")
        view.write(ESC)
        view.expect("Unsent question")
        command(view, "open notes.txt", "final")
        view.write(CTRL_O + b"reload\r")
        view.expect("Discard edits and reload?", "Y Confirm")
        view.write(b"y")
        view.expect("new on disk", "Ln 1, Col 1")
        view.write(ESC)
        view.expect("Unsent question")
        for name in ("../external.txt", ".nd-harness/private.txt", "linked.txt"):
            if name == "linked.txt" and os.name == "nt":
                continue
            command(view, "open " + name, "Choose a project text file")
            view.write(ESC)
            view.expect("Unsent question")
        command(view, "open escape.txt", "terminal control characters")
        view.write(ESC)
        view.expect("Unsent question")
        command(view, "create journal.md", "already exists")
        view.write(ESC)
        view.expect("Unsent question")
        view.quit()

    assert external.read_bytes() == b"external only"
    assert not server.requests
    assert note.read_bytes() == b"new on disk"


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
