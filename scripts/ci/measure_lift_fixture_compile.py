"""Time uncached compilations of the same Release lift-test sources on each revision."""
from pathlib import Path
import ctypes
import hashlib
import json
import os
import platform
import shlex
import statistics
import subprocess
import sys
import time


def tokens(command):
    if os.name != "nt":
        return shlex.split(command)
    args = ctypes.POINTER(ctypes.c_wchar_p)
    fn = ctypes.windll.shell32.CommandLineToArgvW
    fn.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int)]
    fn.restype = args
    n = ctypes.c_int()
    ptr = fn(command, ctypes.byref(n))
    if not ptr:
        raise OSError("CommandLineToArgvW failed")
    try:
        return list(ptr[:n.value])
    finally:
        ctypes.windll.kernel32.LocalFree.argtypes = [ctypes.c_void_p]
        ctypes.windll.kernel32.LocalFree(ptr)


def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def revision(tree):
    return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=tree,
                                   text=True).strip()


def compile_one(row, tree, configured, build, out):
    original = Path(row["file"])
    file = tree / original.relative_to(configured)
    args = list(row.get("arguments") or tokens(row["command"]))
    if "ccache" in Path(args[0]).name.lower():
        raise ValueError("paired compilations must run the compiler directly")
    obj = out / ("measurement.obj" if os.name == "nt" else "measurement.o")
    obj.unlink(missing_ok=True)
    source_set = output_set = False
    for idx, arg in enumerate(args.copy()):
        prefix = arg[:3] if arg.startswith(("/Tp", "-Tp")) else ""
        if Path(arg[len(prefix):]) == original:
            args[idx] = prefix + str(file)
            source_set = True
        elif arg == "-o":
            args[idx + 1] = str(obj)
            output_set = True
        elif arg.startswith(("/Fo", "-Fo")):
            args[idx] = arg[:3] + str(obj)
            output_set = True
        elif arg.startswith(("-I", "/I")):
            separate = len(arg) == 2
            directory = Path(args[idx + 1] if separate else arg[2:])
            if directory.is_relative_to(configured / "unittests"):
                value = str(tree / directory.relative_to(configured))
                args[idx + 1 if separate else idx] = value if separate else arg[:2] + value
    if not source_set or not output_set:
        raise ValueError(f"missing input or output in {row['command']}")
    start = time.perf_counter()
    run = subprocess.run(args, cwd=build, capture_output=True)
    elapsed = time.perf_counter() - start
    if run.returncode:
        sys.stderr.buffer.write(run.stdout + run.stderr)
        raise RuntimeError(f"compilation failed for {file}")
    record = {"seconds": elapsed, "object_bytes": obj.stat().st_size,
              "object_sha256": digest(obj), "source_sha256": digest(file)}
    obj.unlink()
    return record


def main():
    before, after, build, out = (Path(v).resolve() for v in sys.argv[1:5])
    repeats = int(sys.argv[5])
    out.mkdir(parents=True, exist_ok=True)
    rows = json.loads((build / "compile_commands.json").read_bytes())
    lift = [r for r in rows if "NeverDLiftTests.dir" in r["output"]]
    samples = [
        "AArch64_ArithTests.cpp", "AArch64_AtomicTests.cpp",
        "AArch64_FPTests.cpp", "AArch64_RoundTripTests.cpp",
        "ARM32_ArithTests.cpp", "ARM32_CarryTests.cpp",
        "X86_64_CFGEntryTests.cpp", "X86_64_ExtensionInvariantTests.cpp",
    ]
    selected = {}
    for name in samples + ["NeverDLiftFixture.cpp"]:
        row, = (r for r in lift if Path(r["file"]).name == name)
        selected[name] = row
    header = Path("unittests/lift/NeverDLiftFixture.h")
    trees = {"before": before, "after": after}
    report = {"host": platform.platform(),
              "source": {label: revision(tree) for label, tree in trees.items()},
              "headers": {label: digest(tree / header) for label, tree in trees.items()},
              "compiler": tokens(lift[0]["command"])[0],
              "iterations": repeats, "samples": samples, "pairs": [], "helper": []}

    def save():
        (out / "measurements.json").write_text(json.dumps(report, indent=2) + "\n")

    for turn in range(repeats):
        report["helper"].append(compile_one(selected["NeverDLiftFixture.cpp"], after,
                                            after, build, out))
        for index, name in enumerate(samples):
            order = ["before", "after"]
            if (turn + index) % 2:
                order.reverse()
            pair = {"iteration": turn, "source": name, "order": order}
            for label in order:
                pair[label] = compile_one(selected[name], trees[label], after, build, out)
            report["pairs"].append(pair)
            save()
            print(name, pair["before"]["seconds"], pair["after"]["seconds"], flush=True)
    report["median_paired_seconds"] = statistics.median(
        p["after"]["seconds"] - p["before"]["seconds"] for p in report["pairs"])
    save()


if __name__ == "__main__":
    main()
