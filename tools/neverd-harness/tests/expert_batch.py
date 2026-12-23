"""Drive the built Harness, local scripts and disposable multi-file releases."""

from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from expert_team import Model, Workspace, chat, last_user, tools, tool_reply

EXAMPLE = Path(__file__).resolve().parents[1] / "examples" / "batch"


def install(w):
    shutil.copytree(EXAMPLE, w.book, dirs_exist_ok=True)


def run(w, manifest="batch.json", *options, code=0, timeout=45):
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
        timeout=timeout,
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


def setup(w, only_good=False):
    w.create(dict(model="fixture", maxAgents=3, maxDepth=1))
    install(w)
    if only_good:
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
    assert not (rules.parent / "previous.json").exists()
    assert (out / "already-good/row.csv").read_bytes() == b"code,quantity\n009,3\n"
    assert (out / "already-good/quantity.bin").read_bytes() == b"\x03\0\0\0"
    assert path_json(rules / "widths.json") == path_json(w.book / "seed/widths.json")
    assert not server.requests and not list(w.book.rglob("subagent-*.json"))


def required_checks(w, server):
    # An exit-zero checker still has to cover *both* declared checks.
    setup(w)
    w.close()
    path = w.book / "batch.json"
    batch = path_json(path)
    counts = {"types": 1, "machine": 32}
    write(path, dict(batch, items=[dict(batch["items"][2], checks=counts)]))
    checker = w.book / "accept.py"
    checker.write_text(
        """import json, sys
from pathlib import Path
width = len((Path(sys.argv[2]) / "row.csv").read_text().splitlines()[1].split(",")[0])
print(json.dumps({"types": 1} if width == 2 else {"types": 1, "machine": 27 + width}))
""",
        encoding="utf-8",
    )
    prompts = []

    def respond(body):
        if body["messages"][-1]["role"] == "tool":
            return chat("Done.")
        prompts.append(last_user(body))
        assert "check counts" in prompts[-1] and "machine" in prompts[-1]
        if len(prompts) == 1:
            return submit("short", field="width", value=4)
        assert "short" in str(body["messages"]) and "31" in prompts[-1]
        return submit("complete", field="width", value=5)

    server.respond = respond
    result = run(w, "batch.json", "--attempts", "2")
    assert result["accepted"] and result["updated"] and result["round"] == 2
    assert len(prompts) == result["attempts"] == 2
    assert result["items"][0]["checks"] == counts
    log = Path(result["report"]).parent
    assert "checks" not in path_json(log / "scan-1.json")["items"][0]
    assert path_json(log / "scan-2.json")["items"][0]["checks"] == counts

    # A silent or malformed checker must not move the current pointer.
    current = w.book / "delivery/current.json"
    before = current.read_bytes()
    server.respond = (
        lambda b: chat("Done")
        if b["messages"][-1]["role"] == "tool"
        else submit("no_evidence", field="width", value=5)
    )
    for line in [
        "",
        "OK",
        '{"types":1,"machine":0}',
        '{"types":1,"machine":33}',
        '{"types":1,"machine":32,"extra":1}',
        # A valid JSON prefix plus enough whitespace to truncate the
        # captured stream must not count as a complete receipt.
        json.dumps(counts) + " " * (128 * 1024),
    ]:
        checker.write_text(f"print({line!r})\n", encoding="utf-8")
        failed = run(w, "batch.json", "--attempts", "1", code=1)
        assert not failed["accepted"] and failed["status"] == "exhausted"
        assert "checks" not in failed["items"][0]
        assert before == current.read_bytes()

    # Only the trial covers both checks. A bad merge must lose the trial's
    # receipt on replay, not reuse it to replace the previous release.
    checker.write_text(
        """import json, sys
from pathlib import Path
code = (Path(sys.argv[2]) / "row.csv").read_text().splitlines()[1].split(",")[0]
print(json.dumps({"types": 1, "machine": 32 if len(code) == 6 else 31}))
""",
        encoding="utf-8",
    )
    updater = w.book / "update.py"
    updater.write_text(
        updater.read_text(encoding="utf-8")
        + '\ndest = pending / "widths.json"\n'
        + "dest.write_text(json.dumps(dict(json.loads(dest.read_text()), south=7)))\n",
        encoding="utf-8",
    )
    server.respond = (
        lambda b: chat("Done")
        if b["messages"][-1]["role"] == "tool"
        else submit("trial_only", field="width", value=6)
    )
    bad_merge = run(w, "batch.json", "--attempts", "1", code=1)
    assert bad_merge["round"] == 2 and bad_merge["status"] == "exhausted"
    assert not bad_merge["updated"] and "checks" not in bad_merge["items"][0]
    assert current.read_bytes() == before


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
    assert result["checked"] == 3 and not result["failed"]
    assert path_json(log / "scan-1.json")["failed"] == 2
    assert all(row["checked"] for row in result["items"])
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
    assert preview["count"] > 0 and preview["runner"].endswith("convert.py")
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
            and current["pending"] == current["failed"] == 2
            and current["checked"] == 3
            and current["passed"] == 1
        )
        assert waiting.wait(3)
        assert not w.invoke("cancelExpert", False, current["name"], "old")
        assert w.ask("主任务")["text"] == "Independent foreground reply."
        w.invoke("setDraft", "independent draft")
        # A fork inherits the chat text, not the batch, its ability to
        # cancel a job or any in-flight expert transcript.
        answer = w.rows[-1]["id"]
        view = w.invoke("previewThread", answer, False)
        assert w.invoke("forkThread", answer, False, view["revision"])
        assert (
            not w.state["draft"]
            and not w.state["expertBatch"]
            and not w.state["expertTeam"]
        )
        assert not w.invoke("cancelExpert", False, current["name"], current["batch_id"])
        assert w.invoke("selectSession", spec["projectId"], spec["sessionId"])
        assert w.state["expertBatch"]["batch_id"] == current["batch_id"]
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
    for checks in (
        None,
        [],
        {},
        {"a": 0},
        {"a": -1},
        {"a": 1.5},
        {"a": True},
        {"a": "1"},
        {"bad/name": 1},
    ):
        write(path, dict(good, items=[dict(good["items"][0], checks=checks)]))
        assert not w.invoke("previewBatch", "batch.json"), checks
        row = dict(good["items"][0], checks={"base": 1}, replay_checks=checks)
        write(path, dict(good, items=[row]))
        assert not w.invoke("previewBatch", "batch.json"), checks
    for more in (
        dict(replay_checks={"extra": 1}),
        dict(proposal_guide="not a guide"),
        dict(proposal_guide={}),
        dict(proposal_guide={"hint": "x" * 4096}),
    ):
        write(path, dict(good, items=[dict(good["items"][0], **more)]))
        assert not w.invoke("previewBatch", "batch.json"), more
    write(path, dict(good, name="changed"))
    assert not w.invoke("startBatch", False, spec)
    write(path, good)
    assert not w.invoke("startBatch", False, dict(settings(w), attempts=-1))
    for reserve in (-1, 0.5, False, "1", 22000, 22001):
        assert not w.invoke(
            "startBatch", False, dict(settings(w), repairReserveTokens=reserve)
        )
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
    # Even a mistakenly permissive checker cannot certify a missing output.
    (w.book / "accept.py").write_text("import sys\nsys.exit(0)\n", encoding="utf-8")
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
        and final["items"][0]["last_failure"]["missing_output"]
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


