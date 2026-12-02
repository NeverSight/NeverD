"""Measure two fork LLD revisions on byte-identical, already executed MIPS fixtures."""
import argparse
import hashlib
import json
import math
import os
import platform
import random
import shutil
import statistics
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
ORDINARY = HERE.parent / "mips-archive-cost"
sys.path.insert(0, str(ORDINARY))
from measure import execute, timed


def digest(file):
    with file.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def inputs(root):
    cases = {}
    for directory in (ORDINARY, HERE):
        archive = directory / "inputs.zip"
        assert digest(archive) == (directory / "inputs.sha256").read_text().strip()
        with ZipFile(archive) as package:
            definitions = json.loads(package.read("inputs.json"))["cases"]
            for name, case in definitions.items():
                dest = root / name
                dest.mkdir()
                for filename, expected in case["inputs"].items():
                    assert Path(filename).name == filename
                    blob = package.read("objects/" + expected)
                    assert hashlib.sha256(blob).hexdigest() == expected
                    (dest / filename).write_bytes(blob)
                cases[name] = case
    assert len(cases) == 50
    return cases


def execute_bitcode_program(name, stage, elf, pie):
    abi, endian = name.split("-")[-2:]
    qemu = {"o32": "mips", "n32": "mipsn32", "n64": "mips64"}[abi]
    cpu = "24Kf" if abi == "o32" else "MIPS64R2-generic"
    proc = subprocess.run(["qemu-" + qemu + ("el" if endian == "le" else ""), "-cpu", cpu, elf],
                          capture_output=True, timeout=30)
    word = 8 if abi == "n64" else 4
    assert proc.returncode == (34 if stage == "original" else 46) and len(proc.stdout) == word and not proc.stderr
    order = "little" if endian == "le" else "big"
    pc = int.from_bytes(proc.stdout, order) - 8
    entry = int.from_bytes(elf.read_bytes()[24:24 + word], order)
    assert pc > entry if pie else pc == entry


def compare(baseline, candidate, root, phases, qemu):
    cases = inputs(root)
    drivers = {}
    for name, source in (("b0", baseline), ("b1", baseline), ("c0", candidate), ("c1", candidate)):
        driver = root / name / ("ld.lld.exe" if os.name == "nt" else "ld.lld")
        driver.parent.mkdir()
        shutil.copy2(source, driver)
        assert digest(driver) == digest(source)
        drivers[name] = driver

    # LLD provides a test-only .comment override. Keep all bytes, including the
    # comment, identical to the previously executed reference when timing.
    os.environ["LLD_VERSION"] = "Linker: LLD 23.0.0 (https://github.com/NeverSight/llvm-project " + \
                                "57cbd6a13f0d5a926416ad79ba38318bc2498637)"
    commands = {}
    orderings = {}
    executions = 0
    rejected = 0
    for name, case in sorted(cases.items()):
        d = root / name
        spec = case["manifest"]
        flags = ["-static", "-pie", "--no-dynamic-linker"] if case["pie"] else ["-static"]
        for stage in ("original", "section", "inplace"):
            objects = list(spec["objects"])
            if stage != "original":
                objects[objects.index(spec["original"])] = spec["replacement"]
            layout = spec["sectionLayout" if stage == "section" else "layout"]
            labels = list(drivers) if case.get("prior", True) else ["c0", "c1"]
            orderings[name, stage] = labels
            for mark in labels:
                dst = d / (mark + ".elf")
                argv = [drivers[mark], *flags, "-T", layout, "-o", dst, *objects]
                commands[name, stage, mark] = (argv, d, dst, case["outputs"][stage])
                timed(argv, d)
                assert digest(dst) == case["outputs"][stage], (name, stage, mark)
            if qemu:
                call = execute_bitcode_program if name.startswith(("full-", "thin-")) else execute
                call(name, stage, dst, case["pie"])
                executions += 1
            if not case.get("prior", True) and stage == "original":
                refused = subprocess.run([baseline, *argv[1:]], cwd=d, capture_output=True, text=True, timeout=30)
                assert refused.returncode and "library.a(adjust.o) is incompatible with start.o" in refused.stderr
                rejected += 1

    rows = []
    rng = random.Random(337)
    for phase in range(phases):
        if phase % 4 == 0:
            orders = {key: rng.sample(values, len(values)) for key, values in orderings.items()}
        for name, stage in rng.sample(list(orders), len(orders)):
            order = orders[name, stage]
            i = phase % len(order)
            primary = order[i:] + order[:i]
            results = {}
            for mark in primary:
                argv, directory, _, _ = commands[name, stage, mark]
                results[mark] = timed(argv, directory)
            for mark in primary:
                _, _, dst, expected = commands[name, stage, mark]
                assert digest(dst) == expected, (name, stage, mark)
            rows.append(dict(phase=phase, name=name, stage=stage, order=primary, values=results))
        print("Phase", phase + 1, "of", phases, flush=True)
    assert rejected == 8 and executions == (150 if qemu else 0)
    return rows, dict(warmups=len(commands), executions=executions, baseline_n32_refusals=rejected)


