"""Edit a saved Unicode draft and preserve mixed line endings and literal tabs."""

from pathlib import Path
import sys
import termios

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, F10, Workspace, run_fixture, stream, terminal


def paste(view, payload):
    view.write(b"\x1b[200~" + payload + b"\x1b[201~")


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("Editing complete.")], [], []
    store = Workspace(cli, server, root)
    try:
        store.create({})
        assert store.invoke("updateToolAccess", "chat-only")
        store.invoke("setDraft", "中文草稿")
    finally:
        store.close()

    expected = "中文案稿\n甲\n乙\n\n丙\n\n丁\t戊\t己"
    with terminal(tui, root) as view:
        view.expect("中文草稿")
        assert not termios.tcgetattr(view.master)[0] & (termios.ICRNL | termios.INLCR | termios.IGNCR)
        view.write(b"\x1b[?2004;1$y")
        assert "Send/Queue" not in view.expect("Enter Send")
        # The saved cursor starts at the end of the UTF-8 draft.
        view.write(b"\x1b[D\x7f" + "案".encode() + b"\x1b[F\x0e")
        paste(view, "甲\r\n乙\r\r丙\n\n丁\t戊\t己".encode() + F5 + F10 + b"\x03")
        view.expect("丁⇥戊⇥己")
        view.quit()

    try:
        store.open()
        assert store.state["draft"] == expected, repr(store.state["draft"])
        assert not server.requests, "A pasted shortcut launched a model request"
    finally:
        store.close()

    with terminal(tui, root) as view:
        view.expect("丁⇥戊⇥己")
        # Backspace at the start of 己 removes the tab immediately before it.
        view.write(b"\x1b[D\x7f")
        view.expect("丁⇥戊己")
        paste(view, b"\t")
        view.expect("丁⇥戊⇥己")
        view.write(F5)
        view.expect("Editing complete.", "READY")
        view.quit()
    try:
        store.open()
        user_text = [row["text"] for row in store.rows if row["role"] == "user"]
        assert user_text == [expected], repr(user_text)
        assert len(server.requests) == 1
    finally:
        store.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