def replay_checks(w, server):
    """A cheap check cannot certify the release or spend a second allowance."""
    setup(w)
    w.close()
    path = w.book / "batch.json"
    spec = path_json(path)
    item = dict(
        spec["items"][2],
        checks={"parsed": 1},
        replay_checks={"exact": 1},
        proposal_guide={"columns": ["code", "quantity"], "max_width": 12},
    )
    write(path, dict(spec, items=[item]))
    checker = w.book / "accept.py"
    checker.write_text(
        """import json, sys
from pathlib import Path
source, out = map(Path, sys.argv[1:3])
row = json.loads(source.read_text())
code = (out / "row.csv").read_text().splitlines()[1].split(",")[0]
if sys.argv[3:] == ["--replay"]:
    if code != row["code"]:
        sys.exit("Exact value mismatch: " + code)
    print(json.dumps({"exact": 1}))
else:
    assert len(sys.argv) == 3
    if len(code) < 3:
        sys.exit("Minimum width 3")
    print(json.dumps({"parsed": 1}))
""",
        encoding="utf-8",
    )
    proposals = []

    def respond(body):
        last = body["messages"][-1]
        if last["role"] == "tool":
            if "max_width" in str(last):
                staged = json.loads(last["content"])
                assert staged["sha256"] in proposals[1]
                assert json.loads(staged["content"])["value"] == 3
                assert staged["proposal_guide"] == item["proposal_guide"]
                return submit("wider", field="width", value=4)
            # Together with the write this consumes the initial window.
            return chat("Submitted.", tokens=19828 if len(proposals) == 1 else 112)
        prompt = last_user(body)
        proposals.append(prompt)
        assert not (w.book / "delivery/current.json").exists()
        if len(proposals) == 1:
            assert "Minimum width" in prompt
            return submit("first", field="width", value=3)
        assert "Exact value mismatch:" in prompt and "replay" in prompt
        assert "candidate_sha256" in prompt and "files_sha256" in prompt
        if len(proposals) == 2:
            assert "042" in prompt and "prior_job_id" in prompt
            assert "Minimum width" in str(body["messages"])
            return tool_reply(("read", "read_candidate", {}))
        assert "0042" in prompt and "wider" in str(body["messages"])
        return submit("exact", field="width", value=5)

    server.respond = respond
    limit = ("--expert-tokens", "60000", "--repair-reserve-tokens", "40000")
    result = run(w, "batch.json", "--attempts", "3", *limit)
    assert result["accepted"] and result["round"] == 3
    assert len(proposals) == result["attempts"] == 3
    assert len(list(w.book.rglob("subagent-*.json"))) == 1
    folder = Path(result["report"]).parent
    mid = path_json(folder / "scan-2.json")["items"][0]
    row = result["items"][0]
    assert mid["tokens"] == 20000 and not mid["passed"]
    assert mid["job_id"] == mid["last_failure"]["prior_job_id"] != row["job_id"]
    assert mid["last_failure"]["prior_run_id"] in proposals[1]
    assert row["last_failure"]["stage"] == "checker"
    assert row["last_failure"]["suite"] == "replay"
    assert row["last_failure"]["run_id"] in proposals[2]
    assert row["replay_checks"] == item["replay_checks"]
    assert row["checks"] == item["checks"]
    assert row["reserve_used"] == row["tokens"] - 20000 == 710
    assert len(list((w.book / "delivery/releases").iterdir())) == 1

    # Even a clean starting toolchain must earn both receipts. Empty or
    # short qualification cannot certify a second release.
    current = w.book / "delivery/current.json"
    before = current.read_bytes()
    checker.write_text(
        checker.read_text(encoding="utf-8").replace('{"exact": 1}', '{"exact": 0}'),
        encoding="utf-8",
    )
    server.respond = lambda body: (
        chat("Done")
        if body["messages"][-1]["role"] == "tool"
        else submit("unchanged", field="width", value=5)
    )
    blocked = run(w, "batch.json", "--attempts", "1", *limit, code=1)
    assert blocked["initial_passed"] == 0 and not blocked["updated"]
    assert "replay_checks" not in blocked["items"][0]
    assert current.read_bytes() == before

    # A correct count cannot certify a tree the second invocation changed.
    calls = len(server.requests)
    checker.write_text(
        checker.read_text(encoding="utf-8").replace(
            'print(json.dumps({"exact": 0}))',
            '(out / "row.csv").write_bytes(b"changed")\n'
            '    print(json.dumps({"exact": 1}))',
        ),
        encoding="utf-8",
    )
    mutation = run(w, "batch.json", *limit, code=1)
    assert mutation["status"] == "blocked" and not mutation["updated"]
    assert len(server.requests) == calls and current.read_bytes() == before


