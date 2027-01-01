"""Kill the actual CLI runtime during supervised script execution."""
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from expert_batch import contents, path_json, run_cases, setup, submit, write

# The test signals the worker, not the verifier. Pause each real operation
# until after the kill, and refuse any attempt to execute the same one twice.
TRACE = """
import json, sys, time
from pathlib import Path
root = Path(__file__).parent
def trace(name):
    with (root / 'operations').open('a', encoding='utf-8') as dest:
        print(name, file=dest)
    if name not in json.loads((root / 'barriers').read_text()):
        return
    marker = root / name
    if marker.with_suffix('.continue').exists():
        return  # A new batch requalifies the previously published row.
    marker.touch(exist_ok=False)
    until = time.monotonic() + 18
    while not marker.with_suffix('.continue').exists():
        if time.monotonic() > until:
            sys.exit('Test barrier timed out')
        time.sleep(.02)
"""

CHECKER = """
import json, sys
from pathlib import Path
source, out = map(Path, sys.argv[1:3])
name = (out / 'row.csv').read_text().splitlines()[1].split(',')[0]
trial = out.name == 'trial'
prefix = 'candidate-' if trial else 'scan-'
if sys.argv[3:] == ['--replay']:
    trace(prefix + name)
    if name != json.loads(source.read_text())['code']:
        sys.exit('Replay rejected ' + name)
    print(json.dumps(dict(exact=1)))
else:
    trace('standard-' + prefix + name)
    print(json.dumps(dict(files=len(list(out.iterdir())))))
"""


def kill_worker(pid):
    if os.name != "nt":
        os.kill(pid, signal.SIGKILL)
        return
    # QProcess distinguishes abnormal NT status codes from a normal exit.
    import _winapi

    # Python's private binding exposes OpenProcess but not this access mask
    # on all supported interpreters. Request only the right the test uses.
    PROCESS_TERMINATE = 0x0001
    handle = _winapi.OpenProcess(PROCESS_TERMINATE, False, pid)
    try:
        _winapi.TerminateProcess(handle, 0xC0000001)
    finally:
        _winapi.CloseHandle(handle)


def exercise(w, server, barriers, *, change=None, limit=None):
    setup(w)
    w.close()
    plan = w.book / "series.json"
    spec = path_json(plan)
    spec["batches"] = spec["batches"][:2]
    spec["batches"][1]["items"][0]["input"] = "inputs/north.json"
    for batch in spec["batches"]:
        batch["items"][0]["replay_checks"] = {"exact": 1}
    write(plan, spec)
    write(w.book / "barriers", barriers)
    (w.book / "accept.py").write_text(TRACE + CHECKER)
    updater = w.book / "update.py"
    updater.write_text(TRACE + updater.read_text() + "\ntrace('update')\n")
    converter = w.book / "convert.py"
    converter.write_text(
        TRACE + converter.read_text()
        + "\ntrace(('try-' if proposals else 'convert-') + code)\n"
    )
    original = []

    def respond(body):
        if "request" in barriers:
            (w.book / "request").touch(exist_ok=False)
            until = time.monotonic() + 15
            while not (w.book / "request.continue").exists():
                assert time.monotonic() < until
                time.sleep(.02)
        if not original:
            return submit("first", field="width", value=4)
        assert body["messages"][1:-1] == original
        assert "Replay rejected 0042" in body["messages"][-1]["content"]
        return submit("second", field="width", value=5)

    server.respond = respond
    log = w.root / "supervisor.log"
    cmd = [
        w.cli, "run", "--data-dir", str(w.root / "home"), "--project", str(w.book),
        "--batch", str(plan), "--attempts", "2", "--expert-tokens", "60000",
        "--repair-reserve-tokens", "40000", "--recover-crashes", str(limit or len(barriers)),
    ]
    killed = []
    with log.open("wb") as err, subprocess.Popen(
        cmd, stdout=subprocess.PIPE, stderr=err, stdin=subprocess.DEVNULL
    ) as process:
        try:
            for point in barriers:
                marker = w.book / point
                until = time.monotonic() + 20
                while not marker.exists():
                    assert process.poll() is None and time.monotonic() < until, (
                        point, log.read_text(errors="replace")[-500:],
                        process.stdout.read()[:700] if process.poll() is not None else "",
                        (w.book / "operations").read_text() if (w.book / "operations").exists() else "",
                    )
                    time.sleep(.02)
                pids = re.findall(rb"^series worker pid=(\d+)\r?$", log.read_bytes(), re.M)
                pid = int(pids[-1])
                assert process.poll() is None and pid not in killed and pid != process.pid
                assert int((w.root / "home/agent.lock").read_bytes().splitlines()[0]) == pid
                assert (w.book / "delivery/current.json").exists() == (point == "scan-009")
                kill_worker(pid)
                killed.append(pid)
                if point == "candidate-0042":
                    (path,) = w.book.rglob("subagent-*.json")
                    original.extend(
                        m for group in path_json(path)["groups"] for m in group["items"]
                    )
                    assert [m.get("tool_call_id") for m in original if m["role"] == "tool"] == ["first"]
                    if change == "audit":
                        (path,) = w.book.rglob("events.jsonl")
                    if change:
                        path.write_bytes(path.read_bytes() + b" ")
                marker.with_suffix(".continue").touch()
            stdout, _ = process.communicate(timeout=25)
        finally:
            if process.poll() is None:
                process.kill()
    if change or limit or "request" in barriers:
        assert process.returncode != 0 and not (w.book / "delivery/current.json").exists()
        assert len(server.requests) == 1
        return
    assert process.returncode == 0, (log.read_text(errors="replace")[-500:], stdout[:400])
    final = json.loads(stdout)
    assert final["accepted"] and final["crash_recoveries"] == len(killed)
    assert [r["pid"] for r in final["recovered_operations"]] == killed
    usage = submit("sample", field="width", value=5)["usage"]
    assert final["tokens"] == 2 * (usage["prompt_tokens"] + usage["completion_tokens"])
    assert final["attempts"] == len(server.requests) == 2
    assert final["items"][0]["reserve_released"]
    assert len(final["releases"]) == 2
    assert final["releases"][1]["previous"] == final["releases"][0]["release"]
    assert contents(w)[0]["release"] == final["release"]
    assert (w.book / "operations").read_text().splitlines() == [
        "convert-42", "standard-scan-42", "scan-42",
        "try-0042", "standard-candidate-0042", "candidate-0042",
        "try-00042", "standard-candidate-00042", "candidate-00042",
        "update", "convert-00042", "standard-scan-00042", "scan-00042",
        "convert-00042", "standard-scan-00042", "scan-00042",
        "convert-009", "standard-scan-009", "scan-009",
    ]


def crash_during_replay(w, server):
    exercise(w, server, ["scan-42", "candidate-0042", "update", "scan-00042", "scan-009"])


def reject_changed_history(w, server):
    exercise(w, server, ["candidate-0042"], change="transcript")


def reject_changed_audit(w, server):
    exercise(w, server, ["candidate-0042"], change="audit")


def no_retry_without_receipt(w, server):
    exercise(w, server, ["request"])


def respect_restart_limit(w, server):
    exercise(w, server, ["scan-42", "candidate-0042"], limit=1)


if __name__ == "__main__":
    run_cases(
        (
            crash_during_replay,
            reject_changed_history,
            reject_changed_audit,
            respect_restart_limit,
            no_retry_without_receipt,
        )
    )
