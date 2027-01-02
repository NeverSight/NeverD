"""Ask, redirect and resume one expert in a real PTY / ConPTY."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_queue import wait_for_request
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import ESC, command


def checked_assignments(tui, root, ws, server):
    """An older installed CLI can review file and batch assignments."""
    with terminal(tui, root) as view:
        view.expect("Expert fixture", "Unsaved note")
        team = command(view, "experts", "New assignment", "Arm check", "Batch scripts")
        assert "Ask an expert" not in team
        view.write(b"\r")
        view.expect("Trusted local checker", "Deliver to", absent=("Time limit (s)",))
        view.write(ESC)
        view.expect("Expert team", "Batch scripts")
        view.write(b"batch scripts\r")
        view.expect("Review scripts", "batch.json")
        view.quit()
    try:
        ws.open()
        assert ws.state["draft"] == "Unsaved note"
        assert not ws.state["expertTeam"] and not server.requests
    finally:
        ws.close()


def exercise(tui, cli, root, server):
    server.requests, server.times = [], []
    server.plan = ["hold_empty", stream("Looked at row 4."), stream("The second result is 017.")]
    ws = Workspace(cli, server, root)
    try:
        ws.create(dict(model="fixture", maxAgents=2, timeoutSeconds=60), title="Expert fixture")
        questions = ws.state["expertLimits"].get("questionLength", 0) > 0
        ws.invoke("setDraft", "Unsaved note")
    finally:
        ws.close()
    if not questions:
        return checked_assignments(tui, root, ws, server)
    with terminal(tui, root) as view:
        view.expect("Expert fixture", "Unsaved note")
        command(view, "experts", "Ask an expert", "Arm check")
        view.write(b"ask an expert\r")
        view.expect("Expert name", "Time limit (s)", absent=("Trusted local checker",))
        view.write(b"expert name\r")
        view.expect("Expert name", "Enter Apply")
        view.write(b"rows\r")
        view.expect("Expert name", "rows", "F5 Ask an expert")
        view.write(b"investigate\r")
        view.expect("Ctrl-U Clear")
        view.submit("Read row 3.", chat=False)
        view.expect("Read row 3.", "Time limit (s)")
        view.write(F5)
        wait_for_request(server, 1)
        view.expect("Unsaved note", "/experts", "1 active")
        command(view, "experts", "rows", "Running")
        view.write(b"rows\r")
        view.expect("Send update", "Cancel", "Details")
        view.write(b"send update\r")
        view.expect("Ctrl-U Clear")
        view.submit("Use row 4 instead.", chat=False)
        wait_for_request(server, 2)
        view.expect("Unsaved note", "/experts", "Done without a check")
        command(view, "experts", "rows", "Done without a check")
        view.write(b"rows\r")
        view.expect("Looked at row 4.", "Updates applied: 1", "Assigned by you", "Ask an expert")
        view.write(b"\r")
        view.expect("rows", "Time limit (s)")
        view.write(b"investigate\r")
        view.expect("Ctrl-U Clear")
        view.submit("Report the identifier.", chat=False)
        view.expect("Report the identifier.", "Time limit (s)")
        view.write(F5)
        wait_for_request(server, 3)
        view.expect("Unsaved note", "Done without a check")
        view.quit()
    try:
        ws.open()
        assert ws.state["draft"] == "Unsaved note"
        (row,) = ws.state["expertTeam"]
        assert row["task_name"] == "rows" and row["answer"] == "The second result is 017."
        assert "accepted" not in row
        assert len(server.requests) == 3
        assert "Read row 3." in str(server.requests[1])
        assert "Use row 4 instead." in str(server.requests[1])
        assert "Looked at row 4." in str(server.requests[2])
        assert "Unsaved note" not in str(server.requests)
        assert ws.invoke("updateToolAccess", "read-only")
    finally:
        ws.close()

    # Invalid settings shouldn't be reported as an invalid name or question.
    hint = "Use an idle chat with full access, at least two agents and one level of delegation."
    with terminal(tui, root) as view:
        view.expect("Unsaved note", "F4")
        command(view, "experts", "Ask an expert", "rows")
        view.write(b"ask an expert\r")
        view.expect("Expert name", hint)
        view.write(b"expert name\r")
        view.expect("Enter Apply")
        view.write(b"later\r")
        view.expect("later", "Time limit (s)")
        view.write(b"investigate\r")
        view.expect("Ctrl-U Clear")
        view.submit("Is row 5 present?", chat=False)
        view.expect("Is row 5 present?", "F5 Ask an expert")
        view.write(F5)
        view.expect("later", "Is row 5 present?", hint, absent=("Check the expert name",))
        view.resize(32, 12)
        narrow = view.expect("F5", "delegation.", "›", "2/5", "later", "present?")
        assert "".join(hint.split()) in "".join(narrow.split())
        view.write(b"\x1b[B")
        view.expect("3/5", "› Total token", "delegation.")
        view.resize(125, 40)
        view.expect("later", "Is row 5 present?", hint)
        view.quit()
    try:
        ws.open()
        assert ws.state["toolAccess"] == "read-only"
        assert ws.state["draft"] == "Unsaved note"
        assert ws.state["expertTeam"] == [row] and len(server.requests) == 3
    finally:
        ws.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
