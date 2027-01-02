"""GUI command aliases, context triggers and prompt history must preserve drafts."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import command, CTRL_B, CTRL_P, ESC


def desktop_commands(side):
    """Take literal slash names and aliases from the same menus as the GUI."""
    ui = Path(__file__).resolve().parents[2] / "neverd-harness-gui" / "ui"
    menus = ["ChatComposer", "ExpertTeam", "ReasoningChoice", "SideChatView"]
    if not side:
        menus.append("Conversation")
    actions = {}
    # Ignore argument completions such as key: "effort " + level.
    pattern = re.compile(r'\bkey\s*:\s*"([a-z][a-z0-9-]*)"(?:\s*,\s*aliases\s*:\s*\[([^]]*)\])?')
    for menu in menus:
        source = (ui / (menu + ".qml")).read_text(encoding="utf-8")
        names = pattern.findall(source)
        assert names, f"No command declarations found in {menu}.qml"
        for name, aliases in names:
            # /history and /prompts share the main conversation's prompt
            # search. In a side chat they refer to different lists.
            target = "history" if name == "prompts" and not side else name
            for word in [name, *re.findall(r'"([^"]+)"', aliases)]:
                assert actions.setdefault(word, target) == target, (menu, word)
    return actions


def check_menu(view, draft, *, side=False):
    view.write(CTRL_P)
    view.expect("/context", "/messages")
    for word, target in desktop_commands(side).items():
        view.write(b"\x15/" + word.encode())
        # Match the selected action, not the input echo or a partial match.
        selected = re.compile(r"(?m)^.*›.* /" + re.escape(target) + r"[ \t]*$")
        view.expect(f"/{word}▎", selected)
    view.write(ESC)
    view.expect(draft)


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("Saved answer.")], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Keyboard fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.ask("First saved question")
    finally:
        ws.close()

    with terminal(tui, root, columns=92, rows=26) as view:
        view.expect("Saved answer.")
        view.write(b"/chat\r")
        view.expect("Side chat history", "New side chat")
        view.write(ESC)
        view.expect("Saved answer.")
        view.write(b"/prompts saved\t\r")
        view.expect("Search prompts in this chat", "First saved question", "Filter  saved")
        view.write(ESC)
        view.expect("Saved answer.")
        view.write(b"/undo First\r")
        view.expect("First saved question", "Filter  First")
        view.write(ESC)
        view.expect("Saved answer.")
        view.write(b"@")
        view.expect("Add analysis context", "Project files")
        view.write(ESC)
        view.expect("Ask a follow-up")
        view.write(b"owner@example.invalid @")
        view.expect("Add analysis context")
        view.write(ESC)
        view.expect("owner@example.invalid")
        view.write(b"\x1b[200~@ /new\x1b[201~")
        draft = "owner@example.invalid @ /new"
        view.expect(draft)
        view.write(b"\x12")
        view.expect("Search prompts in this chat", "First saved question")
        view.write(ESC)
        view.expect(draft)
        command(view, "config", "Workspace settings")
        view.write(ESC)
        view.expect(draft)
        command(view, "attach", "Add analysis context")
        view.write(ESC)
        view.expect(draft)
        command(view, "shortcuts", "Keyboard", "F2")
        view.write(b"Ctrl+F")
        view.expect("Find in conversation", "Code editor", "Ctrl-F", "Evidence")
        # Keep a chord together even with spaces around +. A full key is
        # more specific than a prefix, including in a scoped search.
        view.write(b"\x15code editor Ctrl + S")
        saved = view.expect("code editor Ctrl + S▎", "Ctrl-S / F5", "Save")
        assert "Ctrl-T" not in saved and "Ctrl-P" not in saved, saved
        view.resize(28, 12)
        narrow = view.expect("Keyboard", "…", "Ctrl + S▎")
        assert "…" in narrow.splitlines()[0] and "Ctrl + S▎" in narrow.splitlines()[0]
        view.resize(125)
        view.expect("code editor Ctrl + S▎", "Ctrl-S / F5", "Save")
        view.write(b"\x15workspace f1")
        help_key = view.expect("workspace f1▎", "Keyboard shortcuts")
        assert "F10" not in help_key, help_key
        view.write(b"\x15return")
        view.expect("return▎", "Enter", "select in lists")
        # Shortcut labels can be looked up without firing the underlying key.
        view.write(F5 + b"\x15git next")
        view.expect("Next changed file", "Next change", "Git")
        view.write(b"\x17previous")
        view.expect("Previous changed file")
        view.write(b"\x15\x1b[200~/new\r\x1b[201~")
        view.expect("No matches.")
        view.write(ESC)
        view.expect(draft)
        # An active picker and its filter survive a trip to the guide.
        view.write(CTRL_P + b"/preview")
        view.expect("/preview", "Next message context")
        view.write(b"\x1bOP")
        view.expect("Keyboard", "Type to filter")
        view.write(b"\x1bOP")
        view.expect("/preview", "Next message context")
        view.write(ESC)
        view.expect(draft)
        check_menu(view, draft)
        view.write(CTRL_B + b"\r")
        view.write(b"Check the side draft")
        view.expect("Check the side draft")
        check_menu(view, "Check the side draft", side=True)
        view.write(ESC)
        view.expect(draft)
        # Check the compact tab bar in a narrow terminal.
        view.resize(42, 16)
        view.write(CTRL_P)
        view.expect("Quick access", "1/7")
        view.write(b"\x1b[D")
        view.expect("All", "7/7")
        view.write(ESC)
        view.expect(draft)
        view.quit()
    assert len(server.requests) == 1
    try:
        ws.open()
        assert ws.state["draft"] == draft
    finally:
        ws.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