def repair_reserve(w, server):
    setup(w)
    w.close()
    path = w.book / "batch.json"
    spec = path_json(path)
    write(path, dict(spec, items=spec["items"][2:]))
    for limit in ("0", "20000", "5000", "bad", "-1"):
        run(
            w,
            "batch.json",
            "--expert-tokens",
            limit,
            "--repair-reserve-tokens",
            "20000",
            code=2,
        )
    run(w, "batch.json", "--repair-reserve-tokens", "1000", code=2)
    assert not server.requests
    calls = []

    def respond(body):
        if body["messages"][-1]["role"] == "tool":
            return chat("Submitted.", tokens=19828 if len(calls) == 1 else 112)
        prompt = last_user(body)
        calls.append(prompt)
        if len(calls) == 1:
            return submit("short", field="width", value=4)
        assert "0042,11" in prompt and "files_sha256" in prompt
        return submit("complete", field="width", value=5)

    server.respond = respond
    normal = ("--attempts", "2", "--expert-tokens", "20000")
    reserve = (
        "--attempts",
        "2",
        "--expert-tokens",
        "40000",
        "--repair-reserve-tokens",
        "20000",
    )
    stopped = run(w, "batch.json", *normal, code=1)
    assert stopped["status"] == "exhausted" and stopped["tokens"] == 20000
    assert len(calls) == 1 and not stopped["updated"]
    calls.clear()
    # Text alone is not a proposal, even if it exhausts the opening window.
    server.respond = lambda _: chat("No proposal", tokens=19970)
    missing = run(w, "batch.json", *reserve, code=1)
    assert missing["status"] == "exhausted" and missing["attempts"] == 1
    assert missing["tokens"] == 20000 and not missing["updated"]
    assert "reserve_released" not in missing["items"][0]
    # Bad JSON never enters either trusted script and cannot acquire credit.
    server.respond = lambda body: (
        chat("Submitted.", tokens=19828)
        if body["messages"][-1]["role"] == "tool"
        else tool_reply(("malformed", "write_candidate", dict(content="[]")))
    )
    malformed = run(w, "batch.json", *reserve, code=1)
    row = malformed["items"][0]
    assert malformed["status"] == "exhausted" and malformed["attempts"] == 1
    assert row["last_failure"]["stage"] == "proposal" and row["tokens"] == 20000
    assert "reserve_released" not in row and not malformed["updated"]
    # Repeated rejections can spend only the approved total, not create
    # more tokens by cycling through the same failure.
    server.respond = lambda body: (
        chat("Submitted.", tokens=19828)
        if body["messages"][-1]["role"] == "tool"
        else submit("still_short", field="width", value=4)
    )
    exhausted = run(w, "batch.json", "--attempts", "0", *reserve[2:], code=1)
    assert exhausted["status"] == "exhausted" and exhausted["attempts"] == 2
    assert exhausted["tokens"] == 40000 and not exhausted["updated"]
    assert not (w.book / "delivery/current.json").exists()
    server.respond = respond
    result = run(w, "batch.json", *reserve)
    assert result["accepted"] and len(calls) == result["attempts"] == 2
    row = result["items"][0]
    assert row["last_failure"]["run_id"] in calls[1]
    assert row["reserve_used"] == 284 and row["tokens"] == 20284


