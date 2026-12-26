"""Find, preview and reuse one exact fenced block, even when its contents repeat."""

import base64
import os
from pathlib import Path
import sys
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import command, ESC


def exercise(tui, cli, root, server):
    fence = chr(96) * 4
    block = "first = '二'\n" + chr(96) * 3 + "\nsecond = 23"
    prefix = "## Notes 📝\n\n~~~~~py\n" + block + "\n~~~~~\n\n" + fence + "text\n"
    reply = prefix + block + "\n" + fence + "\n\n## Summary\n\nDone."
    server.plan, server.requests, server.times = [
        stream(reply), stream("The selected part is saved."),
    ], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Reply fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.ask("Show my notes")
        ws.invoke("setDraft", "Explain this exact block")
    finally:
        ws.close()

    with terminal(tui, root) as view:
        view.expect("Explain this exact block", "Summary")
        command(view, "outline", "Notes")
        view.write(b"\r")
        view.expect("Reply outline", "Summary", "text")
        view.write(ESC)
        view.expect("Start of reply")
        command(view, "copy", "Full reply", "Code", "second = 23")
        view.write(b"code\r")
        selected = view.expect("OSC 52", "second = 23", "Y Confirm")
        assert "## Summary" not in selected
        if os.name == "nt":
            # ConPTY controls the host clipboard integration.
            view.write(ESC)
            view.expect("Explain this exact block")
        else:
            # A private PTY has no clipboard. Capture the protocol without
            # forwarding it to the user's emulator and check the exact bytes.
            read = view.transport.read
            output = bytearray()

            def capture(timeout):
                data = read(timeout)
                output.extend(data)
                return data

            with patch.object(view.transport, "read", capture):
                view.write(b"y")
                view.expect("Explain this exact block", "OSC 52")
            assert b"\x1b]52;c;" + base64.b64encode(block.encode()) + b"\x07" in output
            assert output.count(b"\x1b]52;") == 1
        command(view, "messages Notes", "Message actions", "Notes")
        view.write(b"\r")
        view.expect("Code 2", "second = 23")
        view.write(b"code 2\r")
        view.expect("Copy code block", "Attach as reference", "Add to draft")
        view.write(b"attach as reference\r")
        view.expect("first = '二'", "second = 23", "Y Confirm")
        view.write(b"y")
        view.expect("1 attached", "Explain this exact block")
        view.quit()
    try:
        ws.open()
        context = ws.state["draftContext"]
        assert len(context) == 1 and context[0]["text"] == block, context
        passage = context[0]["passage"]
        assert passage["start"] == len(prefix.encode("utf-16-le")) // 2, passage
        assert passage["messageId"] == ws.rows[-1]["id"]
        assert ws.state["draft"] == "Explain this exact block"
    finally:
        ws.close()
    assert len(server.requests) == 1
    with terminal(tui, root) as view:
        view.expect("1 attached", "Explain this exact block")
        command(view, "context", "Code 2")
        view.write(b"code 2\r")
        view.expect("Go to source", "Remove reference")
        view.write(b"go to source\r")
        view.expect("second = 23", "Esc Latest")
        view.write(ESC)
        view.expect("Explain this exact block", "1 attached")
        view.write(F5)
        view.expect("The selected part is saved.", "READY")
        command(view, "messages Explain this", "Explain this exact block")
        view.write(b"\r")
        view.expect("Code 2")
        view.write(b"code 2\r")
        sent = view.expect("Go to source", "Attach as reference")
        assert "Remove reference" not in sent
        view.write(b"attach as reference\r")
        view.expect("second = 23", "Y Confirm")
        view.write(b"y")
        view.expect("1 attached")
        view.quit()
    try:
        ws.open()
        assert ws.state["draftContext"][0]["passage"] == passage
        # A GUI quote can point into rendered text instead of Markdown.
        # Its excerpt appears twice but not at this anchor.
        ws.invoke("attachPassage", block, "Old excerpt", False, passage["messageId"], 0)
    finally:
        ws.close()
    with terminal(tui, root) as view:
        view.expect("2 attached")
        command(view, "context", "Old excerpt")
        view.write(b"old excerpt\rgo to source\r")
        view.expect("The original passage has changed or is unavailable.", "second = 23")
        command(view, "messages Notes", "Message actions", "Notes")
        view.write(b"\rquote\r")
        view.expect("Conversation selection", "Summary")
        view.write(b"\x15second = 23" + F5)
        view.expect("Line 6", "Line 12")
        view.write(b"\x1b[B\r")
        view.expect("Y Confirm", "second = 23")
        view.write(b"y")
        view.expect("3 attached")
        view.quit()
    try:
        ws.open()
        manual = ws.state["draftContext"][-1]
        assert manual["text"] == "second = 23"
        second = reply.rindex("second = 23")
        assert manual["passage"]["start"] == len(reply[:second].encode("utf-16-le")) // 2
    finally:
        ws.close()
    assert len(server.requests) == 2


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
