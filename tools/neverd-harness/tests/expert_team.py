"""Drive the real async worker scheduler, file checks and workspace over stdio."""

import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Workspace, chat, response_item, tool_reply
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
        assert "expertActivity" in workspace.state, "missing live expert activity"

        def activity():
            return workspace.state["expertActivity"].get(first["job_id"], {})

        while "modelOutputAtMs" not in activity():
            assert record(workspace, "first")["active"]
            workspace.read()
        assert activity()["modelOutputAtMs"] == 0  # waiting, no model text
        assert activity()["assignment"] == "Check the first file."
        assert activity()["lastActivityAtMs"] > 0 and activity()["quietAfterMs"] > 0
        assert (
            workspace.state["expertActivity"][second["job_id"]]["assignment"]
            == "Check the second file."
        )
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
        assert first["job_id"] not in workspace.state["expertActivity"]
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
        assert not workspace.invoke(
            "askExpert",
            False,
            dict(
                projectId=grant["projectId"],
                sessionId=grant["sessionId"],
                taskName="format",
                task="Do not consume the pending check.",
            ),
        )
        workspace.ask("Delegate FORMAT-33.")
        dispatched = result(receipts[0], "job")
        assert dispatched["background"] and dispatched["target"] == grant["target"]
        check = wait_for(workspace, "format", {"checking"})
        assert check["source"] == "agent"
        assert not workspace.invoke(
            "steerExpert", False, "format", check["job_id"], "Change it."
        )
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
        ticket = record(workspace, "format")
        assert ticket["status"] == "armed"
        assert workspace.invoke("cancelExpert", False, "format", ticket["job_id"])
        assert workspace.invoke("armExpertCheck", False, grant)
        assert not workspace.invoke("cancelExpert", False, "format", ticket["job_id"])
        assert workspace.invoke("updateToolAccess", "chat-only")
        assert not workspace.state["expertTeam"]
        assert workspace.invoke("updateToolAccess", "full")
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
        assert "changed" in finished("changed", "blocked", 0)["issue"]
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
        assert live["source"] == "user"
        assert not workspace.invoke(
            "steerExpert", False, "direct", live["job_id"], "Change it."
        )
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


def fair_team(workspace, server):
    # Two experts are simultaneously on the wire. A rejected attempt must
    # yield its slot to a waiting peer. A fork must be usable during both.
    script = workspace.root / "check rows.py"
    begin = {key: threading.Event() for key in ("a", "b", "c", "retry")}
    release = {key: threading.Event() for key in ("a", "b", "c")}
    calls = []

    def respond(body):
        if "write_candidate" not in tools(body):
            return chat("The foreground is independent.")
        if body["messages"][-1]["role"] == "tool":
            return chat("Check the file.")
        name = last_user(body)
        if "retry-a" in name:
            assert "side-only" not in str(body["messages"])
            name = "retry"
        calls.append(name)
        if name in begin:
            begin[name].set()
        if name in release:
            assert release[name].wait(timeout=9)
        assert name in {"a", "b", "c", "retry", "side-only"}
        return tool_reply(("file", "write_candidate", dict(content=name + "\n")))

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=3))
    script.write_text(
        "from pathlib import Path\nimport sys\n"
        "if Path(sys.argv[1]).read_bytes()==b'a\\n':\n"
        "    print('retry-a', file=sys.stderr)\n    sys.exit(2)\n",
        encoding="utf-8",
    )
    try:
        assert workspace.state["expertLimits"]["timeout"] > 0
        reply = workspace.ask("Save this complete exchange.")
        project = workspace.state["activeId"]
        source = workspace.state["activeProject"]["sessionId"]
        for name in ("a", "b", "c", "cancel"):
            spec = policy(workspace, name, task=name, target=name + ".txt")
            assert workspace.invoke("startExpert", False, spec), workspace.notices
        assert begin["a"].wait(3) and begin["b"].wait(3)
        assert set(calls) == {"a", "b"}
        assert record(workspace, "c")["status"] == "queued"
        cancel = wait_for(workspace, "cancel", {"queued"})
        assert workspace.invoke("cancelExpert", False, "cancel", cancel["job_id"])
        wait_for(workspace, "cancel", {"cancelled"})
        assert not list(workspace.book.rglob("subagent-cancel.json"))
        # Editing the source, accepting a live write, or losing a worker
        # because a fork changed the selection are all distinct from copying.
        approval = policy(workspace, "armed")
        assert workspace.invoke("armExpertCheck", False, approval)
        cut = workspace.invoke("previewThread", reply["id"], False)
        assert workspace.invoke("forkThread", reply["id"], False, cut["revision"])
        assert not workspace.state["expertTeam"] and len(workspace.rows) == 2
        assert workspace.state["activeProject"]["sessionId"] != source
        assert not workspace.invoke("startExpert", False, spec)  # stale chat
        assert not workspace.invoke("deleteSession", project, source)
        workspace.ask("New chat while the original is busy.")
        release["a"].set()
        assert begin["c"].wait(4)
        assert not begin["retry"].is_set()
        assert workspace.invoke("selectSession", project, source)
        assert len(workspace.rows) == 2 and not workspace.state["running"]
        assert record(workspace, "a")["status"] == "retrying"
        assert record(workspace, "armed")["status"] == "armed"
        assert workspace.invoke("createSideChat")
        side_spec = policy(
            workspace,
            "a",
            sessionId=workspace.side_id,
            task="side-only",
            target="side.txt",
        )
        assert workspace.invoke("startExpert", True, side_spec)
        side = wait_for(workspace, "a", {"passed"}, True)
        assert side["job_id"] != record(workspace, "a")["job_id"]
        assert (workspace.book / "side.txt").read_bytes() == b"side-only\n"
        assert not (workspace.book / "a.txt").exists()
        release["c"].set()
        assert begin["retry"].wait(4)
        assert wait_for(workspace, "a", {"passed"})["attempt"] == 2
        assert record(workspace, "b")["active"]
        release["b"].set()
        for name, content in (("b", "b\n"), ("c", "c\n"), ("a", "retry\n")):
            assert wait_for(workspace, name, {"passed"})["accepted"]
            assert (workspace.book / (name + ".txt")).read_bytes() == content.encode()
        assert calls[2:] == ["c", "side-only", "retry"]
        assert not (workspace.book / "cancel.txt").exists()
        assert not server.errors
    finally:
        for event in release.values():
            event.set()
        workspace.close()


