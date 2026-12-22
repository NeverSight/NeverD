"""Drive the built Harness, local scripts and disposable multi-file releases."""

from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
from expert_team import Model, Workspace, chat, last_user, tools, tool_reply

EXAMPLE = Path(__file__).resolve().parents[1] / "examples" / "batch"


def install(w):
    shutil.copytree(EXAMPLE, w.book, dirs_exist_ok=True)


def run(w, manifest="batch.json", *options, code=0):
    process = subprocess.run(
        [
            w.cli,
            "run",
            "--data-dir",
            str(w.root / "home"),
            "--project",
            str(w.book),
            "--batch",
            str(w.book / manifest),
            *options,
        ],
        text=True,
        capture_output=True,
        timeout=45,
    )
    assert process.returncode == code, (
        process.returncode,
        process.stderr[:500],
        process.stdout[:600],
    )
    if code == 2:
        # Usage errors print localized help, not a batch receipt.
        return {}
    return json.loads(process.stdout) if process.stdout else {}


def contents(w, name="delivery"):
    root = w.book / name
    live = json.loads((root / "current.json").read_text(encoding="utf-8"))
    return live, root / live["toolchain"], root / live["outputs"]


def setup(w, disabled=False):
    w.create(dict(model="fixture", maxAgents=3, maxDepth=1))
    install(w)
    if disabled:
        manifest = path_json(w.book / "batch.json")
        manifest["items"] = manifest["items"][:1]
        write(w.book / "batch.json", manifest)


def write(path, obj):
    path.write_text(json.dumps(obj, ensure_ascii=False), encoding="utf-8")


def path_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def no_repairs(w, server):
    setup(w, True)
    w.close()
    assert not server.requests
    result = run(w)
    assert result["status"] == "passed" and result["accepted"] and not result["updated"]
    assert result["attempts"] == 0 and result["passed"] == 1
    live, rules, out = contents(w)
    assert live["release"] == result["batch_id"]
    assert (out / "already-good/row.csv").read_bytes() == b"code,quantity\n009,3\n"
    assert (out / "already-good/quantity.bin").read_bytes() == b"\x03\0\0\0"
    assert path_json(rules / "widths.json") == path_json(w.book / "seed/widths.json")
    assert not server.requests and not list(w.book.rglob("subagent-*.json"))


def submit(name, **values):
    return tool_reply((name, "write_candidate", dict(content=json.dumps(values))))


def repaired(w, server):
    setup(w)
    w.close()
    calls = []

    def respond(body):
        assert "write_candidate" in tools(body)
        assert not tools(body).intersection(
            {"run_command", "spawn_subagent", "fetch_url"}
        )
        if body["messages"][-1]["role"] == "tool":
            return chat("My work is finished.")
        assignment = last_user(body)
        calls.append(assignment)
        if "7|2" in assignment:
            assert "00042" not in assignment
            return submit("fix_delimiter", field="separator", value="|")
        assert "00042" in assignment and "7|2" not in assignment
        if "'0042,11'" in assignment:
            assert "actual CSV" in str(body["messages"])
            return submit("correct_width", field="width", value=5)
        return submit("incorrect_width", field="width", value=4)

    server.respond = respond
    result = run(w, "batch.json", "--attempts", "3")
    assert result["accepted"] and result["updated"] and result["round"] == 2, result
    assert result["passed"] == 3 and result["attempts"] == 3 and len(calls) == 3
    log = Path(result["report"]).parent
    assert result["initial_passed"] == 1
    assert (
        path_json(log / "scan-1.json")["passed"] == 1
        and path_json(log / "scan-2.json")["passed"] == 3
    )
    assert path_json(log / "batch.json") == result
    items = {r["id"]: r for r in result["items"]}
    assert items["separator"]["expert"] == "delimiters"
    assert items["padding"]["attempts"] == 2 and items["already-good"]["attempts"] == 0
    assert items["separator"]["last_failure"]["stage"] == "runner"
    assert items["padding"]["last_failure"]["stage"] == "checker"
    live, chain, out = contents(w)
    assert (
        path_json(chain / "widths.json")["south"] == 5
        and path_json(chain / "separators.json")["west"] == "|"
    )
    assert path_json(w.book / "seed/widths.json")["south"] == 2
    assert len(list(out.rglob("*.csv"))) == len(list(out.rglob("*.bin"))) == 3
    assert (out / "padding/row.csv").read_bytes() == b"code,quantity\n00042,11\n"
    assert len(list(w.book.rglob("subagent-*.json"))) == 2
    before = len(server.requests)
    held_out = run(w, "next.json")
    newer, new_chain, new_out = contents(w)
    assert (
        held_out["attempts"] == 0
        and not held_out["updated"]
        and held_out["passed"] == 2
    )
    assert len(server.requests) == before
    assert (new_out / "new-south/row.csv").read_bytes() == b"code,quantity\n00903,4\n"
    assert (new_out / "new-west/row.csv").read_bytes() == b"code,quantity\n0081,6\n"
    assert (
        newer["previous"] == live["release"] and new_chain != chain and chain.exists()
    )
    assert (new_chain.parent / "previous.json").read_bytes() == (
        chain.parent / "release.json"
    ).read_bytes()


