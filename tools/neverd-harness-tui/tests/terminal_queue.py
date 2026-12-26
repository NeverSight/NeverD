"""Steer or stop a real Harness run without sending queued work to the wrong chat."""

from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import F5, Workspace, run_fixture, stream, terminal

F2, F3, F6, F7 = b"\x1bOQ", b"\x1bOR", b"\x1b[17~", b"\x1b[18~"


def select_chat(view, title, *expected):
    view.write(F2)
    view.expect("Workspace", title)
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
    update = "Include the blue section."
    queued = "Review the bibliography."
    paused = "Check the captions."
    independent = "Read the separate notes."
    server.requests, server.times = [], []
    server.plan = [
        "hold_empty", stream("The blue section is included."),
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
        view.expect("1 queued")
        view.write(F3)
        view.expect("Queued", queued)
        assert len(server.requests) == 1
        view.write(b"\x1b")
        view.expect("F4 Evidence")
        view.write(update.encode() + F6)
        view.expect("The blue section is included.")
        wait_for_request(server, 3)
        view.submit(paused)
        view.expect("1 queued")

        select_chat(view, "Notes chat")
        view.write(F7 + independent.encode())
        view.expect(independent)
        select_chat(view, "Outline chat", "RUNNING", "1 queued")
        view.write(F7)
        view.expect("queue paused", "1 queued")
        assert len(server.requests) == 3

        select_chat(view, "Notes chat", independent)
        view.write(F5)
        view.expect("Separate notes read.", "READY")
        select_chat(view, "Outline chat")
        view.write(b"\x10Resume paused queue\r")
        view.expect("Captions checked.", "READY")
        view.quit()

    assert len(server.requests) == 5, len(server.requests)
    users = [
        "\n".join(msg["content"] for msg in req["messages"] if msg["role"] == "user")
        for req in server.requests
    ]
    assert first in users[0] and queued not in users[0]
    assert first in users[1] and update in users[1] and queued not in users[1]
    assert queued in users[2] and paused not in users[2]
    assert independent in users[3] and all(text not in users[3] for text in (first, update, queued, paused))
    assert paused in users[4] and independent not in users[4]
    try:
        workspace.open()
        assert workspace.state["activeProject"]["sessionId"] == primary
        assert not workspace.state["pendingInputs"] and not workspace.state["queuePaused"]
        assert [row["text"] for row in workspace.rows if row["role"] == "user"] == [
            first, update, queued, paused
        ]
        assert next(row for row in workspace.rows if row["text"] == update)["inputKind"] == "steer"
        assert [row["status"] for row in workspace.rows if row["role"] == "assistant"] == [
            "succeeded", "cancelled", "succeeded"
        ]
        assert workspace.invoke("selectSession", project_id, secondary)
        assert [row["text"] for row in workspace.rows] == [independent, "Separate notes read."]
    finally:
        workspace.close()


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
