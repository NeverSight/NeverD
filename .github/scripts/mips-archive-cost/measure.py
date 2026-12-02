"""Measure the fork's ELF linker on identical sparse and dense inputs on the native host."""
import argparse
import ctypes
import hashlib
import json
import math
import os
import platform
import random
import statistics
import subprocess
import sys
import time
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent


def sha(data):
    return hashlib.sha256(data).hexdigest()


def windows_cpu(process):
    from ctypes import wintypes
    get_times = ctypes.windll.kernel32.GetProcessTimes
    get_times.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
    get_times.restype = wintypes.BOOL
    times = [wintypes.FILETIME() for _ in range(4)]
    if not get_times(int(process._handle), *(ctypes.byref(value) for value in times)):
        raise ctypes.WinError()
    # Windows reports kernel and user time for all threads in 100 ns ticks.
    return sum((value.dwHighDateTime << 32) + value.dwLowDateTime for value in times[2:]) * 100


def timed(args, directory):
    start = time.perf_counter_ns()
    with subprocess.Popen(args, cwd=directory, stdout=subprocess.DEVNULL) as proc:
        if os.name == "nt":
            proc.wait(timeout=120)
            cpu = windows_cpu(proc)
        else:
            pid, status, usage = os.wait4(proc.pid, 0)
            assert pid == proc.pid
            proc.returncode = os.waitstatus_to_exitcode(status)
            cpu = round(1e9 * (usage.ru_utime + usage.ru_stime))
        elapsed = time.perf_counter_ns() - start
        if proc.returncode:
            raise subprocess.CalledProcessError(proc.returncode, args)
    return {"cpu": cpu, "wall": elapsed}


def execute(name, stage, elf, pie):
    abi, endian = name.split("-")[-2:]
    machine = {"o32":"mips", "n32":"mipsn32", "n64":"mips64"}[abi]
    emulator = "qemu-" + machine + ("el" if endian == "le" else "")
    cpu = "24Kf" if abi == "o32" else "MIPS64R2-generic"
    result = subprocess.run([emulator, "-cpu", cpu, elf], input=b"G", capture_output=True, timeout=45)
    assert result.returncode == (25 if stage == "original" else 37) and not result.stderr, (name, stage, result)
    if name.startswith("large-"):
        assert result.stdout == b"R"
    else:
        order = "little" if endian == "le" else "big"
        size = 8 if abi == "n64" else 4
        assert len(result.stdout) == size
        entry = int.from_bytes(elf.read_bytes()[24:24 + size], order)
        bias = int.from_bytes(result.stdout, order) - 8 - entry
        assert (bias > 0 and bias % 65536 == 0) if pie else bias == 0


