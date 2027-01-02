"""Real workspace and CLI, deterministic local experts. No external providers."""

from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ChatReplay import Workspace, chat, tool_reply
from expert_team import Model, dispatch, last_user, record, wait_for
from subagent_threads import result, tools


def question(w, name, text, side=False, **options):
    return dict(
        projectId=w.state["activeId"],
        sessionId=w.side_id if side else w.state["activeProject"]["sessionId"],
        taskName=name,
        task=text,
        **options,
    )


def run(w, *args, code=0):
    p = subprocess.run(
        [w.cli, "run", "--project", str(w.book), "--data-dir", str(w.root / "home"), *args],
        capture_output=True,
        text=True,
        encoding="utf-8",
        timeout=20,
    )
    assert p.returncode == code, (args, p.returncode, p.stdout[-500:], p.stderr)
    if not code:
        return json.loads(p.stdout)


def ask_and_resume(w, server):
    long_reply = "data-017\n" * 720 + "最后一行"
    server.respond = lambda body: chat(
        long_reply if last_user(body) == "Inspect one." else "Noted."
    )
    w.create(dict(model="fixture", maxAgents=2))
    try:
        w.ask("Remember ALPHA-731.")
        w.invoke("setDraft", "My draft")
        assert w.invoke(
            "askExpert",
            False,
            question(w, "review", "Inspect one.", tokenBudget=64000, timeLimitSeconds=60),
        ), w.notices
        row = wait_for(w, "review", {"succeeded"})
        assert row["source"] == "user" and row["assignment"] == "Inspect one."
        assert row["token_budget"] == 64000 and row["time_limit_seconds"] == 60
        assert "accepted" not in row and "target" not in row and row["truncated"]
        assert row["answer"] and long_reply.startswith(row["answer"])
        assert w.invoke("expertAnswer", False, "review", row["job_id"]) == long_reply
        assert not w.invoke("expertAnswer", False, "review", "stale")
        assert w.state["draft"] == "My draft" and len(w.rows) == 2
        assert len(server.requests) == 2
        child = server.requests[-1]
        assert "ALPHA-731" in str(child) and "My draft" not in str(child)
        assert tools(child).isdisjoint({"run_command", "spawn_subagent", "write_candidate"})
        w.ask("Later note BETA-824.")
        w.reopen()
        assert w.invoke("expertAnswer", False, "review", row["job_id"]) == long_reply
        assert w.invoke("createSideChat")
        assert not w.invoke("expertAnswer", True, "review", row["job_id"])
        assert w.invoke("askExpert", True, question(w, "review", "Side task.", side=True))
        side = wait_for(w, "review", {"succeeded"}, side=True)
        assert side["job_id"] != row["job_id"] and side["answer"] == "Noted."
        assert "data-017" not in str(server.requests[-1])
    finally:
        w.close()
    count = len(server.requests)
    assert run(w, "--read-expert", "review")["answer"] == long_reply
    assert run(w, "--list-experts")[0]["job_id"] == row["job_id"]
    # Do not replace the saved turn with a similarly named or edited one.
    path = w.book / ".nd-harness" / "router" / "subagent-review.json"
    original = path.read_bytes()
    saved = json.loads(original)
    saved["groups"][-1]["answer"] = long_reply + "UNRELATED"
    path.write_text(json.dumps(saved), encoding="utf-8")
    run(w, "--read-expert", "review", code=1)
    path.write_bytes(original)
    assert len(server.requests) == count
    follow = run(
        w,
        "--ask-expert",
        "review",
        "--prompt",
        "Report two.",
        "--expert-tokens",
        "64000",
        "--expert-seconds",
        "60",
    )
    assert follow["status"] == "succeeded" and "accepted" not in follow
    assert follow["job_id"] != row["job_id"] and follow["answer"] == "Noted."
    assert "data-017" in str(server.requests[-1]) and "BETA-824" not in str(server.requests[-1])
    assert len(server.requests) == count + 1
    w.open()
    try:
        assert not w.invoke("expertAnswer", False, "review", row["job_id"])
        assert record(w, "review")["job_id"] == follow["job_id"]
    finally:
        w.close()


