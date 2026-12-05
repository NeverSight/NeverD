"""Paired, uncached compilations of genuine semantic-test callers with identical Release flags."""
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

base, current, build, out = (Path(v).resolve() for v in sys.argv[1:5])
repeats, count = map(int, sys.argv[5:])
out.mkdir(exist_ok=True)
rows = json.loads((build / "compile_commands.json").read_bytes())
samples = ["AllPlatform_ManyArgAbiRTTests.cpp", "AArch64_AdvNEONRTTests.cpp",
           "X64_ShiftRotateRTTests.cpp", "ARM32_MultiplyRTTests.cpp"]
eligible = sorted((r for r in rows if "NeverDSemanticTests.dir" in r["output"] and
                   'SemanticRoundTripFixture.h' in Path(r["file"]).read_text(errors="replace")),
                  key=lambda r: r["file"])
selected = []
for name in samples:
    selected.extend(r for r in eligible if Path(r["file"]).name == name)
for idx in range(1, count + 1):
    r = eligible[len(eligible) * idx // (count + 1)]
    if r not in selected:
        selected.append(r)
selected = selected[:count]
assert len(selected) == count and repeats > 0
semdir = Path("unittests/semantic")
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

def compile_one(row, tree, common=False):
    original = Path(row["file"])
    rel = original.parent
    while rel.name != "semantic" and rel != rel.parent:
        rel = rel.parent
    assert rel.name == "semantic"
    file = tree / semdir / ("SemanticRoundTripFixture.cpp" if common else original.relative_to(rel))
    args = list(row.get("arguments") or tokens(row["command"]))
    assert "sccache" not in args[0].lower() and "ccache" not in args[0].lower()
    obj = out / ("measurement.obj" if os.name == "nt" else "measurement.o")
    obj.unlink(missing_ok=True)
    replaced_source = replaced_output = False
    for idx, arg in enumerate(args.copy()):
        opt = arg[:3] if arg.startswith(("/Tp", "-Tp")) else ""
        if Path(arg[len(opt):]).as_posix().casefold() == original.as_posix().casefold():
            args[idx] = opt + str(file); replaced_source = True
        elif arg == "-o":
            args[idx + 1] = str(obj); replaced_output = True
        elif arg.startswith(("/Fo", "-Fo")):
            args[idx] = arg[:3] + str(obj); replaced_output = True
    assert replaced_source and replaced_output, args
    args.insert(1, ("/I" if os.name == "nt" else "-I") + str(tree / semdir))
    started = time.perf_counter()
    run = subprocess.run(args, cwd=build, capture_output=True)
    elapsed = time.perf_counter() - started
    if run.returncode:
        sys.stderr.buffer.write(run.stdout + run.stderr)
        raise RuntimeError(f"{file.name} compilation failed")
    result = {"seconds": elapsed, "object_bytes": obj.stat().st_size,
              "object_sha256": hashlib.sha256(obj.read_bytes()).hexdigest(),
              "source_sha256": hashlib.sha256(file.read_bytes()).hexdigest()}
    obj.unlink()
    return result

report = {"host": platform.platform(), "compiler": tokens(selected[0]["command"])[0],
          "eligible_translation_units": len(eligible),
          "source": {label:subprocess.check_output(["git","rev-parse","HEAD"],cwd=tree,text=True).strip()
                     for label,tree in (("before",base),("after",current))},
          "headers": {label:hashlib.sha256((tree/semdir/"SemanticRoundTripFixture.h").read_bytes()).hexdigest()
                      for label,tree in (("before",base),("after",current))},
          "pairs": [], "common_driver": []}
def save():
    (out/"measurements.json").write_text(json.dumps(report, indent=2)+"\n")
for turn in range(repeats):
    report["common_driver"].append(compile_one(selected[0], current, True))
    for idx,row in enumerate(selected):
        pair = {"iteration": turn, "source": Path(row["file"]).name}
        order = [("before",base),("after",current)]
        if (turn + idx) % 2: order.reverse()
        pair["order"] = [label for label,_ in order]
        for label,tree in order: pair[label] = compile_one(row,tree)
        report["pairs"].append(pair); save()
        print(pair["source"], round(pair["before"]["seconds"],2),
              round(pair["after"]["seconds"],2),flush=True)
report["median_paired_seconds"] = statistics.median(
    p["after"]["seconds"] - p["before"]["seconds"] for p in report["pairs"])
save()
