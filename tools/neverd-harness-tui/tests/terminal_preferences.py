"""Keep changes to model, user instructions and appearance within the chosen scope."""

import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, terminal
from terminal_workspace import command, ESC

CTRL_U, F6 = b"\x15", b"\x1b[17~"


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Settings fixture")
        project = ws.state["activeId"]
        ws.invoke("renameSession", project, "", "", "Other notes")
        assert ws.invoke("createSession", project)
        session = ws.state["activeProject"]["sessionId"]
        ws.invoke("renameSession", project, session, "", "Working notes")
        ws.invoke("setDraft", "untouched draft")
        initial = ws.state["modelSettings"]
    finally:
        ws.close()
    appearance = root / "home" / "appearance.json"
    old = {"language": "en", "theme": "dark", "interfacePx": 13, "codePx": 13,
           "conversationPx": 14, "sidebarWidth": 313, "detailsWidth": 265, "testField": 2}
    appearance.write_text(json.dumps(old), encoding="utf-8")
    with terminal(tui, root) as view:
        view.expect("Working notes", "untouched draft")
        command(view, "chatmodel", "Model for this chat", "Fetch models")
        view.write(ESC)
        view.expect("untouched draft")
        command(view, "chatmodel alternate-demo", "alternate-demo", "F4 Evidence")
        command(view, "effort high", "High", "F4 Evidence")
        command(view, "effort inherit", "F4 Evidence")
        command(view, "chatmodel inherit", "deepseek-flash", "F4 Evidence")
        command(view, "effort medium", "Medium", "F4 Evidence")
        command(view, "connection", "Test connection", "127.0.0.1", "Y Confirm")
        view.write(ESC)
        view.expect("F3 Browse models")
        view.write(F6)
        view.expect("Advanced run settings", "Check server limits")
        view.write(b"\r")
        view.expect("Request timeout", "Reasoning effort")
        view.write(b"\r" + CTRL_U + b"17\r" + F5)
        view.expect("F3 Browse models")
        view.write(F5)
        view.expect("Model settings saved")
        command(view, "prompt", "System prompt", "Working notes", "Search conversations")
        view.write(b"Search conversations\rOther notes\r")
        view.expect("Other notes", "All projects")
        view.write(b"Other notes\r")
        view.expect("Additional instructions", "Replace inherited prompt")
        view.write(b"\r")
        view.expect("Ctrl-U Clear")
        view.submit("Use two short paragraphs.\nCite the source.", chat=False)
        view.expect("Use two short paragraphs.", "F5 Save settings")
        view.write(F5)
        view.expect("Y Confirm", "Cite the source.", "Other notes")
        view.write(b"y")
        view.expect("Working notes", "untouched draft")
        command(view, "settings", "Workspace settings", "Appearance")
        view.write(b"General\r")
        view.expect("Enter while a task is running", "Queue for the next round")
        view.write(b"Enter while\rAdd to the current task\r")
        view.expect("Add to the current task", "F5 Save settings")
        view.write(F5)
        view.expect("Working notes", "untouched draft")
        command(view, "settings", "Workspace settings", "Appearance")
        view.write(b"Appearance\r")
        view.expect("GUI / TUI", "Language", "Dark")
        view.write(b"\rfr\r")
        view.expect("Français", "F5 Save settings")
        view.write(F5)
        view.expect("appearance.json", "untouched draft")
        view.quit()
    assert json.loads(appearance.read_text(encoding="utf-8")) == {
        **old, "language": "fr", "followUp": "steer"
    }
    with terminal(tui, root) as view:
        view.expect("Working notes", "untouched draft")
        command(view, "settings", "Workspace settings", "General")
        view.write(b"General\r")
        view.expect("Enter while a task is running", "Add to the current task")
        view.write(ESC)
        view.expect("Workspace settings", "Appearance")
        view.write(ESC)
        view.expect("Working notes", "untouched draft")
        view.quit()
    assert not server.requests
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == session
        assert ws.state["draft"] == "untouched draft"
        assert ws.state["modelSettings"]["timeoutSeconds"] == 17
        for field in ("url", "model", "protocol", "contextTokens", "outputTokens", "hasKey"):
            assert ws.state["modelSettings"][field] == initial[field]
        assert ws.state["sessionModel"]["overrides"] == {"effort": "medium"}
        assert not ws.invoke("promptSettings")["session"]["text"]
        other = ws.invoke("promptSettingsFor", {"projectId": project, "sessionId": ""})
        assert other["session"]["text"] == "Use two short paragraphs.\nCite the source."
        assert not other["project"]["text"] and not other["global"]["text"]
    finally:
        ws.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
