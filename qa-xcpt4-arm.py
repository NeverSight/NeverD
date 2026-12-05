import json, os, shutil, subprocess, sys, tempfile, xml.etree.ElementTree as ET
from pathlib import Path

root = Path.cwd()
build = root / "build-windows-eh"
out = root / "arm-qualification"
out.mkdir(exist_ok=True)
required = json.loads((root / "qa-arm-required.json").read_bytes())
reported = {}
def run(args, **kwargs):
    subprocess.run([str(a) for a in args], check=True, **kwargs)
def arm(s):
    s = s.lower()
    return "arm32" in s or "thumb" in s or s.startswith("arm_") or "/arm32/" in s
owners = json.loads(os.environ["ARM_TEST_OWNERS"])
assert owners and len(set(owners)) == len(owners) and set(owners) <= required.keys()
all_required = set().union(*(set(v) for v in required.values()))
for owner in owners:
    names = required[owner]
    exe = build / "bin" / owner
    run(["cmake", "--build", build, "--parallel", "4", "--target", owner])
    inventory = out / (owner + "-inventory.json")
    run([exe, "--gtest_list_tests", "--gtest_output=json:" + str(inventory)], cwd=build, stdout=subprocess.DEVNULL)
    wanted = set(names)
    selected = set()
    for suite in json.loads(inventory.read_bytes())["testsuites"]:
        for t in suite["testsuite"]:
            name = suite["name"] + "." + t["name"]
            if name in all_required or arm(name) or arm(t.get("file","")):
                selected.add(name)
    missing = wanted - selected
    if missing:
        print("Expected in another binary or missing", owner, sorted(missing), flush=True)
    names = sorted(selected)
    done = set()
    failures = []
    for offset in range(0, len(names), 100):
        group = names[offset:offset+100]
        xml = out / (owner + "-" + str(offset) + ".xml")
        with tempfile.TemporaryDirectory() as tmp:
            args = [str(exe), "--gtest_filter=" + ":".join(group), "--gtest_output=xml:" + str(xml)]
            rc = subprocess.run(args, cwd=build, env=os.environ | {"TMPDIR":tmp}, stdout=subprocess.DEVNULL, timeout=900).returncode
        rows = list(ET.parse(xml).iter("testcase"))
        found = {row.get("classname") + "." + row.get("name") for row in rows}
        assert len(rows) == len(found) and found == set(group), (owner, found ^ set(group))
        done.update(found)
        failures += [r.get("classname") + "." + r.get("name") for r in rows
                     if any(r.find(k) is not None for k in ("failure","skipped","error"))]
        if rc and not failures: failures.append("process exit " + str(rc))
    reported[owner] = dict(tests=sorted(done),failed=failures,missing=sorted(missing))
    (out/"results.json").write_text(json.dumps(reported))
    print(owner, len(done), len(failures), failures[:4], flush=True)
    exe.unlink()
all_names = {n for row in reported.values() for n in row["tests"]}
assert set(reported) == set(owners) and all_names and not any(r["failed"] or r["missing"] for r in reported.values())
print("Distinct ARM32 checks",len(all_names),flush=True)