def repeat_repair(w, server):
    setup(w)
    w.close()
    path = w.book / "batch.json"
    spec = path_json(path)
    write(path, dict(spec, items=spec["items"][2:]))
    # An update that only partly fixes the rule must be checked on the
    # next unpatched run, not just on the staged trial.
    update = w.book / "update.py"
    update.write_text(
        update.read_text(encoding="utf-8")
        + """
if json.loads((base/"widths.json").read_text())["south"] == 2:
    dest=pending/"widths.json"
    dest.write_text(json.dumps(dict(json.loads(dest.read_text()),south=4)))
""",
        encoding="utf-8",
    )

    def respond(body):
        assignment = last_user(body)
        if "'0042,11'" in assignment:
            assert any(
                "42,11" in str(m) and "0042,11" not in str(m) for m in body["messages"]
            )
            assert "south" in str(body["messages"])
        return proposal(body)

    server.respond = respond
    final = run(w, "batch.json", "--attempts", "2")
    assert final["accepted"] and final["attempts"] == 2 and final["round"] == 3
    assert len(list(w.book.rglob("subagent-*.json"))) == 1
    assert len(server.requests) == 4
    assert final["initial_passed"] == 0
    assert len(list((w.book / "delivery/releases").iterdir())) == 1
    assert path_json(Path(final["report"]).parent / "scan-2.json")["passed"] == 0


