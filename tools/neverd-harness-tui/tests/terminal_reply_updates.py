"""Edit an accepted update, switch between different turn lengths and recover the original evidence."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import (
    DEFAULT_SEND_HINT, F4, SAMPLE_INSTRUCTION, Workspace, prepare, run_fixture, stream, terminal,
)
from terminal_revisions import CLEAR, menu
from terminal_queue import F6, wait_for_request
from terminal_workspace import ESC


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [stream("COPPER noted.")], [], []
    session, record = prepare(cli, server, root)
    question = "Describe the saved sample"
    first = "Include the first line"
    second = "Mention the revision"
    change = "Include only the title"
    draft = "Private scratch"
    server.plan.extend([
        "hold_empty", "hold_empty", stream("Original report."),
        stream("Follow-up kept."), stream("Short report."),
        stream("Fresh report."), stream("Alternative report."),
    ])

    with terminal(tui, root, columns=126, rows=46) as view:
        view.expect("COPPER noted.", "1 attached")
        view.submit(question)
        for count, (submitted, update) in enumerate(((question, first), (first, second)), start=2):
            view.expect(submitted, "RUNNING", "F6 Add now")
            wait_for_request(server, count)
            view.write(update.encode() + F6)
        screen = view.expect(question, first, second, "Original report.", "READY",
                             "Added to the current task")
        assert screen.index(question) < screen.index(first) < screen.index(second) < screen.index("Original report.")
        view.submit("Save this follow-up")
        view.expect("Follow-up kept.", "READY")
        view.write(draft.encode())
        view.expect(draft)

        # Editing from the answer starts at the last accepted input. Cancel
        # before sending and target the earlier update directly instead.
        menu(view, "Original report", "Edit and resend")
        view.expect(second, "Enter New line")
        view.write(ESC)
        view.expect("Regenerate answer", "Edit and resend")
        view.write(ESC)
        view.expect("Message actions")
        view.write(ESC)
        view.expect("Follow-up kept.", draft)
        menu(view, first, "Edit and resend")
        view.expect(first, "Enter New line")
        view.write(CLEAR)
        view.submit(change, chat=False)
        view.expect("Y Confirm", question, change, "Later updates stay with the previous answer.",
                    absent=(first, second, draft))
        assert len(server.requests) == 5
        view.write(b"y")
        view.expect("Short report.", "Answer 2 of 2", draft, change, "READY",
                    absent=(second, "Follow-up kept."))
        revised = str(server.requests[5]["messages"])
        assert all(revised.count(text) == 1 for text in (question, change))
        assert all(text not in revised for text in (first, second, draft, "Follow-up kept."))
        assert record in revised

        menu(view, question, "Edit and resend")
        view.expect(question, "Enter New line")
        view.write(CLEAR)
        view.submit("Start the report again", chat=False)
        view.expect("Y Confirm", "Start the report again", "Later updates stay with the previous answer.",
                    absent=(change, draft))
        view.write(b"y")
        view.expect("Fresh report.", "Answer 3 of 3", draft, "READY", absent=(change,))
        fresh = str(server.requests[6]["messages"])
        assert record in fresh and "Start the report again" in fresh
        assert all(text not in fresh for text in (question, first, second, change, draft))

        menu(view, "Fresh report", "Previous answer")
        view.expect("Short report.", "Answer 2 of 3", "F4 Evidence for this turn")
        menu(view, "Short report", "Previous answer")
        view.expect("Original report.", "Follow-up kept.", "Answer 1 of 3",
                    "F4 Evidence for this turn", draft)
        view.write(F4)
        view.expect(record, "Evidence from this reply")
        view.write(b"Choose another reply\r")
        view.expect("Turn 2  ·  " + question, "Turn 3  ·  Save this follow-up", absent=(first, second))
        view.write(question.encode() + b"\r")
        view.expect(record, "Evidence from this reply")
        view.write(b"\r")
        view.expect(SAMPLE_INSTRUCTION, "sample.elf")
        view.write(ESC)
        view.expect("F4 Evidence for this turn")

        # Searching a correction must reach the same record, even though
        # the correction has no run ID and the latest reply has no evidence.
        view.write(b"\x06" + first.encode())
        view.expect("1 match", first)
        view.write(b"\r")
        view.expect(first, "F4 Evidence for this turn")
        view.write(F4)
        view.expect(record, "Evidence from this reply")
        view.write(b"\r")
        view.expect(SAMPLE_INSTRUCTION)
        view.write(b"a")
        view.expect(draft, "1 attached", DEFAULT_SEND_HINT, "F4 Evidence for this turn", "Esc Latest")
        view.resize(42, 20)
        view.expect(draft, DEFAULT_SEND_HINT, "F4", "Esc")
        view.resize(126, 46)
        view.expect(draft, "1 attached", DEFAULT_SEND_HINT, "F4 Evidence for this turn", "Esc Latest")
        menu(view, "Original report", "Regenerate answer")
        view.expect("Y Confirm", question, first, second, absent=(draft,))
        assert len(server.requests) == 7
        view.write(b"y")
        view.expect("Alternative report.", draft, "READY")
        retried = str(server.requests[7]["messages"])
        assert retried.index(question) < retried.index(first) < retried.index(second)
        assert all(text not in retried for text in ("Follow-up kept.", change, draft))
        view.quit()

    assert len(server.requests) == len(server.plan) == 8
    ws = Workspace(cli, server, root)
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == session and ws.state["draft"] == draft
        assert [item["evidenceId"] for item in ws.state["draftContext"]] == [record]
        assert [row["text"] for row in ws.rows if row.get("inputKind") == "steer"] == [first, second]
        assert next(row for row in ws.rows if row["text"] == question)["context"][0]["evidenceId"] == record
    finally:
        ws.close()
    print("Revised accepted updates, restored their reply and verified the original evidence.")


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