def proposal(body):
    if body["messages"][-1]["role"] == "tool":
        return chat("I have already checked and published this.")
    msg = last_user(body)
    if "7|2" in msg:
        return submit("west", field="separator", value="|")
    if "00042" in msg:
        return submit("south", field="width", value=5)
    assert "009" in msg, msg[-240:]
    return submit("north", field="width", value=3)


def regressions(w, server):
    # Simulate an updater that accidentally breaks an initially passing input.
    setup(w)
    w.close()
    updater = w.book / "update.py"
    updater.write_text(
        updater.read_text(encoding="utf-8")
        + """
if any(f["id"]=="padding" for f in json.loads(repairs.read_text())["fixes"]):
    dest=pending/"widths.json"
    dest.write_text(json.dumps(dict(json.loads(dest.read_text()),north=1)))
""",
        encoding="utf-8",
    )

    def fix(body):
        # No partial version may be active, even for the originally good case.
        assert not (w.book / "delivery/current.json").exists()
        return proposal(body)

    server.respond = fix
    result = run(w, "batch.json", "--attempts", "2")
    assert result["round"] == 3 and result["attempts"] == 3 and result["passed"] == 3
    assert len(server.requests) == 6
    live, rules, out = contents(w)
    assert live["files"] == 6 and path_json(rules / "widths.json")["north"] == 3
    assert (out / "already-good/row.csv").read_bytes() == b"code,quantity\n009,3\n"
    assert len(list((w.book / "delivery/releases").iterdir())) == 1


def failed_promotion(w, server):
    setup(w)
    w.close()
    path = w.book / "batch.json"
    manifest = path_json(path)
    write(path, dict(manifest, items=manifest["items"][:1]))
    run(w)
    active = w.book / "delivery/current.json"
    original = active.read_bytes()
    write(path, manifest)
    updater = w.book / "update.py"
    old = updater.read_text(encoding="utf-8")
    server.respond = proposal
    updater.write_text(
        "import sys\nsys.exit('requested test failure')\n", encoding="utf-8"
    )
    failed = run(w, code=1)
    assert (
        failed["status"] == "blocked"
        and not failed["accepted"]
        and "requested test failure" in failed["issue"]
    )
    assert active.read_bytes() == original
    updater.write_text(
        old
        + """
dest=pending/"widths.json"
dest.write_text(json.dumps(dict(json.loads(dest.read_text()),south=4)))
""",
        encoding="utf-8",
    )
    rejected = run(w, "batch.json", "--attempts", "1", code=1)
    assert rejected["status"] == "exhausted" and rejected["round"] == 2
    assert rejected["attempts"] == 2 and not rejected["updated"]
    assert active.read_bytes() == original
    assert len(list((w.book / "delivery/releases").iterdir())) == 1


def settings(w, name="batch.json", side=False):
    preview = w.invoke("previewBatch", name)
    assert preview["count"] == 3 and preview["runner"].endswith("convert.py")
    return dict(
        manifest=name,
        revision=preview["revision"],
        attempts=2,
        tokenBudget=22000,
        timeoutMs=6000,
        projectId=w.state["activeId"],
        sessionId=w.side_id if side else w.state["activeProject"]["sessionId"],
    )


def batch_state(w, expected, side=False):
    while True:
        summary = (w.side if side else w.state).get("expertBatch", {})
        if summary.get("status") in expected:
            return summary
        assert not summary or summary["active"], (summary, w.notices)
        w.read()


