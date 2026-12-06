"""Measure an unchanged native test build on two fresh Windows runners."""

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import xml.etree.ElementTree as ET


PRODUCT = "8fb71a1028758aeb833fb4f1d42211db951b0687"
SUITE = "NeverDSupportThreadTests"


def digest(file):
    with file.open("rb") as handle:
        return hashlib.file_digest(handle, "sha256").hexdigest()


def members(directory):
    return {f.relative_to(directory).as_posix(): digest(f)
            for f in sorted(directory.rglob("*")) if f.is_file()}


def write(file, value):
    file.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def stats():
    raw = subprocess.check_output(["sccache", "--show-stats"], text=True)
    hits = re.search(r"(?m)^Cache hits\s+(\d+)\s*$", raw)
    misses = re.search(r"(?m)^Cache misses\s+(\d+)\s*$", raw)
    if not (hits and misses and "Local disk" in raw):
        raise RuntimeError(raw)
    return {"hits": int(hits[1]), "misses": int(misses[1]), "raw": raw}


def control(directory, value):
    directory.mkdir(exist_ok=True)
    source = directory / "sample.cpp"
    source.write_text('#include "value.h"\nint main() { return value; }\n')
    (directory / "value.h").write_text(f"constexpr int value = {value};\n")
    obj = directory / "sample.obj"
    obj.unlink(missing_ok=True)
    subprocess.run(["sccache", "--zero-stats"], check=True)
    subprocess.run(["sccache", "cl", "/nologo", "/c", "/O2", "/Fosample.obj",
                    "sample.cpp"], cwd=directory, check=True)
    counts = stats()
    subprocess.run(["cl", "/nologo", "sample.obj", "/Fesample.exe"],
                   cwd=directory, check=True)
    result = subprocess.run([str((directory / "sample.exe").resolve())])
    if result.returncode != value:
        raise ValueError(f"wrong native result {result.returncode}, expected {value}")
    return {"value": value, "object": digest(obj), "cache": counts}


def main():
    phase = os.environ["CACHE_STAGE"]
    assert phase in ("prime", "consume")
    root = Path.cwd()
    bundle = root / "cache-transfer"
    cache = bundle / "cache"
    assert Path(os.environ["SCCACHE_DIR"]).resolve() == cache.resolve()
    product = root / "product"
    build = root / "build"
    evidence = root / "evidence"
    evidence.mkdir(exist_ok=True)
    source = subprocess.check_output(["git", "rev-parse", "HEAD"],
                                     cwd=product, text=True).strip()
    assert source == PRODUCT
    identity = {"product": source, "controller": os.environ["GITHUB_SHA"],
                "run": os.environ["GITHUB_RUN_ID"],
                "attempt": os.environ["GITHUB_RUN_ATTEMPT"],
                "compiler": digest(Path(shutil.which("cl.exe"))),
                "toolset": os.environ["VCToolsVersion"]}
    previous = None
    if phase == "consume":
        previous = json.loads((bundle / "receipt.json").read_bytes())
        assert previous["identity"] == identity
    if sys.argv[1] == "verify":
        assert previous and previous["files"] and members(cache) == previous["files"]
        return
    assert sys.argv[1] == "run"
    # Hosted Windows images can share a computer name across runner allocations.
    report = {"identity": identity, "runner": os.environ["RUNNER_NAME"],
              "computer": os.environ["COMPUTERNAME"],
              "image": os.environ.get("ImageVersion"), "phase": phase}
    write(evidence / "measurement.json", report)
    assert not any(build.rglob("SupportThreadTests.cpp.obj"))
    subprocess.run(["sccache", "--zero-stats"], check=True)
    start = time.monotonic()
    subprocess.run([sys.executable, "scripts/build.py", str(build), "--config",
                    "Release", "--target", SUITE, "--parallel", "4"],
                   cwd=product, check=True)
    report["seconds"] = time.monotonic() - start
    report["suite_cache"] = stats()
    obj, = build.rglob("SupportThreadTests.cpp.obj")
    report["suite_object"] = digest(obj)
    xml = evidence / "suite.xml"
    subprocess.run([str(build / "bin" / (SUITE + ".exe")),
                    "--gtest_output=xml:" + str(xml)], check=True)
    cases = ET.parse(xml).findall(".//testcase")
    assert len(cases) == 11 and all(
        c.get("result") == "completed" and c.find("failure") is None
        and c.find("error") is None and c.find("skipped") is None for c in cases)
    report["tests"] = sorted(c.get("classname") + "." + c.get("name") for c in cases)
    report["ordinary"] = control(root / "ordinary-control", 25)
    if phase == "consume":
        report["changed_header"] = control(root / "ordinary-control", 37)
    write(evidence / "measurement.json", report)
    subprocess.run(["sccache", "--stop-server"], check=True)
    if phase == "prime":
        files = members(cache)
        assert files and report["suite_cache"]["misses"] and report["ordinary"]["cache"]["misses"]
        write(bundle / "receipt.json", {"identity": identity, "measurement": report,
                                        "files": files})
    else:
        before = previous["measurement"]
        assert before["runner"] != report["runner"]
        assert before["tests"] == report["tests"] and report["suite_cache"]["hits"] > 0
        assert before["suite_object"] == report["suite_object"]
        assert before["ordinary"]["object"] == report["ordinary"]["object"]
        assert report["ordinary"]["cache"]["hits"] == 1
        assert report["changed_header"]["cache"]["misses"] == 1
        assert report["ordinary"]["object"] != report["changed_header"]["object"]


if __name__ == "__main__":
    main()
