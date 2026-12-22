"""Drive the real async worker scheduler, file checks and workspace over stdio."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Workspace, chat, tool_reply
from subagent_threads import result, tools


class Model(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(body)
        try:
            reply = self.server.respond(body)
        except Exception as error:
            self.server.errors.append(error)
            reply = chat("Fixture error")
        payload = json.dumps(reply).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        try:
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass  # A test deliberately cancels the request.


def record(workspace, name, side=False):
    state = workspace.side if side else workspace.state
    return next((r for r in state.get("expertTeam", []) if r["task_name"] == name), {})


def wait_for(workspace, name, states, side=False):
    while True:
        job = record(workspace, name, side)
        if job.get("status") in states:
            return job
        assert not job or job["active"], job
        workspace.read()


def last_user(body):
    return next(m["content"] for m in reversed(body["messages"]) if m["role"] == "user")


def dispatch(name, task, **kwargs):
    return (
        name,
        "spawn_subagent",
        dict(task_name=name, task=task, background=True, **kwargs),
    )


def asynchronous(workspace, server):
    release, entered = threading.Event(), threading.Event()
    receipts, children = [], []

    def respond(body):
        text = last_user(body)
        if text == "Check the first file.":
            children.append(body)
            entered.set()
            assert release.wait(timeout=8), "The caller blocked behind the worker."
            return chat("First expert's result: ID-740")
        if text == "Check the second file.":
            children.append(body)
            return chat("Second expert's result")
        if body["messages"][-1]["role"] == "tool":
            receipts.append(body)
            return chat("Foreground reply")
        if text == "Delegate and move on.":
            return tool_reply(
                dispatch("first", "Check the first file.", brief="Keep FORMAT-81."),
                dispatch("second", "Check the second file."),
            )
        if text == "Ask now.":
            return tool_reply(
                ("peek", "read_subagent", dict(task_name="first")),
                (
                    "duplicate",
                    "followup_subagent",
                    dict(task_name="second", task="Duplicate."),
                ),
            )
        if text == "Read inbox.":
            return tool_reply(("read", "read_subagent", dict(task_name="first")))
        raise AssertionError(text)

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=2))
    try:
        row = workspace.ask("Delegate and move on.")
        assert "read_subagent" in tools(server.requests[0]), (
            "missing background task mailbox"
        )
        assert row["text"] == "Foreground reply" and row["turnUsage"]["input"] == 224
        assert entered.wait(2)
        assert not server.errors, server.errors
        for name in ("first", "second"):
            receipt = result(receipts[0], name)
            assert (
                receipt["background"] and receipt["job_id"] and "answer" not in receipt
            )
        first = wait_for(workspace, "first", {"working"})
        second = wait_for(workspace, "second", {"queued"})
        assert not workspace.state["running"]
        assert not workspace.invoke("updateToolAccess", "chat-only")
        assert not workspace.invoke("cancelExpert", False, "first", second["job_id"])
        workspace.ask("Ask now.")
        assert result(receipts[1], "peek")["job_id"] == first["job_id"]
        assert "error" in result(receipts[1], "duplicate")
        assert len(children) == 1
        assert "Delegate and move on." in str(children[0])
        assert "Check the second file." not in str(children[0])
        assert not tools(children[0]).intersection(
            {"run_command", "spawn_subagent", "fetch_url"}
        )
        release.set()
        assert "ID-740" in wait_for(workspace, "first", {"succeeded"})["answer"]
        wait_for(workspace, "second", {"succeeded"})
        assert "Ask now." not in str(children[-1])
        assert len(workspace.rows) == 4
        workspace.reopen()
        assert record(workspace, "first")["status"] == "succeeded"
        workspace.ask("Read inbox.")
        assert "ID-740" in result(receipts[2], "read")["answer"]
        assert len(server.requests) == 8
        assert workspace.state["contextUsage"]["sessionTotals"]["requests"] == 8
    finally:
        release.set()
        workspace.close()


def cancellation(workspace, server):
    first, opened, release = threading.Event(), threading.Event(), threading.Event()
    waiting = []

    def respond(body):
        text = last_user(body)
        if text in {"Alpha.", "Beta."}:
            waiting.append(text)
            (first if text == "Alpha." else opened).set()
            release.wait(timeout=8)
            return chat("Late cancelled result")
        if body["messages"][-1]["role"] == "tool":
            return chat("Dispatched.")
        if text == "Start two.":
            return tool_reply(dispatch("alpha", "Alpha."), dispatch("beta", "Beta."))
        if text == "Side.":
            return tool_reply(dispatch("alpha", "Side expert."))
        assert text == "Side expert."
        return chat("Independent side result.")

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=2))
    try:
        workspace.ask("Start two.")
        assert first.wait(2)
        alpha = wait_for(workspace, "alpha", {"working"})
        beta = wait_for(workspace, "beta", {"queued"})
        assert workspace.invoke("createSideChat")
        workspace.ask("Side.", side=True)
        side = wait_for(workspace, "alpha", {"succeeded"}, side=True)
        assert side["job_id"] != alpha["job_id"]
        assert record(workspace, "alpha")["active"]
        assert not workspace.invoke("cancelExpert", True, "alpha", alpha["job_id"])
        assert workspace.invoke("cancelExpert", False, "alpha", alpha["job_id"])
        wait_for(workspace, "alpha", {"cancelled"})
        assert opened.wait(2)
        wait_for(workspace, "beta", {"working"})
        workspace.reopen(crash=True)
        release.set()
        assert record(workspace, "alpha")["status"] == "cancelled"
        restored = record(workspace, "beta")
        assert restored["status"] == "interrupted" and not restored["active"]
        assert restored["job_id"] == beta["job_id"]
        assert record(workspace, "alpha", side=True)["status"] == "succeeded"
        assert waiting == ["Alpha.", "Beta."]
        assert workspace.invoke("updateToolAccess", "chat-only")
    finally:
        release.set()
        workspace.close()


def one_shot(workspace, server):
    release = threading.Event()

    def respond(body):
        if last_user(body) == "Keep working.":
            assert release.wait(timeout=8)
            return chat("Terminal expert result.")
        if body["messages"][-1]["role"] != "tool":
            return tool_reply(dispatch("terminal", "Keep working."))
        return chat("Parent printed first.")

    server.respond = respond
    workspace.create(dict(model="fixture"))
    workspace.close()
    args = [
        workspace.cli,
        "run",
        "--project",
        str(workspace.book),
        "--data-dir",
        str(workspace.root / "home"),
        "--prompt",
        "Send to background.",
    ]
    with subprocess.Popen(
        args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    ) as run:
        try:
            assert run.stdout.readline().strip() == "Parent printed first."
        finally:
            release.set()
        _, diagnostics = run.communicate(timeout=10)
        assert run.returncode == 0, diagnostics
        assert "Terminal expert result." in diagnostics, diagnostics
    workspace.open()
    try:
        assert record(workspace, "terminal")["status"] == "succeeded"
    finally:
        workspace.close()


def main():
    with (
        tempfile.TemporaryDirectory() as directory,
        ThreadingHTTPServer(("127.0.0.1", 0), Model) as server,
    ):
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for scenario in (
                one_shot,
                cancellation,
                asynchronous,
            ):
                server.requests, server.errors = [], []
                workspace = Workspace(
                    sys.argv[1], server, Path(directory) / scenario.__name__
                )
                scenario(workspace, server)
                if server.errors:
                    raise server.errors[0]
                print(scenario.__name__, "passed", len(server.requests), "requests")
        finally:
            server.shutdown()


if __name__ == "__main__":
    main()