def loop_guard(w, server):
    setup(w)
    w.close()
    p = w.book / "batch.json"
    spec = path_json(p)
    write(p, dict(spec, items=spec["items"][2:]))
    server.respond = proposal
    updater = w.book / "update.py"
    updater.write_text(
        """import sys,shutil
shutil.copytree(sys.argv[1],sys.argv[3],dirs_exist_ok=True)
""",
        encoding="utf-8",
    )
    failed = run(w, "batch.json", "--attempts", "2", code=1)
    assert (
        failed["status"] == "blocked"
        and "unchanged" in failed["issue"]
        and failed["attempts"] == 1
    )
    assert not (w.book / "delivery/current.json").exists()


def script_control(w, server):
    setup(w)
    runner = w.book / "convert.py"
    # This stamp proves cancellation happened *during* execution.
    runner.write_text(
        """from pathlib import Path
import time
Path("started.flag").touch()
time.sleep(12)
Path("should_not_finish.flag").touch()
""",
        encoding="utf-8",
    )
    spec = settings(w)
    assert w.invoke("startBatch", False, spec)
    active = batch_state(w, {"scanning"})
    for _ in range(300):
        if (w.book / "started.flag").exists():
            break
        time.sleep(0.01)
    assert (w.book / "started.flag").is_file()
    assert w.invoke("cancelExpert", False, active["name"], active["batch_id"])
    stopped = batch_state(w, {"cancelled"})
    assert stopped["attempts"] == 0 and not stopped["active"]
    assert stopped["checked"] == stopped["failed"] == 0
    assert not any(
        row["checked"] for row in path_json(Path(stopped["report"]))["items"]
    )
    w.close()
    timeout = run(w, "batch.json", "--check-timeout-ms", "300", code=1)
    assert timeout["status"] == "blocked" and "timed out" in timeout["issue"]
    assert not server.requests and not (w.book / "delivery/current.json").exists()
    assert not (w.book / "should_not_finish.flag").exists()


