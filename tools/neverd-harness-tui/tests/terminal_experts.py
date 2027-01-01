"""Ask, redirect and resume one expert in a real PTY / ConPTY."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_queue import wait_for_request
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import command


def exercise(tui, cli, root, server):
    server.requests, server.times = [], []
    server.plan = ["hold_empty", stream("Looked at row 4."), stream("The second result is 017.")]
    ws = Workspace(cli, server, root)
    try:
        ws.create(dict(model="fixture", maxAgents=2, timeoutSeconds=60), title="Expert fixture")
        ws.invoke("setDraft", "Unsaved note")
    finally:
        ws.close()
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
    finally:
        ws.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
