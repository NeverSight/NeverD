"""Verify both native link inputs and run the original focused GoogleTest identities."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import subprocess
import sys
import xml.etree.ElementTree as ET

parser = argparse.ArgumentParser()
parser.add_argument("source", type=Path)
parser.add_argument("build", type=Path)
parser.add_argument("evidence", type=Path)
parser.add_argument("checks", nargs="+", choices=("graph", "focused", "aggregate"))
args = parser.parse_args()
source, build, evidence = (p.resolve() for p in (args.source, args.build, args.evidence))
evidence.mkdir(exist_ok=True, parents=True)
sys.path.insert(0, str(source / "scripts"))
from run_gtest_qualification import identities

focused, aggregate = "NeverDObjCSourceCallTests", "NeverDLiftTests"
shared = "NeverDObjCSourceCallObjects"
suffix = ".exe" if os.name == "nt" else ""
expected = "3ad89e9dd98b0c9a1cbe0390cc7c43877199efd77b3a46c9c2daa665a0d6d3b2"
def save(name, value):
    (evidence / name).write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")

def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

def list_tests(target):
    listing = subprocess.check_output([build / "bin" / (target + suffix), "--gtest_list_tests"],
                                      cwd=build, encoding="utf-8", errors="replace")
    return sorted(identities(listing, 1955))

revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=source, text=True).strip()
assert revision == "b0de758872f6efa27347a41367fe2adbbae6b6e0", revision
if "graph" in args.checks:
    rows = json.loads((build / "compile_commands.json").read_bytes())
    owner = shared + ".dir/"
    def path_key(base, name):
        return os.path.normcase(os.path.abspath(os.path.join(base, name)))

    compilations = [r for r in rows if owner in r["output"].replace("\\", "/")]
    objects = {path_key(r["directory"], r["output"]): Path(r["file"]).resolve()
               for r in compilations}
    save("compile-outputs.json", [{key: row[key] for key in ("file", "output", "directory")}
                                  for row in compilations])
    assert len(compilations) == len(objects) == len(set(objects.values())) == 47
    for row in rows:
        output = row["output"].replace("\\", "/")
        if any(target + ".dir/" in output for target in (focused, aggregate)):
            assert Path(row["file"]).resolve() not in objects.values(), row
    for target in (focused, aggregate):
        listing = subprocess.check_output(["ninja", "-t", "query", "bin/" + target + suffix],
                                          cwd=build, text=True)
        (evidence / (target + "-query.txt")).write_text(listing, encoding="utf-8")
        # Ninja lists consumers below "outputs:" and prefixes non-linker dependencies
        # with "|", "||" or "|@". Only direct object inputs prove the link here.
        inputs = listing.split("  outputs:", 1)[0].splitlines()
        linked = [path_key(build, line.strip()) for line in inputs
                  if owner in line.replace("\\", "/") and
                  not line.lstrip().startswith("|") and line.rstrip().endswith((".obj", ".o"))]
        missing = sorted(objects.keys() - set(linked))
        extra = sorted(set(linked) - objects.keys())
        assert len(linked) == 47 and not missing and not extra, (target, len(linked), missing, extra)
    save("objects.json", dict(revision=revision, sources=sorted(Path(s).relative_to(source).as_posix()
                                                               for s in objects.values()), targets=[focused, aggregate]))
if {"focused", "aggregate"}.intersection(args.checks):
    names = list_tests(focused)
    assert len(names) == 1955 and hashlib.sha256(("\n".join(names)+"\n").encode()).hexdigest() == expected
    for check, target in (("focused", focused), ("aggregate", aggregate)):
        if check not in args.checks:
            continue
        if check == "aggregate":
            inventory = list_tests(aggregate)
            assert set(names) <= set(inventory)
        else:
            inventory = names
        exe = build / "bin" / (target + suffix)
        reports, skipped, failed, seen = [], set(), set(), set()
        # Keep each command below the Windows command-line length bound.
        groups = [names[i:i+64] for i in range(0, len(names), 64)] if check == "aggregate" else [names]
        for index, group in enumerate(groups):
            xml = evidence / (check + "-" + str(index) + ".xml")
            log = xml.with_suffix(".log")
            command = [exe, "--gtest_color=no", "--gtest_output=xml:" + str(xml)]
            if check == "aggregate":
                command.append("--gtest_filter=" + ":".join(group))
            with log.open("wb") as stream:
                result = subprocess.run(command, cwd=build, env=dict(os.environ, NEVERD_SIGNATURE_CACHE="off"),
                                        stdout=stream, stderr=subprocess.STDOUT, timeout=2700)
            cases = ET.parse(xml).findall("./testsuite/testcase")
            identities_run = set()
            for case in cases:
                key = case.get("classname") + "." + case.get("name")
                assert key not in seen and case.get("status") == "run", key
                seen.add(key)
                identities_run.add(key)
                if case.find("skipped") is not None or case.get("result") == "skipped":
                    skipped.add(key)
                if case.find("failure") is not None or case.find("error") is not None:
                    failed.add(key)
            assert identities_run == set(group), (len(identities_run), len(group))
            reports.append(dict(xml=xml.name, sha256=digest(xml), exit=result.returncode))
        assert seen == set(names)
        save(check + ".json", dict(revision=revision, binary_sha256=digest(exe), registered=len(inventory),
                                   ran=len(seen), identity_sha256=expected, skipped=sorted(skipped),
                                   failed=sorted(failed), reports=reports))
        assert not failed and all(r["exit"] == 0 for r in reports), sorted(failed)
        print(target, len(seen), "executed,", len(skipped), "skipped", flush=True)