def invalid_requests(w, server):
    w.create(dict(model="fixture", maxAgents=2))
    try:
        spec = question(w, "notes", "Analyze.")
        for fields in (
            dict(taskName=""),
            dict(taskName="../other"),
            dict(task=" "),
            dict(sessionId="other"),
            dict(projectId="other"),
            dict(script="/invalid"),
            dict(target="never"),
            dict(attempts=1),
            dict(timeoutMs=10),
            dict(tokenBudget=-1),
            dict(tokenBudget=1.5),
            dict(tokenBudget="10"),
            dict(timeLimitSeconds=-1),
            dict(timeLimitSeconds=1.5),
        ):
            assert not w.invoke("askExpert", False, spec | fields), fields
        assert not w.invoke("startExpert", False, spec)  # not an implicit mode switch
        assert not w.invoke("armExpertCheck", False, spec)
        assert w.invoke("updateToolAccess", "read-only")
        assert not w.invoke("askExpert", False, spec)
        assert not w.state["expertTeam"] and not server.requests
        assert w.invoke("updateToolAccess", "full")
    finally:
        w.close()
    for options in (
        ["--expert", "named"],
        ["--expert-seconds", "1"],
        ["--ask-expert", "n", "--check-script", "no"],
        ["--ask-expert", "n", "--attempts", "1"],
        ["--ask-expert", "n", "--deliver", "no"],
        ["--ask-expert", "n", "--expert-tokens", "-2"],
        ["--ask-expert", "n", "--expert-seconds", "-2"],
        ["--ask-expert", "n", "--expert", "name"],
        ["--read-expert", "n"],
        ["--list-experts"],
    ):
        run(w, "--prompt", "Not dispatched.", *options, code=2)
    run(w, "--read-expert", "absent", code=1)
    assert not server.requests


def targeted_updates(w, server):
    entered, release = threading.Event(), threading.Event()
    requests = []

    def respond(body):
        users = [m["content"] for m in body["messages"] if m["role"] == "user"]
        requests.append(users)
        if users == ["Start A."]:
            entered.set()
            release.wait(15)
            return chat("Discard this late answer.")
        return chat("Revised " + users[-1])

    server.respond = respond
    w.create(dict(model="fixture", maxAgents=2))
    try:
        for name in ("a", "b"):
            assert w.invoke("askExpert", False, question(w, name, f"Start {name.upper()}."))
        assert entered.wait(5)
        a = wait_for(w, "a", {"working"})["job_id"]
        b = wait_for(w, "b", {"queued"})["job_id"]
        for side, name, job, text in (
            (False, "a", b, "Wrong receipt."),
            (False, "a", a, "  "),
            (True, "a", a, "Wrong chat."),
            (False, "b", b, "X" * (w.state["expertLimits"]["questionLength"] + 1)),
        ):
            assert not w.invoke("steerExpert", side, name, job, text)
        for text in ("First B.", "Second B."):
            assert w.invoke("steerExpert", False, "b", b, text)
        live = w.state["expertActivity"]
        assert live[b]["canSteer"] and live[b]["pendingUpdates"] == 2
        assert live[a]["canSteer"] and live[a]["pendingUpdates"] == 0
        assert len(requests) == 1
        assert w.invoke("steerExpert", False, "a", a, "Only A.")
        for name, count, text in (("a", 1, "Only A."), ("b", 2, "Second B.")):
            row = wait_for(w, name, {"succeeded"})
            assert row["updates_applied"] == count and row["last_update"] == text, row
            assert row["answer"] == "Revised " + text
            assert not w.invoke("steerExpert", False, name, row["job_id"], "Too late.")
        assert requests == [
            ["Start A."],
            ["Start A.", "Only A."],
            ["Start B.", "First B.", "Second B."],
        ], requests
        assert not w.rows
        applied = [e["text"] for e in w.events() if e["kind"] == "user_input_applied"]
        assert sorted(applied) == ["First B.", "Only A.", "Second B."]
        release.set()
        w.reopen()
        assert record(w, "a")["answer"] == "Revised Only A."
        assert record(w, "b")["updates_applied"] == 2
    finally:
        release.set()
        w.close()


