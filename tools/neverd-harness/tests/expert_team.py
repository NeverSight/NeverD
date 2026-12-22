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


def policy(w, name="format", **values):
    return dict(
        dict(
            projectId=w.state["activeId"],
            sessionId=w.state["activeProject"]["sessionId"],
            taskName=name,
            script=str(w.root / "check rows.py"),
            target="deliver.txt",
            attempts=5,
            timeoutMs=8000,
            tokenBudget=0,
        ),
        **values,
    )


def verified_delivery(workspace, server):
    rows = ["17\n", "018\n", "017\n"]
    attempts = []
    receipts = []
    released = workspace.book / "release.check"

    def respond(body):
        names = tools(body)
        if "write_candidate" in names:
            assert "read_candidate" in names
            assert not names.intersection(
                {
                    "run_command",
                    "fork_thread",
                    "ask_advisor",
                    "fetch_url",
                    "write_report",
                    "spawn_subagent",
                    "add_analysis_object",
                    "propose_change",
                }
            )
            if body["messages"][-1]["role"] == "tool":
                return chat("I passed everything.")  # Not an acceptance signal.
            attempts.append(body)
            return tool_reply(
                (
                    f"stage{len(attempts)}",
                    "write_candidate",
                    dict(content=rows[len(attempts) - 1]),
                )
            )
        if body["messages"][-1]["role"] == "tool":
            receipts.append(body)
            return chat("Still independent.")
        if last_user(body) == "Delegate FORMAT-33.":
            return tool_reply(
                (
                    "job",
                    "spawn_subagent",
                    dict(
                        task_name="format",
                        task="Format row 42.",
                        brief="I own output-042.",
                    ),
                )
            )
        if last_user(body) == "What is the result?":
            return tool_reply(("result", "read_subagent", dict(task_name="format")))
        assert last_user(body) == "Do other work."
        return chat("Not waiting.")

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=2))
    target = workspace.book / "deliver.txt"
    target.write_bytes(b"original\n")
    script = workspace.root / "check rows.py"
    script.write_text(
        "import sys, time\n"
        "from pathlib import Path\n"
        "path = Path(sys.argv[1])\n"
        "assert path.resolve() != Path('deliver.txt').resolve()\n"
        "data = path.read_bytes()\n"
        "with open('seen.txt','ab') as out: out.write(data)\n"
        "while not Path('release.check').exists(): time.sleep(.01)\n"
        "if data != b'017\\n':\n"
        "    print('FAIL-042: expected 017, got ' + data.decode().strip(),file=sys.stderr)\n"
        "    sys.exit(9)\n"
        "print('OK-042')\n",
        encoding="utf-8",
    )
    try:
        grant = policy(workspace)
        assert workspace.invoke("armExpertCheck", False, grant), workspace.notices
        assert record(workspace, "format")["status"] == "armed"
        assert not workspace.invoke("armExpertCheck", False, grant)
        workspace.ask("Delegate FORMAT-33.")
        dispatched = result(receipts[0], "job")
        assert dispatched["background"] and dispatched["target"] == grant["target"]
        check = wait_for(workspace, "format", {"checking"})
        assert check["attempt"] == 1 and check["job_id"] == dispatched["job_id"]
        assert target.read_bytes() == b"original\n"
        assert workspace.ask("Do other work.")["text"] == "Not waiting."
        released.touch()
        status = wait_for(workspace, "format", {"passed"})
        assert status["attempt"] == 3 and status["job_id"] == dispatched["job_id"]
        assert status["check"]["exit_code"] == 0 and status["accepted"]
        assert "OK-042" in status["check"]["stdout"]
        assert "018" in status["last_failure"]["stderr"]
        assert (workspace.book / "seen.txt").read_bytes() == b"17\n018\n017\n"
        assert target.read_bytes() == b"017\n"
        assert len(attempts) == 3
        for i, request in enumerate(attempts):
            wire = str(request["messages"])
            assert wire.count("I own output-042.") == 1
            assert "Format row 42." in wire and "FORMAT-33" in wire
            assert "Do other work." not in wire
            if i:
                assert "FAIL-042: expected 017, got " + rows[i - 1].strip() in wire
                assert "I passed everything." in wire
        assert len(list(workspace.book.rglob("subagent-*.json"))) == 1
        assert str(script) not in str(server.requests)
        assert not any("I passed" in r["text"] for r in workspace.rows)
        assert len(workspace.rows) == 4
        workspace.reopen()
        assert record(workspace, "format")["accepted"]
        workspace.ask("What is the result?")
        receipt = result(receipts[1], "result")
        assert receipt["status"] == "passed" and receipt["attempt"] == 3
        assert len(server.requests) == 11
    finally:
        released.touch()
        workspace.close()