def estimates(rows, phases):
    result = {}
    for family in ("standard", "allocator", "large", "full", "thin", "all"):
        for stage in ("original", "inplace", "section"):
            group = [r for r in rows if "b0" in r["values"] and r["stage"] == stage and
                     (family == "all" or r["name"].startswith(family + "-"))]
            table = {}
            for label, left, right in (("candidate/baseline", ("c0", "c1"), ("b0", "b1")),
                                       ("baseline-repeat", ("b1",), ("b0",)),
                                       ("candidate-repeat", ("c1",), ("c0",))):
                for metric in ("cpu", "wall"):
                    logs = []
                    for phase in range(phases):
                        values = [r["values"] for r in group if r["phase"] == phase]
                        a = sum(v[k][metric] for k in left for v in values) / len(left)
                        b = sum(v[k][metric] for k in right for v in values) / len(right)
                        if a and b:
                            logs.append(math.log(a / b))
                    estimate = {"usable_phases": len(logs)}
                    if len(logs) == phases:
                        def percentage(xs):
                            return 100 * math.expm1(statistics.median(xs))
                        rng = random.Random(581)
                        draws = sorted(percentage(rng.choices(logs, k=phases)) for _ in range(4000))
                        estimate.update(median_pct=percentage(logs), ci95_pct=[draws[99], draws[-100]])
                    table.setdefault(label, {})[metric] = estimate
            result[family + "/" + stage] = table
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--phases", type=int, default=12)
    parser.add_argument("--qemu", action="store_true")
    args = parser.parse_args()
    assert args.phases >= 8 and args.phases % 4 == 0
    tools = [p.absolute() for p in (args.baseline, args.candidate)]
    revisions = ["57cbd6a13f0d5a926416ad79ba38318bc2498637", "76f4fac4781bfba671631ffabcb21ccd9bd58125"]
    for tool, revision in zip(tools, revisions):
        assert revision in subprocess.check_output([tool, "--version"], text=True)
    with TemporaryDirectory(prefix="link-abi-") as temp:
        rows, counts = compare(*tools, Path(temp), args.phases, args.qemu)
    args.output.mkdir(exist_ok=True, parents=True)
    raw = args.output / "samples.json"
    raw.write_text(json.dumps(rows, separators=(",", ":")) + "\n")
    result = dict(controller=os.environ["GITHUB_SHA"], run=os.environ["GITHUB_RUN_ID"], host=platform.platform(),
                  cpus=os.cpu_count(), drivers={r: digest(t) for r, t in zip(revisions, tools)},
                  fixtures=[digest(d / "inputs.zip") for d in (ORDINARY, HERE)], counts=counts,
                  measured=sum(len(r["values"]) for r in rows), phases=args.phases, samples=digest(raw),
                  estimates=estimates(rows, args.phases))
    (args.output / "summary.json").write_text(json.dumps(result, sort_keys=True, indent=2) + "\n")


if __name__ == "__main__":
    main()
