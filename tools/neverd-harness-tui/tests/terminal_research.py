"""Exercise research controls and verify that review and cancellation never send a request."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import command, ESC


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("A saved response")], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Research fixture")
        assert ws.invoke("updateToolAccess", "chat-only")
        ws.ask("A saved question")
        ws.invoke("setDraft", "Review pending")
    finally:
        ws.close()
    with terminal(tui, root) as view:
        view.expect("A saved response", "Review pending")
        command(view, "research", "Research log", "Open questions")
        view.write(b"open questions\r")
        view.expect("Nothing recorded yet")
        command(view, "memory", "Project memory")
        view.write(b"\r")
        view.expect("Add project memory")
        view.write(b"\r")
        view.expect("Ctrl-U Clear")
        view.submit("Example only: verify my notes.")
        view.expect("Project memory", "verify my notes.")
        view.write(b"verify my\r")
        view.expect("Edit and confirm memory")
        view.write(b"\r")
        view.expect("Edit or confirm this version")
        view.write(b"\r")
        view.expect("Ctrl-U Clear")
        view.write(b"\x15Updated memory." + F5)
        view.expect("Updated memory.", "Project memory")
        view.write(b"updated\r\rforget\r")
        view.expect("Y Confirm", "Updated memory.")
        view.write(ESC)
        view.expect("Updated memory.", "Project memory")
        command(view, "goal Prepare a report", "Prepare a report", "Maximum rounds")
        view.write(F5)
        view.expect("Y Confirm", "Completion is checked", "Prepare a report")
        view.write(ESC)
        view.expect("Prepare a report", "F5 Start goal")
        command(view, "experts", "Expert team", "New assignment", "Arm check")
        view.write(b"new assignment\r")
        view.expect("Expert name", "Trusted local checker")
        view.write(F5)
        view.expect("Use an idle chat with full access")
        command(view, "batch", "Batch scripts", "Review scripts", "batch.json")
        preview = command(view, "preview", "Next message context", "Context timeline",
                          re.compile(r"\d+ / [1-9]\d* tokens"))
        assert "Draft attachments" not in preview, preview
        view.write(b"\r")
        view.expect(re.compile(r"Next input estimate: \d+ tokens"), re.compile(r"Compactions: \d+"))
        command(view, "compact", "Keep message", "Summary focus")
        view.write(b"\r")
        view.expect("Y Confirm", "The original conversation stays intact")
        view.write(ESC)
        view.expect("Compact conversation", "Keep message")
        command(view, "usage", "Session costs and alerts", "Session total")
        view.write(ESC)
        view.expect("Review pending", "A saved response")
        view.quit()
    assert len(server.requests) == 1
    try:
        ws.open()
        ws.invoke("refreshMemory")
        assert ws.state["draft"] == "Review pending"
        assert ws.state["goal"]["status"] == "none"
        assert [r["text"] for r in ws.state["projectMemory"]] == ["Updated memory."]
        assert ws.state["toolAccess"] == "chat-only"
    finally:
        ws.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