def guarded_delivery(workspace, server):
    workspace.create(dict(model="fixture", maxAgents=2))
    script = workspace.root / "check rows.py"
    target = workspace.book / "deliver.txt"
    original = b"original\n"
    target.write_bytes(original)
    script.write_text("print('never')\n", encoding="utf-8")

    def respond(body):
        if "write_candidate" in tools(body):
            if body["messages"][-1]["role"] == "tool":
                return chat("No further changes.")
            if last_user(body) == "Skip the file.":
                return chat("It passed, trust me.")
            return tool_reply(("offer", "write_candidate", dict(content="next\n")))
        if body["messages"][-1]["role"] == "tool":
            return chat("Parent finished.")
        name = last_user(body)
        return tool_reply(
            dispatch(name, "Skip the file." if name == "empty" else "Try.")
        )

    server.respond = respond

    def start(name, code, **limits):
        script.write_text(
            "from pathlib import Path\nimport sys, time\n" + code, encoding="utf-8"
        )
        settings = policy(workspace, name, **limits)
        assert workspace.invoke("armExpertCheck", False, settings), workspace.notices
        workspace.ask(name)

    def finished(name, status, attempts=1):
        job = wait_for(workspace, name, {status})
        assert not job["active"] and job["attempt"] == attempts
        assert not job["accepted"] and target.read_bytes() == original
        return job

    try:
        for override in (
            dict(taskName="../test"),
            dict(script="relative.py"),
            dict(target="../no.txt"),
            dict(target=".nd-harness/project.json"),
            dict(target=".git/config"),
            dict(target=target.as_posix()),
            dict(attempts=-1),
            dict(timeoutMs=0),
            dict(tokenBudget=-1),
            dict(sessionId="wrong-chat"),
            dict(projectId="wrong-project"),
        ):
            assert not workspace.invoke(
                "armExpertCheck", False, policy(workspace, **override)
            )
        assert not workspace.state["expertTeam"]
        grant = policy(workspace)
        assert workspace.invoke("armExpertCheck", False, grant)
        workspace.reopen()
        assert not workspace.state["expertTeam"]  # no grant survives restart
        assert workspace.invoke("updateToolAccess", "read-only")
        assert not workspace.invoke("armExpertCheck", False, grant)
        assert workspace.invoke("updateToolAccess", "full")
        start("exhaust", "print('x' * 90000)\nsys.exit(3)\n", attempts=2)
        exhausted = finished("exhaust", "exhausted", 2)
        assert exhausted["check"]["exit_code"] == 3 and exhausted["check"]["truncated"]
        assert len(exhausted["check"]["stdout"]) < 90000
        start("empty", "Path('false-pass').touch()\n", attempts=1)
        assert finished("empty", "exhausted")["check"]["missing_candidate"]
        assert not (workspace.book / "false-pass").exists()
        start("tamper", "Path(sys.argv[1]).write_bytes(b'changed')\n")
        assert "changed" in finished("tamper", "blocked")["issue"]
        start("timed", "time.sleep(30)\n", timeoutMs=250)
        assert "timed out" in finished("timed", "blocked")["issue"]
        start("stop", "Path('launched').touch()\ntime.sleep(30)\n")
        live = wait_for(workspace, "stop", {"checking"})
        assert workspace.invoke("cancelExpert", False, "stop", live["job_id"])
        finished("stop", "cancelled")
        start("limited", "Path('bad').touch()\n", tokenBudget=1)
        finished("limited", "exhausted")
        assert not (workspace.book / "bad").exists()
        grant = policy(workspace, "changed")
        assert workspace.invoke("armExpertCheck", False, grant)
        script.write_text(
            "from pathlib import Path\nPath('bad').touch()\n", encoding="utf-8"
        )
        workspace.ask("changed")
        assert "changed" in finished("changed", "blocked")["issue"]
        assert not (workspace.book / "bad").exists()
        start("edit", "Path('deliver.txt').write_bytes(b'newer local edit')\n")
        edited = wait_for(workspace, "edit", {"blocked"})
        assert not edited["accepted"] and target.read_bytes() == b"newer local edit"
        workspace.reopen()
        assert record(workspace, "stop")["status"] == "cancelled"
        assert record(workspace, "edit")["status"] == "blocked"
    finally:
        workspace.close()


