"""Switch answers in a live main chat and side chat without sending their drafts."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import DEFAULT_SEND_HINT, F5, Workspace, run_fixture, stream, terminal
from terminal_queue import F6, wait_for_request
from terminal_workspace import command, CTRL_B, ESC

CLEAR = b"\x15"


def menu(view, query, action):
    command(view, "messages " + query, "Message actions", query)
    view.write(b"\r")
    view.expect(action, "Details")
    view.write(action.encode() + b"\r")


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [
        stream("Copper reply."), stream("Follow-up retained."),
        stream("Silver reply."), stream("Golden reply."),
        "hold_empty", stream("Side copper."), stream("Side silver."),
    ], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Library")
        assert ws.invoke("updateToolAccess", "chat-only")
        assert ws.invoke("createSession", ws.state["activeId"])
        main = ws.state["activeProject"]["sessionId"]
        assert main
        ws.invoke("attachSelection", "SOURCE-42", "Original excerpt", False)
        ws.ask("Original wording")
        ws.ask("Continue the first answer")
        ws.invoke("attachSelection", "UNSENT-91", "Next excerpt", False)
        ws.invoke("setDraft", "Main scratch")
    finally:
        ws.close()

    with terminal(tui, root, columns=114, rows=35) as view:
        view.expect("Main scratch", "Copper reply.", "Follow-up retained.")
        menu(view, "Copper reply", "Regenerate answer")
        view.expect("Y Confirm", "Original wording", "Original excerpt", "Your draft stays here.")
        view.write(ESC)
        view.expect("Regenerate answer", "Edit and resend", "Copper reply")
        view.write(b"regenerate answer\r")
        view.expect("Y Confirm", "Original wording", "Original excerpt")
        assert len(server.requests) == 2
        view.write(b"y")
        view.expect("Silver reply.", "Answer 2 of 2", "Main scratch", "READY",
                    absent=("Follow-up retained.",))
        assert len(server.requests) == 3
        assert "SOURCE-42" in str(server.requests[-1])

        menu(view, "Silver reply", "Edit and resend")
        view.expect("Original wording", "Enter New line")
        view.write(CLEAR)
        view.submit("New wording", chat=False)
        view.expect("New wording", "Y Confirm", "Original excerpt", absent=("Next excerpt",))
        view.write(ESC)
        view.expect("New wording", "Enter New line")
        assert len(server.requests) == 3
        view.write(F5)
        view.expect("New wording", "Y Confirm")
        view.write(b"y")
        view.expect("Golden reply.", "Answer 3 of 3", "Main scratch", "READY")
        assert len(server.requests) == 4
        assert "New wording" in str(server.requests[-1])
        assert "SOURCE-42" in str(server.requests[-1])
        assert "Continue the first answer" not in str(server.requests[-1])

        menu(view, "New wording", "Edit and resend")
        view.expect("New wording", "Enter New line")
        view.write(ESC)
        view.expect("New wording", "Edit and resend", "Edit message")
        view.write(ESC)
        view.expect("Message actions", "Golden reply")
        view.write(ESC)
        view.expect("Golden reply.", "Main scratch", "1 attached")
        menu(view, "Golden reply", "Previous answer")
        view.expect("Silver reply.", "Answer 2 of 3", "F4 Evidence for this turn",
                    absent=("Golden reply.",))
        menu(view, "Silver reply", "Previous answer")
        view.expect("Copper reply.", "Follow-up retained.", "Answer 1 of 3", "Main scratch")
        assert len(server.requests) == 4
        view.quit()

    with terminal(tui, root, columns=108, rows=34) as view:
        view.expect("Copper reply.", "Answer 1 of 3", "Follow-up retained.", "Main scratch")
        menu(view, "Copper reply", "Next answer")
        view.expect("Silver reply.", "Answer 2 of 3", absent=("Follow-up retained.",))
        view.write(ESC)
        view.expect("Main scratch", DEFAULT_SEND_HINT, absent=("Esc Latest",))
        view.write(CTRL_B + b"\r")
        view.expect("Side chat", "Esc Main conversation")
        view.submit("Another question")
        view.expect("Another question", "RUNNING", "F6 Add now")
        wait_for_request(server, 5)
        view.write(b"Include a date" + F6)
        view.expect("Side copper.", "Include a date", "Added to the current task", "READY")
        view.write(b"Side scratch")
        view.expect("Side scratch")
        menu(view, "Side copper", "Regenerate answer")
        view.expect("Y Confirm", "Another question", "Include a date", absent=("Side scratch",))
        view.write(b"y")
        view.expect("Side silver.", "Answer 2 of 2", "Side scratch", "READY")
        menu(view, "Side silver", "Previous answer")
        view.expect("Side copper.", "Answer 1 of 2", "Side scratch")
        view.quit()

    assert len(server.requests) == len(server.plan) == 7
    assert "Include a date" in str(server.requests[-1]["messages"])
    assert "scratch" not in str(server.requests) and "UNSENT-91" not in str(server.requests)
    try:
        ws.open()
        assert ws.state["activeProject"]["sessionId"] == main
        assert ws.state["draft"] == "Main scratch"
        assert [item["text"] for item in ws.state["draftContext"]] == ["UNSENT-91"]
        assert ws.side["draft"] == "Side scratch"
        assert [row["text"] for row in ws.rows] == ["Original wording", "Silver reply."]
        assert [row["text"] for row in ws.side_rows] == ["Another question", "Side copper.", "Include a date"]
        assert ws.side_rows[-1]["inputKind"] == "steer"
        assert ws.rows[-1]["replyVersionCount"] == 3 and ws.rows[-1]["replyVersion"] == 2
        assert ws.side_rows[1]["replyVersionCount"] == 2 and ws.side_rows[1]["replyVersion"] == 1
    finally:
        ws.close()
    print("Switched main and side answers, restored follow-ups and preserved both drafts and context.")


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