def statistics_by_phase(rows, phases):
    result = {}
    for suite in ("standard", "allocator", "large"):
        for stage in ("original", "section", "inplace"):
            key = f"{suite}/{stage}"
            result[key] = {}
            for metric in ("cpu", "wall"):
                for label, left, right in (("serial/default", ("s0", "s1"), ("d0", "d1")),
                                           ("default-copy/default", ("d1",), ("d0",)),
                                           ("serial-copy/serial", ("s1",), ("s0",))):
                    logs = []
                    for i in range(phases):
                        cells = [r["values"] for r in rows if r["phase"] == i and r["name"].startswith(suite + "-")
                                 and r["stage"] == stage]
                        a = sum(v[n][metric] for v in cells for n in left) / len(left)
                        b = sum(v[n][metric] for v in cells for n in right) / len(right)
                        if a > 0 and b > 0:
                            logs.append(math.log(a / b))
                    # Short Windows samples can use less than one accounting tick.
                    # Report the number of usable phases and retain their raw times.
                    values = {"usable_phases": len(logs)}
                    if len(logs) == phases:
                        convert = lambda samples: 100 * math.expm1(statistics.median(samples))
                        rng = random.Random(237)
                        draws = sorted(convert(rng.choices(logs, k=phases)) for _ in range(4000))
                        values.update(median_pct=convert(logs), phase_ci95_pct=[draws[99], draws[-100]])
                    result[key].setdefault(label, {})[metric] = values
    return result


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--lld", required=True, type=Path)
    cli.add_argument("--output", required=True, type=Path)
    cli.add_argument("--phases", type=int, default=12)
    cli.add_argument("--run-qemu", action="store_true")
    args = cli.parse_args()
    assert args.phases >= 4 and args.phases % 4 == 0
    # The ELF driver is selected by argv[0], including when ld.lld is a symlink.
    linker = args.lld.absolute()
    banner = subprocess.check_output([linker, "--version"], text=True).strip()
    package = HERE / "inputs.zip"
    checksum = sha(package.read_bytes())
    assert checksum == (HERE / "inputs.sha256").read_text().strip()
    rows = []
    labels = ("d0", "d1", "s0", "s1")
    executions = 0
    with TemporaryDirectory(prefix="mips-archive-cost-") as t, ZipFile(package) as archive:
        root = Path(t)
        data = json.loads(archive.read("inputs.json"))
        assert data["fork"] in banner
        assert sha(archive.read("source/musl-1.2.5.tar.gz")) == data["musl_sha256"]
        cases = data["cases"]
        assert len(cases) == 26
        cells = []
        commands = {}
        for name, case in sorted(cases.items()):
            directory = root / name
            directory.mkdir()
            for file, h in case["inputs"].items():
                assert Path(file).name == file
                content = archive.read("objects/" + h)
                assert sha(content) == h
                (directory / file).write_bytes(content)
            spec = case["manifest"]
            out = directory / "linked.elf"
            for stage in ("original", "inplace", "section"):
                cells.append((name, stage))
                objects = list(spec["objects"])
                if stage != "original":
                    objects[objects.index(spec["original"])] = spec["replacement"]
                flags = ["-static", "-pie", "--no-dynamic-linker"] if case["pie"] else ["-static"]
                layout = spec["sectionLayout" if stage == "section" else "layout"]
                for label in labels:
                    argv = [linker, *(["--threads=1"] if label.startswith("s") else []), *flags,
                            "-T", layout, "-o", out, *objects]
                    commands[(name, stage, label)] = argv
                    timed(argv, directory)
                    assert sha(out.read_bytes()) == case["outputs"][stage], (name, stage, label)
                if args.run_qemu:
                    execute(name, stage, out, case["pie"])
                    executions += 1
        rng = random.Random(803)
        for phase in range(args.phases):
            if phase % 4 == 0:
                orders = {c: rng.sample(labels, 4) for c in cells}
            for name, stage in rng.sample(cells, len(cells)):
                directory = root / name
                base = orders[(name, stage)]
                k = phase % 4
                order = base[k:] + base[:k]
                results = {}
                for label in order:
                    results[label] = timed(commands[(name, stage, label)], directory)
                    assert sha((directory / "linked.elf").read_bytes()) == cases[name]["outputs"][stage]
                rows.append(dict(phase=phase, name=name, stage=stage, order=order, values=results))
            print("Finished phase", phase + 1, "of", args.phases, flush=True)
    assert len(rows) * 4 == args.phases * 312 and executions == (78 if args.run_qemu else 0)
    raw = args.output.with_name("samples.json")
    raw.write_text(json.dumps(rows, separators=(",", ":")) + "\n")
    result = dict(head=data["head"], fork=data["fork"], inputs=checksum, host=platform.platform(),
                  controller=os.environ.get("GITHUB_SHA"), run=os.environ.get("GITHUB_RUN_ID"), lld=banner,
                  linker_sha256=sha(linker.read_bytes()), phases=args.phases, cpu_count=os.cpu_count(),
                  measured_commands=len(rows)*4, warmup_commands=312, matching_programs=len(cells),
                  qemu_programs=executions, sample_sha256=sha(raw.read_bytes()),
                  results=statistics_by_phase(rows, args.phases))
    args.output.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")


if __name__ == "__main__":
    main()