def direct(workspace, server):
    # A direct assignment needs no intermediate decision by a parent model.
    answers = ["first\n", "second\n", "wrong\n"]
    workers = []
    release = threading.Event()

    def respond(body):
        if "write_candidate" not in tools(body):
            return chat("Main remains free.")
        if body["messages"][-1]["role"] == "tool":
            return chat("Check this revision.")
        workers.append(body)
        if len(workers) == 1:
            assert release.wait(8)
        return tool_reply(
            ("offer", "write_candidate", dict(content=answers[len(workers) - 1]))
        )

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=2))
    script = workspace.root / "check rows.py"
    script.write_text(
        "import sys\nfrom pathlib import Path\n"
        "sys.exit(0 if Path(sys.argv[1]).read_bytes() in (b'first\\n',b'second\\n') else 1)\n",
        encoding="utf-8",
    )
    try:
        workspace.ask("Remember NOTE-39.")
        workspace.invoke("setDraft", "Keep draft")
        args = policy(workspace, "direct", task="Prepare first.", attempts=0)
        assert workspace.invoke("startExpert", False, args), workspace.notices
        live = wait_for(workspace, "direct", {"working"})
        assert (
            not workspace.state["running"] and workspace.state["draft"] == "Keep draft"
        )
        assert not workspace.invoke("startExpert", False, args)
        workspace.ask("A later message.")
        release.set()
        ok = wait_for(workspace, "direct", {"passed"})
        assert ok["job_id"] == live["job_id"]
        assert len(workspace.rows) == 4 and len(server.requests) == 4
        assert "NOTE-39" in str(workers[0]["messages"])
        assert "A later message" not in str(workers[0]["messages"])
        assert (workspace.book / "deliver.txt").read_bytes() == b"first\n"
    finally:
        release.set()
        workspace.close()
    base = [
        workspace.cli,
        "run",
        "--project",
        str(workspace.book),
        "--data-dir",
        str(workspace.root / "home"),
    ]
    direct_args = [
        "--expert",
        "direct",
        "--check-script",
        str(script),
        "--deliver",
        "deliver.txt",
    ]
    for invalid in (
        ["--attempts", "0"],
        ["--expert", "direct"],
        [*direct_args, "--expert-tokens", "-1"],
        [*direct_args, "--attempts", "not-a-number"],
        [*direct_args, "--object", "other"],
        [*direct_args, "--output-schema", "test.json"],
    ):
        run = subprocess.run(
            [*base, "--prompt", "Never dispatch", *invalid],
            capture_output=True,
            timeout=8,
        )
        assert run.returncode == 2, (run.returncode, run.stderr)
    for attempt, code in (("Prepare second.", 0), ("Give a bad example.", 1)):
        run = subprocess.run(
            [
                *base,
                "--prompt",
                attempt,
                *direct_args,
                "--attempts",
                "1",
                "--check-timeout-ms",
                "8000",
            ],
            capture_output=True,
            text=True,
            timeout=16,
        )
        assert run.returncode == code, (run.returncode, run.stderr)
        receipt = json.loads(run.stdout)
        assert receipt["accepted"] == (code == 0)
        assert receipt["timeout_ms"] == 8000
        assert receipt["task_name"] == "direct"
        assert "Prepare first." in str(workers[-1]["messages"])
        assert "A later message" not in str(workers[-1]["messages"])
        assert last_user(workers[-1]) == attempt
        assert (workspace.book / "deliver.txt").read_bytes() == b"second\n"
    assert len(server.requests) == 8 and len(workers) == 3


def main():
    with (
        tempfile.TemporaryDirectory() as directory,
        ThreadingHTTPServer(("127.0.0.1", 0), Model) as server,
    ):
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for scenario in (
                direct,
                guarded_delivery,
                verified_delivery,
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
