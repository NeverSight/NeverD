"""Revisit a turn's evidence after restoring an earlier answer and its follow-ups."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import (
    F4, F5, SAMPLE_INSTRUCTION, Workspace, prepare, run_fixture, stream, terminal,
)
from terminal_revisions import menu


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("COPPER noted.")], [], []
    session, record = prepare(cli, server, root)
    server.plan.extend([
        stream("Copper reference."), stream("Future retained."),
        stream("Silver revision."), stream("COPPER continued."),
    ])
    ws = Workspace(cli, server, root)
    followup = "Review the earlier reference"
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == session
        first = ws.ask("Summarize the sample")
        ws.ask("Preserve this follow-up")
        ws.invoke("setDraft", followup)
        before = [row["id"] for row in ws.rows]
    finally:
        ws.close()

    assert len(server.requests) == 3
    with terminal(tui, root, columns=124, rows=39) as view:
        view.expect("Copper reference.", "Future retained.", followup)
        menu(view, "Copper reference", "Regenerate answer")
        view.expect("Summarize the sample", "Y Confirm")
        view.write(b"y")
        view.expect("Silver revision.", "Answer 2 of 2", followup, "READY",
                    absent=("Future retained.",))
        request = str(server.requests[-1]["messages"])
        assert record in request and followup not in request and "Preserve this follow-up" not in request

        # The latest reply has no record. F4 must target the restored turn.
        menu(view, "Silver revision", "Previous answer")
        view.expect("Copper reference.", "Future retained.", followup,
                    "Answer 1 of 2", "F4 Evidence for this turn")
        view.write(F4)
        view.expect(record, "Evidence from this reply")
        view.write(b"\r")
        view.expect(SAMPLE_INSTRUCTION)
        view.write(b"A")
        view.expect("1 attached", followup)
        assert len(server.requests) == 4
        view.write(F5)
        view.expect("COPPER continued.", "READY")
        view.quit()

    assert len(server.requests) == len(server.plan) == 5
    last = server.requests[-1]["messages"]
    assert "Future retained." in str(last) and "Silver revision." not in str(last)
    assert record in str(last[-1]) and followup in str(last[-1])
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == session
        assert [row["id"] for row in ws.rows[:-2]] == before
        restored = next(row for row in ws.rows if row["id"] == first["id"])
        assert restored["runId"] == first["runId"] and restored["replyVersion"] == 1
        assert any(item.get("evidenceId") == record for item in ws.rows[-2]["context"])
        assert ws.rows[-1]["text"] == "COPPER continued."
    finally:
        ws.close()
    print("Restored the original answer, opened its evidence and continued in the same session.")


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