def competing(w, server):
    setup(w)
    # Two conversations can work independently in the same project, but
    # a late completion must never silently replace a newer release.
    spec = path_json(w.book / "batch.json")
    write(w.book / "other.json", dict(spec, items=spec["items"][:1]))
    waiting = threading.Event()
    release = threading.Event()
    try:

        def hold(body):
            waiting.set()
            assert release.wait(timeout=14)
            return proposal(body)

        server.respond = hold
        assert w.invoke("createSideChat")
        assert w.invoke("startBatch", False, settings(w))
        batch_state(w, {"repairing"})
        assert waiting.wait(5)
        second = settings(w, "other.json", side=True)
        assert w.invoke("startBatch", True, second)
        winner = batch_state(w, {"passed"}, True)
        assert winner["attempts"] == 0 and winner["accepted"]
        release.set()
        stale = batch_state(w, {"blocked"})
        assert not stale["accepted"] and "active release changed" in stale["issue"]
        current, _, _ = contents(w)
        assert current["release"] == winner["batch_id"]
        assert len(list((w.book / "delivery/releases").iterdir())) == 1
    finally:
        release.set()
        w.close()


def directories(w, server):
    setup(w, True)
    w.close()
    # Directory inputs, spaces, non-ASCII paths and nested binary outputs.
    spec = path_json(w.book / "batch.json")
    root = w.book / "库存 records"
    root.mkdir()
    (root / "a.bin").write_bytes(b"\x00\xffquantity")
    (root / "b.txt").write_bytes(b"units")
    spec["items"][0]["input"] = root.name
    spec["publish"] = "previous versions"
    spec["runner"] = "convert all.py"
    write(w.book / "multi file.json", spec)
    (w.book / "convert all.py").write_text(
        """import sys,shutil
from pathlib import Path
source,chain,out=map(Path,sys.argv[1:])
shutil.copytree(source,out/"checked")
""",
        encoding="utf-8",
    )
    (w.book / "accept.py").write_text(
        """import sys
from pathlib import Path
source,out=map(Path,sys.argv[1:])
for f in source.iterdir():
    if (out/"checked"/f.name).read_bytes()!=f.read_bytes():
        sys.exit("mismatch")
""",
        encoding="utf-8",
    )
    final = run(w, "multi file.json")
    _, _, out = contents(w, "previous versions")
    assert final["accepted"] and final["files"] == 2 and not server.requests
    assert (out / "already-good/checked/a.bin").read_bytes() == b"\x00\xffquantity"


def bounded(w, server):
    # More failures than model slots. Keep only two instantiated workers
    # and reserve one foreground slot even while the backlog is full.
    setup(w)
    path = w.book / "batch.json"
    manifest = path_json(path)
    count = 7
    manifest["items"] = [
        dict(id=f"entry-{i}", input="inputs/west.json") for i in range(count)
    ]
    write(path, manifest)
    ready = threading.Event()
    release = threading.Event()
    lock = threading.Lock()
    active = peak = 0
    try:

        def hold(body):
            nonlocal active, peak
            with lock:
                active += 1
                peak = max(peak, active)
                if peak == 2:
                    ready.set()
            try:
                assert release.wait(timeout=12)
                return proposal(body)
            finally:
                with lock:
                    active -= 1

        server.respond = hold
        spec = settings(w)
        assert w.invoke("startBatch", False, spec)
        state = batch_state(w, {"repairing"})
        assert state["pending"] == count and state["queued"] == count - 2
        assert ready.wait(timeout=6)
        assert len(w.state["expertTeam"]) == 2
        release.set()
        final = batch_state(w, {"passed"})
        assert (
            final["passed"] == count
            and final["attempts"] == count
            and final["files"] == 2 * count
        )
        assert peak == 2 and len(server.requests) == 2 * count
    finally:
        release.set()
        w.close()


