"""Measure caller-thread versus worker-thread entry in complete whole-file relinks."""

import argparse
import hashlib
import json
import os
import platform
import re
import subprocess
import sys
import tempfile
from pathlib import Path
from zipfile import ZipFile

import balanced_release
from measure import direct, read, write
from release_clients import build_clients, capture
from staged_reader import SOURCE, candidate_source, objects
from stock_lld import CLIENT, NEW, OLD, PACKAGES, digest, output, run

HERE = Path(__file__).resolve().parent


def build():
    build_clients()
    client = Path("consumer").resolve()
    root = client / "build-check"
    main = client / "tools/neverd/neverd.cpp"
    relink = client / "tools/neverd/cmd/NeverDCmdRelink.cpp"
    assert output("git", "rev-parse", "HEAD", cwd=client) == CLIENT
    assert (
        digest(main)
        == "20de55815ef25c579a7f4327a96646218c904ef5723253e3b04dd3177554bcd8"
    )
    assert digest(relink) == SOURCE
    before = objects(root)
    entry = main.read_text()
    saved = relink.read_bytes()
    original = "return neverd::runWithLargeStack(realMain, Argc, Argv);"
    assert entry.count(original) == 1
    try:
        # Only relink, --version and the native loader probe are measured with this binary.
        main.write_text(entry.replace(original, "return realMain(Argc, Argv);"))
        relink.write_text(candidate_source(saved.decode()))
        run(
            sys.executable,
            "scripts/build.py",
            root,
            "--config",
            "Release",
            "--parallel",
            "4",
            "--target",
            "neverd",
            cwd=client,
        )
        narrowed = capture(client, root, "caller", NEW, PACKAGES["Linux"][2])
        narrowed["entry_source"] = digest(main)
        narrowed["relink_source"] = digest(relink)
    finally:
        main.write_text(entry)
        relink.write_bytes(saved)
    after = objects(root)
    assert before.keys() == after.keys()
    changed = [key for key in before if before[key] != after[key]]
    assert len(changed) == 1 and changed[0].endswith("/neverd.cpp.o"), changed
    clients = read(Path("products/clients.json"))
    assert clients["eager_source"] == narrowed["relink_source"]
    assert (
        clients["clients"]["eager"]["files"]["libneverd.so"]
        == narrowed["files"]["libneverd.so"]
    )
    assert clients["clients"]["eager"]["files"]["neverd"] != narrowed["files"]["neverd"]
    clients["clients"]["caller"] = narrowed
    clients["entry_object"] = changed[0]
    write(Path("products/clients.json"), clients)


def bindings():
    assert platform.system() == "Linux" and platform.machine() == "x86_64"
    meta = read(Path("products/clients.json"))["clients"]
    clients = {
        name: Path("release-clients", name).resolve()
        for name in ("old", "eager", "caller")
    }
    for name, path in clients.items():
        assert {f.name: digest(f) for f in path.iterdir()} == meta[name]["files"]
        assert meta[name]["revision"] == (OLD if name == "old" else NEW)
    drivers = {
        name: Path("drivers", name, "ld.lld").resolve() for name in ("r25", "candidate")
    }
    tools = read(Path("products/toolchains.json"))
    for name, driver in drivers.items():
        assert digest(driver) == tools[name]["hash"] and tools[name][
            "revision"
        ] in output(driver, "--version")
    return clients, drivers


def trace(clients, drivers, directory):
    records = {}
    archive = HERE / "inputs.zip"
    assert digest(archive) == (HERE / "inputs.sha256").read_text().split()[0]
    with tempfile.TemporaryDirectory() as tmp, ZipFile(archive) as z:
        data = json.loads(z.read("inputs.json"))
        assert data["revision"] == OLD
        for case in ("o32-le/native", "n32-be/full", "n64-le/thin"):
            fixture = data["cases"][case]
            work = Path(tmp) / case
            work.mkdir(parents=True)
            for name, identity in fixture["inputs"].items():
                member = z.read("objects/" + identity)
                assert (
                    Path(name).name == name
                    and hashlib.sha256(member).hexdigest() == identity
                )
                (work / name).write_bytes(member)
            spec = fixture["manifest"]
            write(work / "build.json", spec)
            assert (
                direct(drivers["r25"], spec, "original", work / "original.elf", work)
                == fixture["reference"]["original"]
            )
            for mode in ("section", "inplace"):
                expected = direct(
                    drivers["candidate"], spec, mode, work / "expected.elf", work
                )
                samples = {}
                for client in ("eager", "caller"):
                    tracefile = directory / (
                        case.replace("/", "-") + "-" + mode + "-" + client + ".strace"
                    )
                    cmd = [
                        "strace",
                        "-f",
                        "-qq",
                        "-s",
                        "512",
                        "-e",
                        "trace=clone,clone3,execve,sched_getaffinity,openat",
                        "-o",
                        tracefile,
                        clients[client] / "neverd",
                        "patch",
                        "original.elf",
                        "--relink=build.json",
                        "--mode=" + mode,
                        "--original-linker-path=" + str(drivers["r25"]),
                        "--linker-path=" + str(drivers["candidate"]),
                        "-o",
                        "updated.elf",
                    ]
                    subprocess.run(
                        cmd,
                        cwd=work,
                        env={**os.environ, "LD_LIBRARY_PATH": str(clients[client])},
                        check=True,
                    )
                    assert digest(work / "updated.elf") == expected
                    lines = tracefile.read_text().splitlines()
                    actual = [
                        (call[1], s)
                        for s in lines
                        if (call := re.search(r'\bexecve\("([^"]*/ld\.lld)"', s))
                    ]
                    assert [path for path, _ in actual] == [
                        str(drivers["r25"]), str(drivers["candidate"])
                    ] and all('"--threads=1"' in s for _, s in actual), actual
                    samples[client] = dict(
                        thread_starts=sum(
                            bool(re.search(r"clone3?\(", s))
                            and "CLONE_THREAD" in s
                            and "= -1" not in s
                            for s in lines
                        ),
                        affinity=sum("sched_getaffinity(" in s for s in lines),
                        cpuinfo=sum('"/proc/cpuinfo"' in s for s in lines),
                        trace=digest(tracefile),
                    )
                records[case + "/" + mode] = dict(expected=expected, clients=samples)
    write(directory / "counts.json", records)


def measure(replica):
    clients, drivers = bindings()
    directory = Path("out").resolve()
    directory.mkdir()
    trace(clients, drivers, directory)
    order = ("isolate", "release") if replica == "linux-1" else ("release", "isolate")
    for experiment in order:
        baseline = ("eager", "candidate") if experiment == "isolate" else ("old", "r25")
        candidate = ("caller", "candidate")
        balanced_release.CELLS = dict(a=baseline, b=candidate, c=baseline, d=candidate)
        balanced_release.measure(directory / experiment, clients, drivers)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("purpose", choices=("build", "linux-1", "linux-2"))
    args = parser.parse_args()
    if args.purpose == "build":
        build()
    else:
        measure(args.purpose)
