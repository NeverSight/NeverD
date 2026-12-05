"""Verify the individual GoogleTest and QEMU receipts from the ARM qualification."""
import json
import os
from pathlib import Path
import subprocess
import xml.etree.ElementTree as ET

from scripts.check_source_patch_additional_runtime import cases

def read(path):
    return json.loads(Path(path).read_bytes())

def api(path):
    return json.loads(subprocess.check_output(["gh", "api", f"repos/{os.environ['GITHUB_REPOSITORY']}/{path}"]))

def tree(revision):
    commit = api("git/commits/" + revision)
    return {row["path"]:row["sha"] for row in api("git/trees/"+commit["tree"]["sha"])["tree"]}

def xml_cases(folder, owner, report):
    actual = {}
    for xml in sorted(folder.glob(owner+"-*.xml")):
        for row in ET.parse(xml).iter("testcase"):
            name = row.get("classname")+"."+row.get("name")
            assert name not in actual, (owner, "duplicate test", name)
            problem = next((s for s in ("failure","error","skipped") if row.find(s) is not None), None)
            if row.get("status") != "run" or row.get("result") != "completed": problem = problem or "not executed"
            actual[name] = problem
    assert actual and set(report["tests"]) == actual.keys(), (owner, "incomplete XML")
    return actual

root = Path("receipts")
runs = read("qa-arm-runs.json")
required = read("qa-arm-required.json")
shards = read("qa-arm-shards.json")
expected = tree(runs["candidate"])
verified_revisions = set()
for label, source in runs["inputs"].items():
    status = api("actions/runs/"+source["run"])
    sha = status["head_sha"]
    assert sha == source["sha"] and status["status"] == "completed", label
    if label in ("host-c","clang23-semantic","clang23-emitter"):
        assert status["conclusion"] == "success", label
    if sha not in verified_revisions:
        actual = tree(sha)
        differences = {p for p in expected.keys() | actual.keys() if expected.get(p) != actual.get(p)}
        permitted = {".github","qa-xcpt4-qemu.py","qa-arm-required.json","qa-arm-shards.json","qa-xcpt4-arm.py"}
        if label == "qemu":
            permitted |= {"docs","scripts"}
            before = api("git/trees/"+expected["scripts"]+"?recursive=1")
            after = api("git/trees/"+actual["scripts"]+"?recursive=1")
            assert not before["truncated"] and not after["truncated"]
            scripts = [{x["path"]:x["sha"] for x in listing["tree"] if x["type"]=="blob"} for listing in (before,after)]
            changed = {p for p in scripts[0].keys() | scripts[1].keys() if scripts[0].get(p)!=scripts[1].get(p)}
            assert changed <= {"tests/test_windows_xcpt4_runtime.py","windows_xcpt4_debugger.py","windows_xcpt4_runtime.py"}, changed
        assert differences <= permitted, (label, differences)
        verified_revisions.add(sha)

all_rows = {}
group_source = {}
unresolved = set()
for batch in [*shards,"host-c","clang23-semantic","clang23-emitter"]:
    folders = [f.parent for f in (root/batch).rglob("results.json")]
    assert len(folders) == 1, batch
    folder = folders[0]
    reports = read(folder/"results.json")
    owners = shards[batch] if batch in shards else runs["inputs"][batch]["owners"]
    assert set(reports) == set(owners), batch
    for owner, report in reports.items():
        rows = xml_cases(folder, owner, report)
        assert set(required[owner]) <= rows.keys(), (batch, owner, "missing required cases")
        if owner in all_rows:
            assert all_rows[owner].keys() <= rows.keys(), (owner,"recheck omitted prior cases")
        all_rows[owner] = rows
        group_source[owner] = batch
        if report["failed"] or any(rows.values()): unresolved.add(owner)
        else: unresolved.discard(owner)
assert set(all_rows) == set(required) and not unresolved, sorted(unresolved)
all_names = set().union(*(r.keys() for r in all_rows.values()))
pinned = set().union(*(set(v) for v in required.values()))
assert len(pinned) == 2071 and pinned <= all_names
paths=list((root/"qemu").rglob("results.json"))
assert len(paths)==1
images=read(paths[0])
run=runs["inputs"]["qemu"]
assert images["commit"] == run["sha"] and len(images["library_sha256"])==64
assert images["runner"]["execution_kind"] == "qemu-user"
wanted=cases("linux","arm32")
assert set(images["cases"])==set(wanted)
observations=0
for name, expected_exits in wanted.items():
    sample=images["cases"][name]
    expected_exits=[code for argument,code in expected_exits for _ in range(3)]
    assert sample.get("passed") is True and sample.get("observations")==expected_exits, name
    observations+=len(expected_exits)
assert len(wanted)==32 and observations==96
summary=dict(commit=runs["candidate"],distinct_cases=len(all_names),case_executions=sum(len(x) for x in all_rows.values()),
             cmake_targets=len(all_rows),required_cases=len(pinned),qemu_images=len(wanted),qemu_executions=observations,
             failed=0,skipped=0,cmake_target_runs=group_source,source_runs=runs["inputs"])
Path("arm32-verification.json").write_text(json.dumps(summary,indent=2))
note=(f"Verified {len(all_names):,} distinct GoogleTests in {len(all_rows)} CMake targets. "
      f"All {len(pinned):,} required tests ran. All {len(wanted)} ARM and Thumb process images returned "
      f"their expected results in {observations} QEMU executions.")
print(note)
with open(os.environ["GITHUB_STEP_SUMMARY"],"a") as f:f.write(note+"\n")
