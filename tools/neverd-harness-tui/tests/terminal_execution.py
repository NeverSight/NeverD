"""Filter and copy failed calls, inspect a successful call and review turn usage offline."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from terminal_session import Workspace, run_fixture, stream, terminal, tool_reply
from terminal_workspace import command, ESC


def exercise(tui, cli, root, server):
    server.plan, server.requests, server.times = [
        tool_reply(("missing", "read_project_file", {"path": "missing.txt"})),
        tool_reply(("present", "read_project_file", {"path": "notes.txt"})),
        stream("Only notes.txt is available."),
    ], [], []
    ws = Workspace(cli, server, root)
    try:
        ws.create({}, title="Trace fixture")
        assert ws.invoke("updateToolAccess", "read-only")
        (ws.book / "notes.txt").write_text("Please check the second item.", encoding="utf-8")
        ws.invoke("refreshFiles")
        ws.ask("Read missing.txt and notes.txt")
        calls = ws.invoke("execution", ws.rows[-1]["runId"])
        assert [row["state"] for row in calls] == ["failed", "succeeded"], calls
        ws.invoke("setDraft", "Question in progress")
    finally:
        ws.close()

    with terminal(tui, root) as view:
        view.expect("Question in progress", "Only notes.txt is available.")
        command(view, "messages Only notes", "Only notes.txt is available.")
        view.write(b"\rexecution\r")
        view.expect("Show failed calls only", "missing.txt", "notes.txt")
        view.write(b"show failed\r")
        filtered = view.expect("Copy failed calls", "Clear filter", "missing.txt")
        assert "notes.txt" not in filtered
        view.write(b"copy failed\r")
        preview = view.expect("OSC 52", "missing.txt", "agent_tool")
        assert "notes.txt" not in preview and "objectId" not in preview
        view.write(ESC)
        view.expect("Clear filter")
        view.write(b"clear filter\rnotes.txt\r")
        view.expect("Copy tool call", "Please check the second item.")
        view.write(ESC)
        view.expect("Show failed calls only", "missing.txt")
        view.write(ESC)
        view.expect("Question in progress")
        command(view, "messages Only notes", "Only notes.txt is available.")
        view.write(b"\rtiming\r")
        view.expect("Timing and usage", "Cache hits", "First text", "Answer", "Details")
        view.write(b"\r")
        view.expect("cached", "contextAttempts")
        view.write(b"\x06failedTools")
        view.expect("1/1", '"failedTools": 1')
        view.write(ESC)
        view.expect("Ctrl-F Find")
        view.write(ESC)
        view.expect("Timing and usage", "Cache hits")
        view.quit()
    assert len(server.requests) == 3


if __name__ == "__main__":
    run_fixture(exercise, __doc__)