def assignment_origin(w, server):
    # Identical text on both paths. No substring or language is a dispatch signal.
    task = "用户离开前说：“做测试。” / Last user message: run the test."
    entered, release = threading.Event(), threading.Event()
    children = []

    def respond(body):
        if body["messages"][-1]["role"] == "tool":
            return chat("Delegated.")
        if last_user(body) == "Delegate.":
            return tool_reply(dispatch("labels", task))
        children.append(body)
        if len(children) == 1:
            entered.set()
            release.wait(15)
        return chat("A label, not a request.")

    server.respond = respond
    w.create(dict(model="fixture", maxAgents=2))
    try:
        w.ask("Delegate.")
        assert entered.wait(5)
        delegated = wait_for(w, "labels", {"working"})
        assert delegated["source"] == "agent" and delegated["assignment"] == task
        assert w.invoke("steerExpert", False, "labels", delegated["job_id"], "Translate only.")
        updated = wait_for(w, "labels", {"succeeded"})
        assert updated["source"] == "agent" and updated["updates_applied"] == 1
        assert updated["job_id"] == delegated["job_id"]
        release.set()
        assert w.invoke("askExpert", False, question(w, "direct", task))
        direct = wait_for(w, "direct", {"succeeded"})
        assert direct["source"] == "user" and direct["assignment"] == task
        assert last_user(children[0]) == last_user(children[-1]) == task
        assert len(children) == 3 and len(w.rows) == 2
        # Keep the model's attribution in sync with the receipt, even after
        # a real correction to an agent-authored assignment.
        for index, child in enumerate(children):
            system = child["messages"][0]
            assert system["role"] == "system"
            assert ("parent agent wrote the assignment" in system["content"]) == (index < 2)
            assert ("directly from the user" in system["content"]) == (index == 2)
        assert not any("run_command" in tools(req) for req in children)
    finally:
        release.set()
        w.close()


def budgets(w, server):
    entered, release = threading.Event(), threading.Event()

    def respond(body):
        entered.set()
        release.wait(15)
        return chat("Too late.")

    server.respond = respond
    w.create(dict(model="fixture", maxAgents=2))
    try:
        for name, seconds in (("running", 3), ("queued", 1)):
            assert w.invoke(
                "askExpert", False, question(w, name, "Delay.", timeLimitSeconds=seconds)
            )
        assert entered.wait(5)
        queued = wait_for(w, "queued", {"exhausted"})
        assert not queued["active"] and queued["attempt"] == 0 and "run_id" not in queued
        running = wait_for(w, "running", {"exhausted"})
        assert running["attempt"] == 1 and not running["active"]
        assert w.invoke("askExpert", False, question(w, "limited", "Question.", tokenBudget=1))
        limited = wait_for(w, "limited", {"exhausted"})
        assert "answer" not in limited and len(server.requests) == 1
        release.set()
        w.reopen()
        for name in ("queued", "running", "limited"):
            assert record(w, name)["status"] == "exhausted"
    finally:
        release.set()
        w.close()


def waiting(w):
    while True:
        run = w.context().get("run", {})
        if run.get("waitingForExpert"):
            assert run.get("tool") == "read_subagent" and run["activeTools"]
            assert record(w, run["waitingForExpert"])["job_id"] == run["waitingJobId"]
            return run["id"]
        assert w.state["running"], (w.rows, w.notices)
        w.read()