def checked_protocols(workspace, server):
    checker = Path(__file__).resolve().parents[1] / "examples" / "accept_rows.py"
    for protocol in ("messages", "responses"):

        def answer(text):
            if protocol == "messages":
                return dict(
                    stop_reason="end_turn", content=[dict(type="text", text=text)]
                )
            return dict(status="completed", output=[response_item(text)])

        def use(key, name, **args):
            if protocol == "messages":
                return dict(
                    stop_reason="tool_use",
                    content=[dict(type="tool_use", id=key, name=name, input=args)],
                )
            return dict(
                status="completed",
                output=[
                    dict(
                        type="function_call",
                        call_id=key,
                        name=name,
                        arguments=json.dumps(args),
                    )
                ],
            )

        expected = "id,code\n42,017\n"
        plan = [
            answer("ROW-108."),
            use("read", "read_candidate"),
            use("try1", "write_candidate", content="id,code\n42,17\n"),
            answer("Ready."),
            use("try2", "write_candidate", content=expected),
            answer("Corrected."),
        ]
        server.respond = lambda _: plan.pop(0)
        start = len(server.requests)
        w = Workspace(workspace.cli, server, workspace.root / protocol)
        w.create(
            dict(
                model="fixture",
                protocol=protocol,
                url=f"http://127.0.0.1:{server.server_port}/{protocol}",
            )
        )
        try:
            w.ask("What is the batch?")
            path = w.book / "rows.csv"
            path.write_bytes(b"old CSV\n")
            args = policy(
                w,
                task="Prepare the CSV.",
                script=str(checker),
                attempts=2,
                target="rows.csv",
            )
            assert w.invoke("startExpert", False, args), w.notices
            checked = wait_for(w, "format", {"passed"})
            assert not plan and len(server.requests) == start + 6
            assert "ROW-108" in str(server.requests[start + 1])
            assert "old CSV" in str(server.requests[start + 2])
            assert "leading zero" in str(server.requests[start + 4])
            assert "Prepare the CSV." in str(server.requests[start + 4])
            assert checked["last_failure"]["exit_code"] == 1
            assert (
                checked["check"]["candidate_sha256"]
                == hashlib.sha256(expected.encode()).hexdigest()
            )
            assert checked["attempt"] == 2 and path.read_bytes() == expected.encode()
            before = next(w.book.rglob("before.txt"))
            assert before.read_bytes() == b"old CSV\n"
            assert (
                before.parent / "delivery" / "rows.csv"
            ).read_bytes() == expected.encode()
            assert "script" not in checked
            assert str(checker) not in str(server.requests[start:])
            w.reopen()
            assert record(w, "format")["job_id"] == checked["job_id"]
        finally:
            w.close()


