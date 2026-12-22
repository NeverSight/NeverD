"""A full chat fork copies only completed visible exchanges, not side-chat state."""

from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Handler, Workspace, chat, tool_reply
from subagent_threads import result, tools


def sessions(w):
    return w.state["projects"][0]["sessions"]


def check(w, server):
    server.requests, server.times = [], []
    server.plan = [
        chat("First public answer", native=True),
        chat("Do not include this later answer."),
        tool_reply(("fork", "fork_thread", dict(title="Independent route"))),
        chat("I left the branch idle."),
        chat("New path only."),
        chat("A side answer."),
        chat("After reopening."),
    ]
    w.create(dict(model="fixture"))
    try:
        project, original = w.state["activeId"], w.state["activeProject"]["sessionId"]
        first = w.ask("Keep ID-280.")
        w.ask("Not in the first cut.")
        parent = w.ask("Fork our last completed turn.")
        assert "fork_thread" in tools(server.requests[2]), "no independent thread fork"
        receipt = result(server.requests[3], "fork")
        fork = receipt["thread_id"]
        assert fork and fork != original and receipt["turns"] == 2
        assert receipt["source_thread_id"] == original
        assert receipt["through_message_id"] == w.rows[3]["id"]
        assert not receipt["started"]
        assert (
            next(s for s in sessions(w) if s["id"] == fork)["title"]
            == "Independent route"
        )
        assert w.state["activeProject"]["sessionId"] == original
        assert w.rows[-1]["id"] == parent["id"]
        assert len(server.requests) == 4

        w.invoke("setDraft", "Do not copy this draft.")
        view = w.invoke("previewThread", first["id"], False)
        assert view["kept"] == 2 and view["later"] == 4
        assert not w.invoke("forkThread", first["id"], False, "stale")
        assert not w.invoke("previewThread", w.rows[0]["id"], False)
        assert len(sessions(w)) == 2
        assert w.invoke("forkThread", first["id"], False, view["revision"])
        cut = w.state["activeProject"]["sessionId"]
        origin = w.state["activeProject"]["branchOrigin"]
        assert origin == dict(
            kind="thread", sessionId=original, messageId=first["id"], side=False
        )
        assert cut not in {original, fork} and len(w.rows) == 2
        assert (
            not w.state["draft"]
            and not w.state["pendingInputs"]
            and not w.state["expertTeam"]
        )
        assert not w.state["running"] and len(server.requests) == 4
        assert all("runId" not in r and not r.get("turnUsage") for r in w.rows)
        w.ask("Only this route changes.")
        wire = str(server.requests[-1]["messages"])
        assert "ID-280" in wire and "First public answer" in wire
        assert "Not in the first" not in wire and "fixture-private" not in wire
        assert "Fork our last" not in wire and "this draft" not in wire
        assert w.invoke("selectSession", project, original)
        assert w.state["draft"] == "Do not copy this draft." and len(w.rows) == 6
        assert "Only this route" not in w.export()
        assert w.invoke("selectSession", project, fork)
        assert len(w.rows) == 4 and "Do not include" in w.export()
        assert w.invoke("createSideChat")
        side = w.ask("Ask from side.", side=True)
        view = w.invoke("previewThread", side["id"], True)
        assert view["kept"] == 6
        assert w.invoke("forkThread", side["id"], True, view["revision"])
        side_fork = w.state["activeProject"]["sessionId"]
        assert w.state["activeProject"]["branchOrigin"]["side"]
        assert side_fork != fork and len(w.rows) == 6
        assert w.invoke("deleteSession", project, fork)
        w.reopen()
        assert w.state["activeProject"]["sessionId"] == side_fork
        assert w.state["activeProject"]["branchOrigin"]["messageId"] == side["id"]
        assert len(server.requests) == 6
        w.ask("Can I still use this branch?")
        assert "A side answer." in str(server.requests[-1]["messages"])
        assert len(server.requests) == len(server.plan)

        # Stored provenance is data, never an instruction to open a parent.
        saved = next(w.book.rglob(f"{side_fork}/router/conversation.json"))
        assert (
            json.loads(saved.read_text(encoding="utf-8"))["branchOrigin"]["kind"]
            == "thread"
        )
    finally:
        w.close()


if __name__ == "__main__":
    with (
        tempfile.TemporaryDirectory() as directory,
        ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server,
    ):
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            check(Workspace(sys.argv[1], server, Path(directory)), server)
        finally:
            server.shutdown()
