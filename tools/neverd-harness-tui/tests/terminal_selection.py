"""Select exact passages without sending, losing drafts or silently moving to a duplicate."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_mouse import click, mouse, point
from terminal_session import Workspace, run_fixture, stream, terminal
from terminal_workspace import command, CTRL_B, ESC


CTRL_F, CTRL_Y = b"\x06", b"\x19"
F1, F6 = b"\x1bOP", b"\x1b[17~"
LEFT, RIGHT = b"\x1b[D", b"\x1b[C"


def exercise(tui, cli, root, server):
    prefix = "## Marker reply\n\nFOLIO界 first\n\n📝 next\t"
    quote = "FOLIO界"
    reply = prefix + quote + " second\n\nA separate line."
    draft = "Continue my main question"
    server.plan, server.requests, server.times = [stream(reply)], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Passage fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.ask("Find the right excerpt")
        ws.invoke("setDraft", draft)
    finally:
        ws.close()
    path = ws.book / "section.txt"
    excerpt = "起点\tinside\nsecond 终点"
    path.write_bytes(("Before " + excerpt + " after").replace("\n", "\r\n").encode())

    with terminal(tui, root, columns=98, rows=24, mouse=True) as view:
        view.expect(draft, "Marker reply")
        command(view, "messages Marker", "Message actions", "Marker reply")
        view.write(b"\rdetails\r")
        view.expect("F6 Select text", "FOLIO", "Ctrl-F Find")
        # Find the second occurrence, then include the adjacent wide glyph.
        view.write(CTRL_F + b"folio\r")
        view.expect("2/2", "F6 Select text")
        view.write(F6 + RIGHT)
        view.expect("Extend selection", "Enter Quote", "Ctrl-B Ask in side chat")
        view.write(F1)
        view.expect("Keyboard", "Set start", "Ask in side chat")
        view.write(ESC)
        view.expect("Enter Quote")
        # The native copy path also requires confirmation. Escape must
        # restore the selection, not lose it or land in the composer.
        view.write(CTRL_Y)
        copied = view.expect(quote, "OSC 52", "Y Confirm")
        assert " second" not in copied
        view.write(ESC)
        view.expect("Enter Quote", "FOLIO")
        view.resize(38, 18)
        view.expect("Enter Quote", "Extend selection")
        view.write(b"\r")
        chosen = view.expect(quote, "Y Confirm")
        assert " first" not in chosen and " second" not in chosen
        view.write(b"y")
        view.expect("1 attached")
        view.quit()

    try:
        ws.open()
        context = ws.state["draftContext"]
        assert ws.state["draft"] == draft
        assert len(context) == 1 and context[0]["text"] == quote, context
        passage = context[0]["passage"]
        assert passage["messageId"] == ws.rows[-1]["id"], passage
        assert passage["start"] == len(prefix.encode("utf-16-le")) // 2, passage
    finally:
        ws.close()

    with terminal(tui, root, columns=105, rows=28, mouse=True) as view:
        view.expect(draft, "1 attached")
        command(view, "files section", "section.txt")
        view.write(b"\r")
        view.expect("F6 Select text", "Before", "second 终点")
        # Reverse drag from the second cell of a wide glyph across a real
        # newline and a tab. No whitespace from the terminal gutter belongs
        # in the attachment.
        x, y = point(view, "点 after")
        start = (x + 1, y)
        end = point(view, "起点")
        view.write(mouse(start) + mouse(end, 32) + mouse(end, release=True))
        view.expect("Enter Quote", "Ctrl-B Ask in side chat")
        click(view, "Enter Quote")
        review = view.expect("起点", "inside", "second 终点", "Y Confirm")
        assert "Before" not in review and " after" not in review
        view.write(b"y")
        view.expect(draft, "2 attached")
        view.quit()
    try:
        ws.open()
        context = ws.state["draftContext"]
        assert context[-1]["text"] == excerpt and "passage" not in context[-1], context
        assert context[-1]["kind"] == "selection"
        assert ws.state["draft"] == draft
    finally:
        ws.close()

    with terminal(tui, root, columns=112, rows=29, mouse=True) as view:
        view.expect("2 attached", draft)
        command(view, "files section", "section.txt")
        view.write(b"\r")
        view.expect("F6 Select text", "Before")
        view.write(CTRL_F + b"inside")
        view.expect("1/1", "F6 Select text")
        click(view, "F6 Select text")
        view.expect("Ctrl-B Ask in side chat", "Enter Quote")
        view.write(LEFT + RIGHT + CTRL_B)
        preview = view.expect("inside", "Ask in side chat", "Y Confirm")
        assert "Before" not in preview and "second" not in preview
        view.write(ESC)
        view.expect("Enter Quote", "second")
        view.write(CTRL_B)
        view.expect("Y Confirm")
        view.write(b"y")
        view.expect("Explain this passage", "inside", "Esc Main conversation")
        view.write(ESC)
        view.expect(draft, "2 attached")
        view.quit()
    assert len(server.requests) == 1, server.requests


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