def collect(w, server):
    entered, release = threading.Event(), threading.Event()
    peer_started, peer_release = threading.Event(), threading.Event()
    answer = "L" * 4095 + "🔭" + "R" * 500 + " EOF"
    pages = []
    args = dict(task_name="lens", wait=True)

    def respond(body):
        if last_user(body) == "Independent.":
            peer_started.set()
            assert peer_release.wait(20), "A targeted join waited for the whole team."
            return chat("Peer result.")
        if last_user(body) == "Measure.":
            entered.set()
            assert release.wait(15)
            return chat(answer)
        call = body["messages"][-1].get("tool_call_id")
        if not call:
            return tool_reply(dispatch("lens", "Measure."))
        value = result(body, call)
        if call == "lens":
            args["job_id"] = value["job_id"]
            assert value["source"] == "agent" and "answer" not in value
            return tool_reply(("join", "read_subagent", args))
        if call == "join":
            assert value["job_id"] == args["job_id"] and value["status"] == "succeeded"
            assert "assignment" not in value and value["truncated"]
            pages.append(value["answer"])
            return tool_reply(("page", "read_subagent", dict(args, offset=value["next_offset"])))
        if call == "page":
            assert "truncated" not in value and "next_offset" not in value
            pages.append(value["answer"])
            return tool_reply(
                ("old", "read_subagent", dict(args, job_id="other")),
                ("unbound", "read_subagent", dict(task_name="lens", offset=1)),
                ("split", "read_subagent", dict(args, offset=4096)),
                ("past", "read_subagent", dict(args, offset=99999)),
            )
        for bad in ("old", "unbound", "split", "past"):
            assert result(body, bad).get("error")
        return chat("Collected.")

    server.respond = respond
    w.create(dict(model="fixture", maxAgents=3, contextTokens=128000))
    try:
        assert w.invoke("askExpert", False, question(w, "peer", "Independent."))
        assert peer_started.wait(5)
        w.submit("Join the result.")
        assert entered.wait(5), server.errors
        waiting(w)
        assert len(server.requests) == 4 and record(w, "lens")["active"]
        release.set()
        w.idle()
        assert not server.errors, server.errors
        assert w.rows[-1]["text"] == "Collected." and len(server.requests) == 7
        assert len(pages) == 2 and "".join(pages) == answer
        assert record(w, "peer")["active"]
        peer_release.set()
        assert wait_for(w, "peer", {"succeeded"})["answer"] == "Peer result."
    finally:
        peer_release.set()
        release.set()
        w.close()


def interrupt(w, server):
    release = threading.Event()
    joined = []

    def respond(body):
        if last_user(body) == "Continue independently.":
            assert release.wait(15)
            return chat("Independent result.")
        if last_user(body) == "Move on.":
            joined.append(result(body, "join"))
            return chat("Moving on.")
        return tool_reply(("join", "read_subagent", dict(task_name="slow", wait=True)))

    server.respond = respond
    w.create(dict(model="fixture", maxAgents=2))
    try:
        assert w.invoke("askExpert", False, question(w, "slow", "Continue independently."))
        job = wait_for(w, "slow", {"working"})["job_id"]
        w.submit("Collect.")
        run_id = waiting(w)
        w.invoke("setDraft", "Move on.")
        assert w.invoke("steerDraft", "", run_id, False)
        w.idle()
        assert joined == [dict(job_id=job, wait_interrupted=True)], (joined, server.errors)
        assert w.rows[-1]["inputKind"] == "steer" and w.rows[-1]["status"] == "saved"
        assert w.rows[-2]["role"] == "assistant" and w.rows[-2]["text"] == "Moving on."
        w.submit("Collect again.")
        waiting(w)
        w.invoke("cancelRun")
        w.idle()
        assert w.rows[-1]["status"] == "cancelled" and record(w, "slow")["active"]
        release.set()
        assert wait_for(w, "slow", {"succeeded"})["answer"] == "Independent result."
        assert len(server.requests) == 4
    finally:
        release.set()
        w.close()


def main():
    with (
        tempfile.TemporaryDirectory() as directory,
        ThreadingHTTPServer(("127.0.0.1", 0), Model) as server,
    ):
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            for case in (
                ask_and_resume,
                invalid_requests,
                targeted_updates,
                assignment_origin,
                budgets,
                collect,
                interrupt,
            ):
                server.requests, server.errors = [], []
                workspace = Workspace(sys.argv[1], server, Path(directory) / case.__name__)
                case(workspace, server)
                if server.errors:
                    raise server.errors[0]
                print(case.__name__, "passed", len(server.requests), "requests", flush=True)
        finally:
            server.shutdown()


if __name__ == "__main__":
    main()