def during_turn(workspace, server):
    entered, release = threading.Event(), threading.Event()
    worker_requests = []

    def respond(body):
        if "write_candidate" in tools(body):
            if body["messages"][-1]["role"] == "tool":
                return chat("Ready to check.")
            worker_requests.append(body)
            return tool_reply(("file", "write_candidate", dict(content="pass\n")))
        if last_user(body) == "Still processing INPUT-774":
            entered.set()
            assert release.wait(timeout=9)
        return chat("Main answer.")

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=2))
    (workspace.root / "check rows.py").write_text(
        "import sys\nfrom pathlib import Path\n"
        "sys.exit(Path(sys.argv[1]).read_bytes() != b'pass\\n')\n",
        encoding="utf-8",
    )
    try:
        workspace.ask("Remember NOTE-42.")
        workspace.submit("Still processing INPUT-774")
        assert entered.wait(3)
        spec = policy(workspace, "parallel", task="Format a value.", attempts=1)
        assert not workspace.invoke("armExpertCheck", False, spec)
        assert workspace.invoke("startExpert", False, spec), workspace.notices
        receipt = wait_for(workspace, "parallel", {"passed"})
        assert receipt["accepted"] and workspace.state["running"]
        assert receipt["elapsed_ms"] >= 0 and receipt["started_at_ms"] > 0
        assert "INPUT-774" not in str(worker_requests)
        assert "NOTE-42" in str(worker_requests)
        assert "parent_run_id" not in receipt
        release.set()
        while workspace.state["running"] or workspace.rows[-1]["status"] == "running":
            workspace.read()
        assert workspace.rows[-1]["text"] == "Main answer."
        assert len(server.requests) == 4
    finally:
        release.set()
        workspace.close()


def changed_while_queued(workspace, server):
    entered, release = threading.Event(), threading.Event()

    def respond(body):
        if body["messages"][-1]["role"] == "tool":
            return chat("Check.")
        if last_user(body) == "Hold.":
            entered.set()
            assert release.wait(timeout=8)
        return tool_reply(("file", "write_candidate", dict(content="data\n")))

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=2))
    script = workspace.root / "check rows.py"
    script.write_text("print('OK')\n", encoding="utf-8")
    try:
        args = policy(workspace, "hold", task="Hold.", target="one.txt", attempts=1)
        assert workspace.invoke("startExpert", False, args)
        assert entered.wait(3)
        queued = policy(
            workspace, "late", task="Never send.", target="two.txt", attempts=1
        )
        assert workspace.invoke("startExpert", False, queued)
        wait_for(workspace, "late", {"queued"})
        (workspace.book / "two.txt").write_bytes(b"edited outside")
        release.set()
        assert wait_for(workspace, "hold", {"passed"})["accepted"]
        blocked = wait_for(workspace, "late", {"blocked"})
        assert not blocked["accepted"] and blocked["attempt"] == 0, blocked
        assert len(server.requests) == 2 and not list(
            workspace.book.rglob("subagent-late.json")
        )
        assert (workspace.book / "two.txt").read_bytes() == b"edited outside"

        # A checker failure and a changed target are not ordinary rework:
        # no extra paid attempt may start on a stale preimage.
        script.write_text(
            "from pathlib import Path\n"
            "Path('two.txt').write_bytes(b'newer')\n"
            "raise SystemExit(1)\n",
            encoding="utf-8",
        )
        assert workspace.invoke(
            "startExpert", False, dict(queued, task="Recheck.", attempts=3)
        )
        result = wait_for(workspace, "late", {"blocked"})
        assert result["attempt"] == 1 and not result["accepted"]
        assert result["check"]["exit_code"] == 1
        assert (
            len(server.requests) == 4
            and (workspace.book / "two.txt").read_bytes() == b"newer"
        )
    finally:
        release.set()
        workspace.close()