def continuation(w, server):
    setup(w)
    w.close()
    p = w.book / "batch.json"
    manifest = path_json(p)
    item = dict(manifest["items"][2], expert="shared-name")
    write(p, dict(manifest, items=[item]))

    def respond(body):
        if body["messages"][-1]["role"] == "tool":
            return chat("Submitted.")
        saved = [m for m in body["messages"] if m["role"] == "assistant"]
        return submit(
            "fixed" if saved else "first-try", field="width", value=5 if saved else 4
        )

    server.respond = respond
    fail = run(w, "batch.json", "--attempts", "1", code=1)
    assert (
        fail["status"] == "exhausted"
        and not (w.book / "delivery/current.json").exists()
    )
    assert len(server.requests) == 2
    good = run(w, "batch.json", "--attempts", "1")
    assert good["accepted"] and good["attempts"] == 1 and good["files"] == 2
    assert len(server.requests) == 4 and len(list(w.book.rglob("subagent-*.json"))) == 1
    # The same name cannot import this item's transcript into a different pipeline.
    write(p, dict(manifest, name="other", publish="different", items=[item]))
    rejected = run(w, "batch.json", "--attempts", "1", code=1)
    assert not rejected["accepted"] and "identity" in rejected["issue"]
    assert (
        len(server.requests) == 4 and not (w.book / "different/current.json").exists()
    )


def fresh_output(w, server):
    setup(w)
    w.close()
    path = w.book / "batch.json"
    manifest = path_json(path)
    write(path, dict(manifest, items=manifest["items"][2:]))
    # Incremental project converters often skip files that already exist.
    # A build script that also populated an output directory cannot substitute
    # those files for a clean replay of the accepted rule.
    runner = w.book / "convert.py"
    runner.write_text(
        runner.read_text(encoding="utf-8").replace(
            'row = json.loads(source.read_text(encoding="utf-8"))',
            'if (out / "row.csv").exists(): sys.exit(0)\nrow = json.loads(source.read_text(encoding="utf-8"))',
        ),
        encoding="utf-8",
    )
    updater = w.book / "update.py"
    updater.write_text(
        updater.read_text(encoding="utf-8")
        + """
import shutil
previous=next(Path(".nd-harness/runs").glob("*/trial"))
shutil.copytree(previous,pending.parent/"outputs"/"padding")
""",
        encoding="utf-8",
    )
    server.respond = proposal
    result = run(w, "batch.json", "--attempts", "1", code=1)
    assert result["status"] == "blocked" and not result["accepted"]
    assert not (w.book / "delivery/current.json").exists()


def provider_refusal(w, server):
    setup(w)
    w.close()
    path = w.book / "batch.json"
    initial = path_json(path)
    write(path, dict(initial, items=initial["items"][:1]))
    run(w)
    current = w.book / "delivery/current.json"
    original = current.read_bytes()
    write(path, dict(initial, items=initial["items"][1:2]))
    server.respond = lambda body: {
        "error": {
            "message": "Requested model unavailable.",
            "type": "invalid_request_error",
        }
    }
    server.decline = True
    try:
        receipt = run(
            w,
            "batch.json",
            "--attempts",
            "0",
            "--expert-tokens",
            "100000",
            "--repair-reserve-tokens",
            "30000",
            code=1,
        )
        assert receipt["status"] == "failed" and "400" in receipt["issue"]
        assert "reserve_released" not in receipt["items"][0]
        # A reservation on a declined call is a budget hold, not usage.
        assert receipt["tokens"] == 0, receipt["tokens"]
        assert receipt["usage_incomplete"] and receipt["items"][0]["usage_incomplete"]
        assert receipt["items"][0]["budget_used"] > 0
        assert not receipt["updated"] and not receipt["accepted"]
        assert current.read_bytes() == original and len(server.requests) == 1
    finally:
        server.decline = False


class BatchModel(Model):
    def send_response(self, code, message=None):
        super().send_response(
            400 if getattr(self.server, "decline", False) else code, message
        )


def main():
    with (
        tempfile.TemporaryDirectory() as tmp,
        ThreadingHTTPServer(("127.0.0.1", 0), BatchModel) as s,
    ):
        threading.Thread(target=s.serve_forever, daemon=True).start()
        try:
            for case in (
                no_repairs,
                required_checks,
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
                repair_reserve,
                replay_checks,
                repeat_repair,
                loop_guard,
                script_control,
                competing,
                directories,
                bounded,
                continuation,
                provider_refusal,
                fresh_output,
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