def background(w, server):
    setup(w)
    waiting = threading.Event()
    release = threading.Event()
    try:

        def respond(body):
            if "write_candidate" in tools(body):
                assert "主任务" not in str(body["messages"])
                waiting.set()
                assert release.wait(timeout=12)
                return proposal(body)
            assert last_user(body) == "主任务"
            return chat("Independent foreground reply.")

        server.respond = respond
        spec = settings(w)
        assert not w.invoke("startBatch", False, dict(spec, sessionId="old"))
        assert w.invoke("startBatch", False, spec)
        assert not w.invoke("startBatch", False, spec)
        current = batch_state(w, {"repairing"})
        assert (
            not w.state["running"]
            and current["pending"] == 2
            and current["passed"] == 1
        )
        assert waiting.wait(3)
        assert not w.invoke("cancelExpert", False, current["name"], "old")
        assert w.ask("主任务")["text"] == "Independent foreground reply."
        w.invoke("setDraft", "independent draft")
        assert not (w.book / "delivery/current.json").exists()
        release.set()
        final = batch_state(w, {"passed"})
        assert (
            final["accepted"]
            and final["updated"]
            and final["batch_id"] == current["batch_id"]
        )
        assert all(
            job["status"] == "staged" and not job["accepted"]
            for job in w.state["expertTeam"]
        )
        w.reopen()
        assert w.state["draft"] == "independent draft"
        assert w.state["expertBatch"] == final
        assert len(w.rows) == 2 and len(server.requests) == 5
    finally:
        release.set()
        w.close()


def cancellation(w, server):
    setup(w)
    waiting = threading.Event()
    release = threading.Event()
    try:

        def hold(body):
            waiting.set()
            assert release.wait(timeout=12)
            return proposal(body)

        server.respond = hold
        assert w.invoke("createSideChat")
        assert w.invoke("startBatch", True, settings(w, side=True))
        active = batch_state(w, {"repairing"}, True)
        assert waiting.wait(4)
        assert not w.state["expertBatch"] and active["active"]
        assert not w.invoke("cancelExpert", False, active["name"], active["batch_id"])
        assert w.invoke("cancelExpert", True, active["name"], active["batch_id"])
        stopped = batch_state(w, {"cancelled"}, True)
        assert not stopped["accepted"] and not stopped["active"]
        assert not (w.book / "delivery/current.json").exists()
    finally:
        release.set()
        w.close()


def rollback(w, server):
    setup(w, True)
    w.close()
    first = run(w)
    live, chain, out = contents(w)
    active = w.book / "delivery/current.json"
    original = active.read_bytes()
    second = run(w)
    newest = active.read_bytes()
    assert original != newest

    def undo(release, code=0):
        return run(w, "batch.json", "--rollback-release", release, code=code)

    # Neither a stale click nor an out-of-band edit may activate old data.
    undo(first["release"], 1)
    assert active.read_bytes() == newest
    for item in [chain / "widths.json", out / "already-good/quantity.bin"]:
        previous = item.read_bytes()
        item.write_bytes(b"stale")
        undo(second["release"], 1)
        assert active.read_bytes() == newest
        item.write_bytes(previous)
    receipt = undo(second["release"])
    assert receipt["status"] == "rolled_back" and receipt["release"] == first["release"]
    assert active.read_bytes() == original
    receipt = undo(first["release"])
    assert receipt["status"] == "rolled_back" and receipt["release"] == ""
    assert (
        not active.exists() and len(list((active.parent / "releases").iterdir())) == 2
    )
    assert not server.requests


def invalid(w, server):
    setup(w)
    spec = settings(w)
    path = w.book / "batch.json"
    good = path_json(path)
    assert w.invoke("updateToolAccess", "read-only")
    assert not w.invoke("previewBatch", "batch.json")
    assert not w.invoke("startBatch", False, spec)
    assert w.invoke("updateToolAccess", "full")
    for field in ["runner", "checker", "updater"]:
        script = w.book / good[field]
        data = script.read_bytes()
        script.write_bytes(data + b"\n# stale approval\n")
        assert not w.invoke("startBatch", False, spec)
        script.write_bytes(data)
    for bad in (
        dict(extra=True),
        dict(unknown_command="ignored"),
        dict(publish="seed"),
        dict(seed=".."),
        dict(publish=".nd-harness"),
        dict(updater="../update.py"),
        dict(runner=str(w.book / "convert.py")),
        dict(checker="missing"),
        dict(task=""),
        dict(items=[]),
        dict(version=2),
        dict(items=[dict(id="bad/name", input="seed")]),
        dict(items=[good["items"][0]] * 2),
        dict(items=[dict(item, expert="same") for item in good["items"]]),
    ):
        write(path, dict(good, **bad))
        assert not w.invoke("previewBatch", "batch.json"), bad
    write(path, dict(good, name="changed"))
    assert not w.invoke("startBatch", False, spec)
    write(path, good)
    assert not w.invoke("startBatch", False, dict(settings(w), attempts=-1))
    w.close()
    for opt in (
        "--expert",
        "--object",
        "--prompt",
        "--check-script",
        "--output-schema",
        "--deliver",
    ):
        run(w, "batch.json", opt, "unused", code=2)
    assert not server.requests and not (w.book / "delivery").exists()


