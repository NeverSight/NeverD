"""Resolve a request once or for its project on a private terminal."""

import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import DEFAULT_SEND_HINT, F5, Workspace, run_fixture, terminal, tool_reply
from terminal_workspace import command, CTRL_K, ESC

F6, F8 = b"\x1b[17~", b"\x1b[19~"


def reset_rule(view):
    def settings():
        command(view, "settings", "Workspace settings", "General")
        view.write(b"general\r")
        view.expect("Workspace default", "Require approval each time",
                    "This project: Library", "Decline automatically")

    settings()
    view.write(b"workspace default\r")
    view.expect("Allow automatically", "Require approval each time")
    view.write(b"allow automatically\r" + F5)
    view.expect("Y Confirm", "Workspace default", "Allow automatically")
    view.write(ESC)
    view.expect("Allow automatically", "F5 Save settings")
    # ConPTY encodes a standalone Escape as a key press and release.
    view.write(ESC)
    view.expect("Workspace settings", "General", "Enter Select")
    view.write(ESC)
    view.expect("Unsent reminder", "F4 Evidence")
    settings()
    view.write(b"this project\r")
    view.expect("Use workspace default", "Allow automatically", "Decline automatically")
    view.write(b"use workspace default\r" + F5)
    view.expect("Y Confirm", "This project: Library", "Use workspace default", "book")
    view.write(b"y")
    view.expect("Unsent reminder", "F4 Evidence")


def exercise(tui, cli, root, server):
    def request(key):
        return tool_reply((key, "add_analysis_object",
                           dict(path="manifest.txt", reason="Review the manifest")))

    def finish(key, answer):
        return tool_reply((key, "submit_result", dict(
            result=dict(answer=answer, findings=[], unresolved=[]))))

    server.plan, server.requests, server.times = [
        request("first"), finish("one", "Decision recorded."),
        request("second"), finish("two", "Project choice recorded."),
        request("third"), finish("three", "Used saved choice."),
    ], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Library")
        # Keep the scripted request pairs independent of idle memory generation.
        assert ws.invoke("updateMemorySettings", True, False)
        ws.invoke("renameSession", ws.state["activeId"], "", "", "Permission notes")
        assert ws.state["activeProject"]["objectApprovalMode"] == "inherit"
        assert not ws.state["autoAddAnalysisObjects"]
        (ws.book / "manifest.txt").write_text("Only for this test", encoding="utf-8")
    finally:
        ws.close()

    def open_request(view):
        view.expect("F8 APPROVAL")
        view.write(F8)
        view.expect("Analysis object approvals", "manifest.txt  ·  Library")
        # The original directory must remain searchable behind the short label.
        view.write(b"book")
        view.expect("Filter  book", "manifest.txt  ·  Library")
        view.write(b"\r")
        view.expect("Allow adding this analysis object?", "Review the manifest",
                    "More approval options", "Library")

    with terminal(tui, root) as view:
        view.expect("Permission notes", "READY")
        view.submit("Check the manifest once")
        open_request(view)
        view.resize(42, 21)
        view.expect("Y Allow once", "N", "F6", "Esc", absent=("More approval options",))
        view.resize(125, 40)
        view.expect("Y Allow once", "N Decline this time", "F6 More approval options")
        # Filtering a different menu must never approve a pending request.
        view.write(CTRL_K + b"y")
        view.expect("F6 Conversation menu", "F8 APPROVAL")
        view.write(ESC)
        open_request(view)
        view.write(b"n")
        view.expect("Analysis object approvals", absent=("F8 APPROVAL",))
        view.write(ESC)
        view.expect("Decision recorded.", "READY")
        assert len(server.requests) == 2

        # Use a separate conversation for each request. A follow-up on a
        # completed turn can be routed to text-only chat without any tools.
        command(view, "new", "Ask about this project", DEFAULT_SEND_HINT, "READY")
        command(view, "rename Project rule", "Project rule", "READY")
        view.submit("Register manifest.txt as an analysis object")
        open_request(view)
        view.write(F6)
        view.expect("Always allow for this project", "Always decline for this project")
        view.write(b"always allow\r")
        view.expect("Y Confirm", "Applies to future requests", "Library", "manifest.txt")
        view.write(ESC)
        view.expect("Allow adding this analysis object?", "F8 APPROVAL")
        assert len(server.requests) == 3
        view.write(F6 + b"always decline\r")
        view.expect("Y Confirm", "Always decline for this project", "Library", "manifest.txt")
        view.write(b"y")
        view.expect("Analysis object approvals", absent=("F8 APPROVAL",))
        view.write(ESC)
        view.expect("Project choice recorded.", "READY")
        view.quit()

    with terminal(tui, root) as view:
        view.expect("Project rule", "Project choice recorded.")
        command(view, "new", "Ask about this project", DEFAULT_SEND_HINT, "READY")
        command(view, "rename Reopened", "Reopened", "READY")
        view.submit("Register manifest.txt as an analysis object")
        view.expect("Used saved choice.", "READY", absent=("F8 APPROVAL",))
        view.quit()

    assert len(server.requests) == len(server.plan) == 6
    for request in server.requests[1::2]:
        response = request["messages"][-1]
        assert response["role"] == "tool" and json.loads(response["content"])["error_code"] == "denied"
    try:
        ws.open()
        assert ws.state["activeProject"]["objectApprovalMode"] == "deny"
        assert not ws.state["autoAddAnalysisObjects"]
        assert not ws.state["activeProject"]["objects"]
        assert not ws.state["analysisObjectApprovals"]
        ws.invoke("setDraft", "Unsent reminder")
    finally:
        ws.close()

    with terminal(tui, root) as view:
        view.expect("Unsent reminder", "Used saved choice.")
        reset_rule(view)
        view.quit()
    try:
        ws.open()
        assert ws.state["activeProject"]["objectApprovalMode"] == "inherit"
        assert not ws.state["autoAddAnalysisObjects"]
        assert ws.state["draft"] == "Unsent reminder"
    finally:
        ws.close()
    assert len(server.requests) == 6
    print("Declined once, cancelled an allow, saved a project rule across sessions and reset it.")


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