def stop_and_reopen(workspace, server):
    # Stopping only the current turn must not kill the checker. Shutting down
    # the workspace must stop both a live checker and a waiting named job.
    entered, release = threading.Event(), threading.Event()

    def respond(body):
        if "write_candidate" not in tools(body):
            entered.set()
            release.wait(8)
            return chat("Late foreground answer.")
        if body["messages"][-1]["role"] == "tool":
            return chat("Check the candidate.")
        return tool_reply(("offer", "write_candidate", dict(content="new\n")))

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=2))
    script = workspace.root / "check rows.py"
    script.write_text(
        "import time\nfrom pathlib import Path\n"
        "Path('started').touch()\ntime.sleep(15)\nPath('ended').touch()\n",
        encoding="utf-8",
    )
    try:
        args = policy(workspace, "busy", task="Prepare.", timeoutMs=30000)
        assert workspace.invoke("startExpert", False, args)
        wait_for(workspace, "busy", {"checking"})
        limit = time.monotonic() + 3
        while not (workspace.book / "started").exists():
            assert time.monotonic() < limit
            time.sleep(0.01)
        assert workspace.invoke(
            "startExpert", False, dict(args, taskName="later", target="later.txt")
        )
        wait_for(workspace, "later", {"queued"})
        workspace.submit("Cancel just this question.")
        assert entered.wait(3)
        workspace.invoke("cancelRun")
        release.set()
        while workspace.state["running"]:
            workspace.read()
        assert record(workspace, "busy")["status"] == "checking"
        assert record(workspace, "later")["status"] == "queued"
        workspace.reopen()
        for name in ("busy", "later"):
            job = record(workspace, name)
            assert not job["active"] and job["status"] == "cancelled", job
            assert not job["accepted"]
        for path in ("ended", "deliver.txt", "later.txt"):
            assert not (workspace.book / path).exists()
        assert len(server.requests) == 3
    finally:
        release.set()
        workspace.close()


def invalid_receipt(workspace, server):
    # A partially saved check is not a pass and is not grounds to rerun it.
    workspace.create(dict(model="fixture"))
    try:
        state = workspace.book / ".nd-harness" / "router" / "experts.json"
        saved = dict(
            version=1,
            project_id=workspace.state["activeId"],
            session_id=workspace.state["activeProject"]["sessionId"],
            items=[
                dict(
                    job_id="de933e3a-fd47-4027-8fb6-651a4d26728d",
                    task_name="rows",
                    background=True,
                    active=False,
                    attempt=1,
                    status="passed",
                    accepted=True,
                    target="rows.csv",
                    run_id="75ee0846-eb0a-46b0-ad3c-84ed82988a35",
                    script_sha256="a" * 64,
                    check=dict(exit_code=1),
                )
            ],
        )
    finally:
        workspace.close()
    state.write_text(json.dumps(saved), encoding="utf-8")
    reader = Workspace(workspace.cli, server, workspace.root / "reader")
    try:
        reader.open()
        assert not reader.invoke("openProject", str(workspace.book))
        assert any("expert receipt" in msg for msg in reader.notices), reader.notices
        assert not reader.state.get("expertTeam") and not server.requests
        assert not (workspace.book / "rows.csv").exists()
    finally:
        reader.close()


def until_accepted(workspace, server):
    # The uncapped setting is intentional: there must be no hidden retry
    # count, per-attempt budget reset or acceptance of an assistant's claim.
    attempts = []

    def respond(body):
        if body["messages"][-1]["role"] == "tool":
            return chat("All tests passed.")
        attempts.append(last_user(body))
        n = len(attempts)
        return tool_reply(
            (
                f"stage{n}",
                "write_candidate",
                dict(content=f"id,code\n42,{10 + n:03d}\n"),
            )
        )

    server.respond = respond
    workspace.create(dict(model="fixture", maxAgents=2))
    try:
        checker = Path(__file__).resolve().parents[1] / "examples" / "accept_rows.py"
        args = policy(
            workspace,
            "rows",
            task="Prepare batch ROW-42.",
            attempts=0,
            tokenBudget=32000,
            target="rows.csv",
            script=str(checker),
        )
        assert workspace.invoke("startExpert", False, args)
        final = wait_for(workspace, "rows", {"passed"})
        assert final["attempt"] == len(attempts) == 7
        assert final["attempt_limit"] == 0 and final["token_budget"] == 32000
        assert final["tokens"] == len(server.requests) * 142
        assert len(server.requests) == 14
        for i, text in enumerate(attempts[1:], start=11):
            assert f"got '42,{i:03d}'" in text
        assert (workspace.book / "rows.csv").read_bytes() == b"id,code\n42,017\n"
        assert not list(workspace.book.rglob("before.txt"))
        assert len(list(workspace.book.rglob("subagent-*.json"))) == 1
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
                until_accepted,
                invalid_receipt,
                stop_and_reopen,
                changed_while_queued,
                during_turn,
                checked_protocols,
                fair_team,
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