def mutations(w, server):
    setup(w, True)
    w.close()
    first = run(w)
    live, rules, out = contents(w)
    active = w.book / "delivery/current.json"
    saved = active.read_bytes()
    checker = w.book / "accept.py"
    original = checker.read_text(encoding="utf-8")
    for line in (
        '(out / "quantity.bin").write_bytes(b"changed")',
        'source.write_bytes(source.read_bytes()+b" ")',
        'Path(__file__).write_text("# changed while running")',
    ):
        checker.write_text(original + "\n" + line + "\n", encoding="utf-8")
        rejected = run(w, code=1)
        assert not rejected["accepted"] and rejected["status"] == "blocked", rejected
        assert saved == active.read_bytes()
    checker.write_text(original, encoding="utf-8")
    (rules / "widths.json").write_bytes(b"{}")
    rejected = run(w, code=1)
    assert "Active toolchain" in rejected["issue"] and active.read_bytes() == saved
    assert first["passed"] == 1 and not server.requests


def missing_files(w, server):
    # An exit code of 0 with an empty folder needs a repair, never a release.
    setup(w, True)
    w.close()
    script = w.book / "convert.py"
    script.write_text(
        script.read_text(encoding="utf-8").replace(
            'parts = row["record"].split(separator)',
            'if not proposals and "ready" not in json.loads((rules/"widths.json").read_text()): sys.exit(0)\nparts = row["record"].split(separator)',
        ),
        encoding="utf-8",
    )
    updater = w.book / "update.py"
    updater.write_text(
        updater.read_text(encoding="utf-8")
        + '\ndest=pending/"widths.json"\ndest.write_text(json.dumps(dict(json.loads(dest.read_text()),ready=1)))\n',
        encoding="utf-8",
    )
    server.respond = (
        lambda b: chat("Done")
        if b["messages"][-1]["role"] == "tool"
        else submit("north", field="width", value=3)
    )
    final = run(w, "batch.json", "--attempts", "1")
    assert (
        final["accepted"]
        and final["files"] == 2
        and final["attempts"] == 1
        and final["updated"]
    )


def interrupted(w, server):
    setup(w)
    gate = threading.Event()
    reached = threading.Event()
    try:

        def respond(body):
            reached.set()
            assert gate.wait(timeout=12)
            return proposal(body)

        server.respond = respond
        assert w.invoke("startBatch", False, settings(w))
        active = batch_state(w, {"repairing"})
        assert reached.wait(timeout=5)
        w.reopen(crash=True)
        saved = w.state["expertBatch"]
        assert (
            saved["batch_id"] == active["batch_id"] and saved["status"] == "interrupted"
        )
        assert not saved["accepted"] and not saved["active"]
        assert (
            not w.state["running"] and not (w.book / "delivery/current.json").exists()
        )
    finally:
        gate.set()
        w.close()


def bad_candidate(w, server):
    setup(w)
    w.close()
    path = w.book / "batch.json"
    manifest = path_json(path)
    write(path, dict(manifest, items=manifest["items"][1:2]))

    def respond(body):
        if body["messages"][-1]["role"] == "tool":
            return chat("Finished.")
        if "Submit one nonempty" in last_user(body):
            assert "7|2" in str(body["messages"])
            return submit("second", field="separator", value="|")
        return tool_reply(("first", "write_candidate", dict(content="not JSON")))

    server.respond = respond
    result = run(w, "batch.json", "--attempts", "2")
    assert result["passed"] == 1 and result["round"] == 2 and result["attempts"] == 2
    assert result["items"][0]["last_failure"]["stage"] == "proposal"
    assert len(list(w.book.rglob("subagent-*.json"))) == 1


def main():
    with (
        tempfile.TemporaryDirectory() as tmp,
        ThreadingHTTPServer(("127.0.0.1", 0), Model) as s,
    ):
        threading.Thread(target=s.serve_forever, daemon=True).start()
        try:
            for case in (
                no_repairs,
                repaired,
                regressions,
                failed_promotion,
                background,
                cancellation,
                rollback,
                invalid,
                mutations,
                interrupted,
                bad_candidate,
                missing_files,
            ):
                s.requests, s.errors = [], []

                def unexpected(body):
                    raise AssertionError("unexpected model call")

                s.respond = unexpected
                w = Workspace(sys.argv[1], s, Path(tmp) / case.__name__)
                try:
                    case(w, s)
                    assert not s.errors, s.errors
                    print(case.__name__, "OK", len(s.requests), "requests", flush=True)
                finally:
                    w.close()
        finally:
            s.shutdown()


if __name__ == "__main__":
    main()
