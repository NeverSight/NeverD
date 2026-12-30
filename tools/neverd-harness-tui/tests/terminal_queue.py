"""Steer or stop a real Harness run without sending queued work to the wrong chat."""

import os
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal
from terminal_workspace import command

F2, F3, F6, F7 = b"\x1bOQ", b"\x1bOR", b"\x1b[17~", b"\x1b[18~"


def select_chat(view, title, *expected):
    view.write(F2)
    # The picker can filter before the input receipt, but ignores Enter until then.
    view.expect("Workspace", title, "Enter Select")
    view.write(title.encode() + b"\r")
    view.expect("  /  " + title, "F4 Evidence", *expected)


def wait_for_request(server, count):
    # An in-flight HTTP request is the boundary that F6 must preempt.
    deadline = time.monotonic() + 10
    while len(server.requests) < count and time.monotonic() < deadline:
        time.sleep(0.01)
    assert len(server.requests) == count, len(server.requests)


def exercise(tui, cli, root, server):
    first = "Start the outline."
    priority = "Show the conclusion first."
    update = "Include the blue section."
    queued = "Review the bibliography."
    paused = "Check the captions."
    independent = "Read the separate notes."
    server.requests, server.times = [], []
    server.plan = [
        "hold_empty", "hold_empty", stream("The blue section is included."),
        "hold_empty", stream("Separate notes read."), stream("Captions checked."),
    ]
    workspace = Workspace(cli, server, root)
    try:
        workspace.create({"timeoutSeconds": 60}, title="Queue fixture")
        project_id = workspace.state["activeId"]
        primary = workspace.state["activeProject"]["sessionId"]
        assert workspace.invoke("renameSession", project_id, primary, "", "Outline chat")
        assert workspace.invoke("createSession", project_id)
        secondary = workspace.state["activeProject"]["sessionId"]
        assert workspace.invoke("renameSession", project_id, secondary, "", "Notes chat")
        assert workspace.invoke("selectSession", project_id, primary)
        assert workspace.invoke("updateToolAccess", "chat-only")
    finally:
        workspace.close()

    with terminal(tui, root) as view:
        view.expect("Outline chat", "READY")
        view.submit(first)
        view.expect("RUNNING")
        wait_for_request(server, 1)
        view.submit(queued)
        # A queue update can arrive while the composer still says SENDING.
        view.expect("RUNNING", "1 queued", "F5 Queue", "F6 Add now")
        if os.name != "nt":
            view.write(b"\x1b[?2004;1$y")
            view.expect("F5 Queue (Enter)", "F6 Add now")
            view.write(priority.encode() + b"\r")
        else:
            view.submit(priority)
        view.expect("RUNNING", "2 queued")
        view.write(update.encode())
        view.expect(update)
        view.write(F3)
        view.expect("Queued", queued, priority)
        assert len(server.requests) == 1
        # Filter the second row to the top. F6 must use its captured input,
        # not the first queue slot or the unsent draft behind the picker.
        view.write(b"\rconclusion")
        view.expect("F6 Steer", priority, "conclusion▎")
        view.write(F6)
        view.expect("1 queued", update, "F6 Add now")
        wait_for_request(server, 2)
        if os.name != "nt":
            command(view, "settings", "Workspace settings", "General")
            view.write(b"General\rEnter while\r")
            view.expect("Queue for the next round", "Add to the current task")
            view.write(b"Add to the current task\r" + F5)
            view.expect(update, "F5 Queue", "F6 Add now (Enter)")
            command(view, "shortcuts", "Keyboard", "Type to filter")
            view.write(b"return")
            view.expect("during a task: Add now", "select in lists")
            view.write(b"\x1b")
            view.expect(update, "F6 Add now (Enter)")
            view.write(b"\r")
        else:
            view.write(F6)
        view.expect("The blue section is included.")
        wait_for_request(server, 4)
        # F5 must remain an explicit queue action, even with Steer on Enter.
        view.submit(paused)
        view.expect("1 queued")

        select_chat(view, "Notes chat")
        view.write(F7 + independent.encode())
        view.expect(independent)
        select_chat(view, "Outline chat", "RUNNING", "1 queued")
        view.write(F7)
        view.expect("queue paused", "1 queued")
        assert len(server.requests) == 4

        select_chat(view, "Notes chat", independent)
        view.write(F5)
        view.expect("Separate notes read.", "READY")
        select_chat(view, "Outline chat")
        view.write(b"\x10Resume paused queue\r")
        view.expect("Captions checked.", "READY")
        view.quit()

    assert len(server.requests) == 6, len(server.requests)
    users = [
        "\n".join(msg["content"] for msg in req["messages"] if msg["role"] == "user")
        for req in server.requests
    ]
    assert first in users[0] and queued not in users[0]
    assert first in users[1] and priority in users[1] and update not in users[1] and queued not in users[1]
    assert all(text in users[2] for text in (first, priority, update)) and queued not in users[2]
    assert queued in users[3] and paused not in users[3]
    assert independent in users[4] and all(text not in users[4] for text in (first, priority, update, queued, paused))
    assert paused in users[5] and independent not in users[5]
    try:
        workspace.open()
        assert workspace.state["activeProject"]["sessionId"] == primary
        assert not workspace.state["pendingInputs"] and not workspace.state["queuePaused"]
        assert [row["text"] for row in workspace.rows if row["role"] == "user"] == [
            first, priority, update, queued, paused
        ]
        assert next(row for row in workspace.rows if row["text"] == priority)["inputKind"] == "steer"
        assert next(row for row in workspace.rows if row["text"] == update)["inputKind"] == "steer"
        assert [row["status"] for row in workspace.rows if row["role"] == "assistant"] == [
            "succeeded", "cancelled", "succeeded"
        ]
        assert workspace.invoke("selectSession", project_id, secondary)
        assert [row["text"] for row in workspace.rows] == [independent, "Separate notes read."]
        assert workspace.invoke("createSession", project_id)
        blank = workspace.state["activeProject"]["sessionId"]
        assert workspace.invoke("renameSession", project_id, blank, "", "Blank chat")
        assert workspace.invoke("selectSession", project_id, secondary)
    finally:
        workspace.close()

    # Cancellation has no final timing. Keep the live estimate instead of
    # reverting to the earlier reply, and never take it to another chat.
    server.plan.append("hold_text")
    estimate = re.compile(r"~\S+ TPS")
    with terminal(tui, root) as view:
        view.expect("Notes chat", "Separate notes read.", "READY")
        view.submit("Continue the notes.")
        view.expect("RUNNING", "BLUE-KITE", estimate)
        view.write(F7)
        stopped = view.expect("READY", "BLUE-KITE")
        assert estimate.search(stopped), stopped
        select_chat(view, "Blank chat", "READY")
        assert " TPS" not in view.screen.text()
        view.quit()
    assert len(server.requests) == 7


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
