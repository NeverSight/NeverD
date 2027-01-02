"""Find, preview and reuse one exact fenced block, even when its contents repeat."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import command, ESC


def exercise(tui, cli, root, server):
    fence = chr(96) * 4
    block = "first = '二'\n" + chr(96) * 3 + "\nsecond = 23"
    prefix = "## Notes 📝 𐐀\n\n~~~~~py\n" + block + "\n~~~~~\n\n" + fence + "text\n"
    reply = prefix + block + "\n" + fence + "\n\n## Summary\n\nDone."
    # Only completed evidence citations in reading text may be shortened.
    source = "nd-evidence://7d0e5cb0-a2fa-4865-b037-dfb9a918f59b"
    literal = f"[7]({source})"
    reply += f"\nCitation [1]({source}).\n{chr(96)}{literal}{chr(96)}"
    reply += f"\n[8]({source}/more)\n[9](https://example.org/)"
    reply += f"\n\u0301Accent [2]({source}) associé."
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
        screen = view.expect("Explain this exact block", "Summary", "Citation [1].")
        assert literal in screen and f"[8]({source}/more)" in screen, screen
        assert "[9](https://example.org/)" in screen, screen
        assert "Accent [2] associé." in screen, screen
        # The chat already contains the title in its shortcut bar and both
        # citations. Wait for the numbered map row and the picker footer.
        menu = command(view, "map", "Conversation map", "#1  Show my notes", "Summary", "[1]", "[2]", "Enter Select")
        assert "[7]" not in menu and "[8]" not in menu and "[9]" not in menu, menu
        # Deseret capitals and small letters each occupy two UTF-16 units.
        # A second word can match the same heading or a citation's saved ID.
        view.write("𐐨 nOtEs".encode())
        view.expect("Notes 📝 𐐀", "Filter  𐐨 nOtEs", absent=("#1  Show my notes", "Summary"))
        view.write(b"\x15A2FA citation")
        view.expect("Filter  A2FA citation", "Citation", "[1]", absent=("Summary", "[2]"))
        view.write(b"x")
        view.expect("No matches.")
        view.write(b"\x7f")
        view.expect("Citation", "[1]", absent=("No matches.",))
        view.write(b"\x15")
        view.expect("#1  Show my notes", "Summary", "[1]", "[2]")
        view.write(b"summary\r")
        view.expect("Summary", "Esc Latest", "Explain this exact block")
        # A second visit should highlight the section we just opened, not
        # the first heading of this reply. The preceding text is multibyte.
        view.write(b"\x14")
        menu = view.expect("Conversation map", "Summary")
        assert any("›" in line and "Summary" in line for line in menu.splitlines()), menu
        assert "## Summary" not in menu
        view.write(ESC)
        view.expect("Esc Latest", "Explain this exact block")
        view.write(ESC)
        view.expect("Explain this exact block", absent=("Esc Latest",))
        command(view, "copy", "Full reply")
        view.write(b"full reply\r")
        view.expect("Y Confirm", "OSC 52")
        view.check_copy(reply, "Explain this exact block")
        command(view, "outline", "Notes")
        view.write(b"\r")
        view.expect("Reply outline", "Summary", "text", "End of reply")
        view.write(ESC)
        # Both menus contain "Start of reply". Wait for the message actions
        # before sending Ctrl-P, even when a redraw arrives in fragments.
        view.expect("Start of reply", "Details", "Add to draft", absent=("End of reply",))
        command(view, "copy", "Full reply", "Code", "second = 23")
        view.write(b"code\r")
        selected = view.expect("OSC 52", "second = 23", "Y Confirm")
        assert "## Summary" not in selected
        view.check_copy(block, "Explain this exact block")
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
        view.write(b"details\r")
        view.expect("second = 23", "R JSON", absent=('"passage"',))
        view.write(b"R")
        view.expect('"passage"', '"messageId"', '"start"', "second = 23")
        view.write(ESC)
        view.expect("second = 23", "R JSON", absent=('"passage"',))
        view.write(ESC)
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
        command(view, "attachments", "Draft attachments", "Code 2", "Old excerpt", "R JSON")
        view.write(b"r")
        raw = view.expect('"passage"', "Code 2", "Old excerpt", "R Details")
        assert raw.count('"messageId"') == 2, raw
        view.write(ESC)
        view.expect("Code 2", "Old excerpt", "R JSON", absent=('"passage"',))
        view.write(ESC)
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
