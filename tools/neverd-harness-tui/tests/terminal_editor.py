"""Wrap and edit long Unicode lines and restrict replacements to a line range."""

from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, terminal
from terminal_workspace import command, CTRL_P, CTRL_S, ESC
from terminal_documents import CTRL_F, CTRL_G, CTRL_O, CTRL_R, CTRL_Z

CTRL_W, END, PAGE_UP = b"\x17", b"\x1b[F", b"\x1b[5~"


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Viewport")
        ws.invoke("setDraft", "Do not send")
    finally:
        ws.close()
    note = ws.book / "view.txt"
    wide = "wide\t" + "表" * 40 + " end-of-wide"
    before = "foo one\nfoo 中\nfoo three\nfoo four\n" + wide
    note.write_bytes(before.encode())
    large = ws.book / "large.txt"
    large.write_bytes(b"".join(f"row-{n:05d} 0123456789 0123456789\n".encode()
                               for n in range(60000)))

    with terminal(tui, root, columns=68, rows=20) as view:
        view.expect("Do not send")
        command(view, "open view.txt", "Ln 1, Col 1", "foo one", "foo 中")
        view.write(CTRL_O + b"word wrap\r")
        view.expect("Ln 1, Col 1", "wide", "end-of-wide")
        view.write(CTRL_G + b"5:7\r")
        view.expect("Ln 5, Col 7", "end-of-wide")
        view.write("字".encode())
        view.expect("Ln 5, Col 8", "表字表")
        view.write(CTRL_Z + CTRL_O + b"word wrap\r" + END)
        view.expect(f"Ln 5, Col {len(wide) + 1}", "end-of-wide")
        view.write(CTRL_G + b"1\r" + CTRL_R)
        view.expect("Replace all", "Find in selection")
        view.write(b"\rfoo\r\x1b[B\rbar" + F5)
        view.expect("bar", "Replace all")
        view.write(b"replace all\rfind in selection\r2-3\r" + F5)
        view.expect("Replaced: 2", "foo one", "bar 中", "bar three", "foo four")
        view.write(CTRL_S)
        view.expect("Saved view.txt")
        assert note.read_bytes() == before.replace("foo 中\nfoo three", "bar 中\nbar three").encode()
        view.write(CTRL_F + b"find in selection\r\x154-2\r" + F5)
        view.expect("No such line or column")
        view.write(ESC)
        view.expect("bar 中")
        view.write(CTRL_P)
        view.expect("Project files", "view.txt")
        view.write(ESC)
        # Replace positions the cursor immediately after the first "bar".
        view.expect("Ln 2, Col 4")
        view.write(CTRL_W)
        view.expect("Code editor", "Reopen closed file")
        view.write(ESC)
        view.expect("Do not send")

        start = time.monotonic()
        command(view, "open large.txt:55001", "Ln 55001, Col 1", "row-55000")
        view.write(b"insert-")
        view.expect("insert-row-55000", "Ln 55001, Col 8")
        view.write(PAGE_UP)
        view.expect("row-54986")
        view.write(CTRL_G + b"1\r")
        view.expect("Ln 1, Col 1", "row-00000")
        print(f"Open, edit and navigate {large.stat().st_size} bytes in {time.monotonic() - start:.2f}s")
        view.write(CTRL_W)
        view.expect("Save changes before closing?")
        view.write(b"discard\r")
        view.expect("Reopen closed file")
        view.write(ESC)
        view.expect("Do not send")
        view.quit()
    assert b"insert-" not in large.read_bytes()
    assert not server.requests


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
