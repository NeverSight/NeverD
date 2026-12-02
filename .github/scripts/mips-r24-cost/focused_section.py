"""Localize the cross-fork section latency using exact Release executables and shared libraries."""
import argparse
from contextlib import nullcontext
import fcntl
from itertools import product
import json
import math
import os
from pathlib import Path
import platform
import random
from statistics import median
from tempfile import TemporaryDirectory

import components as io

here = Path(__file__).resolve().parent
dev = "b8aef2e09aec006bb14f1f846777fe03c9a567f4"
candidate = "a732b02f612420d562401869074b002332d0826c"
forks = {"r23": "0ccdf2738499c52055a83cc962cd71bc2356b499",
         "r24": "57cbd6a13f0d5a926416ad79ba38318bc2498637"}
design = ("dev", "candidate", "dev-repeat", "candidate-repeat", "dev-cli", "candidate-cli", "original-ld", "section-ld")


def swap(src, dst):
    if dst.exists() and src.samefile(dst):
        return
    pending = dst.with_name("next-" + dst.name)
    os.link(src, pending)
    pending.replace(dst)


def image(label):
    if label.endswith("-ld"):
        return "dev", "dev"
    cli = label.removesuffix("-repeat").removesuffix("-cli")
    lib = ({"dev": "candidate", "candidate": "dev"}[cli] if label.endswith("-cli") else cli)
    return cli, lib


def compare(rows, after, before, key):
    ratios = [math.log(sum(x[key] for x in r[after].values()) /
                       sum(x[key] for x in r[before].values())) for r in rows]
    width = len(design)
    phases = [ratios[b:b + width] for b in range(0, len(ratios), width)]
    def pct(xs):
        return 100 * math.expm1(median(xs))
    rng = random.Random(928)
    resampled = sorted(pct([v for g in rng.choices(phases, k=len(phases)) for v in g]) for _ in range(5000))
    return {"median_pct": pct(ratios), "block_ci95_pct": [resampled[124], resampled[-125]],
            "phase_pct": [pct(phase) for phase in phases]}


def receipt(directory, project):
    p = directory / "source.json"
    r = io.read(p if p.is_file() else directory / "build.json")
    assert r.get("neverd", r.get("head")) == project
    assert r.get("llvm", r.get("fork")) == forks["r24"]
    for n in ("neverd", io.LIB):
        assert io.digest(directory / n) == r["files"][n]
    return r


def measure(opts):
    dirs = {"dev": opts.dev, "candidate": opts.candidate}
    receipts = {k: receipt(v, dev if k == "dev" else candidate) for k, v in dirs.items()}
    if all("dependencies" in r for r in receipts.values()):
        assert receipts["dev"]["dependencies"] == receipts["candidate"]["dependencies"]
        sdk = [r.get("sdk_info", r.get("sdk")) for r in receipts.values()]
        assert sdk[0] and sdk[0] == sdk[1]
    ld = {"r23": opts.old_linker, "r24": opts.new_linker}
    for k, f in ld.items():
        assert forks[k] in io.checked([f, "--version"]).stdout
    data = io.read(here / "inputs.json")
    rng = random.Random(261202)
    records = []
    with TemporaryDirectory(prefix="mips-section-cost-", dir=opts.output.parent) as name:
        work = Path(name)
        bindir = work / "bin"
        bindir.mkdir()
        for tag, path in ld.items():
            dest = work / "tools" / tag
            dest.mkdir(parents=True)
            os.link(path.resolve(), dest / "ld.lld")
        fixtures = io.cases(work, here / "fixtures.zip", data, work / "tools", "large")
        placements = {}
        for cli, lib in product(dirs, repeat=2):
            directory = bindir
            if opts.placement == "stable":
                directory = work / (cli[0] + lib[0])
                directory.mkdir()
            swap(dirs[cli] / "neverd", directory / "neverd")
            swap(dirs[lib] / io.LIB, directory / io.LIB)
            env = io.environment(directory)
            trace = io.checked([directory / "neverd", "--version"], env={**env, "DYLD_PRINT_LIBRARIES": "1"}).stderr
            assert str(directory / io.LIB) in trace
            placements[cli, lib] = directory, env
        for case, _, _ in fixtures.values():
            os.link(case / "r23-original.elf", case / "input.elf")

        def sample(label, reverse=False):
            cli, lib = image(label)
            directory, env = placements[cli, lib]
            if opts.placement == "switch":
                swap(dirs[cli] / "neverd", directory / "neverd")
                swap(dirs[lib] / io.LIB, directory / io.LIB)
            rows = {}
            for n in sorted(fixtures, reverse=reverse):
                case, manifest, oracle_local = fixtures[n]
                target = case / "published"
                if label.endswith("-ld"):
                    role = label.removesuffix("-ld")
                    tag = "r23" if role == "original" else "r24"
                    cwd = oracle_local[role]
                    target = case / "direct.elf"
                    target.unlink(missing_ok=True)
                    cmd = io.command(work / "tools" / tag / "ld.lld", manifest, role, target)
                else:
                    cwd, tag, role = case, "r24", "section"
                    cmd = [directory / "neverd", "patch", case / "input.elf", "--relink=" + str(case / "manifest.json"),
                           "--mode=section", "--original-linker-path=" + str(work / "tools/r23/ld.lld"),
                           "--linker-path=" + str(work / "tools/r24/ld.lld"), "-o", target]
                rows[n] = io.timed(cmd, cwd, env)
                assert io.digest(target) == data["outputs"][tag][n][role]
            return rows

        for label in design:
            sample(label)
        for phase in range(opts.phases):
            order = rng.sample(design, len(design))
            for row, offset in enumerate(rng.sample(range(len(design)), len(design))):
                treatment = order[offset:] + order[:offset]
                records.append({label: sample(label, (phase + row) % 2 == 1) for label in treatment})
            print("Completed phase", phase + 1, "of", opts.phases, flush=True)
        comparisons = {}
        for after, before in (("candidate", "dev"), ("dev-repeat", "dev"), ("candidate-repeat", "candidate"),
                              ("candidate-cli", "dev"), ("candidate", "dev-cli"),
                              ("dev-cli", "dev"), ("candidate", "candidate-cli")):
            comparisons[after + "/" + before] = {
                key: compare(records, after, before, key) for key in ("cpu", "wall")
            }
    output = dict(head=candidate, dev=dev, forks=forks, source={k: r["files"] for k, r in receipts.items()},
                  linkers={k: io.digest(v) for k,v in ld.items()}, inputs=data["archive"],
                  host=platform.platform(), controller=os.environ.get("GITHUB_SHA"),
                  run=os.environ.get("GITHUB_RUN_ID"), fixture_names=sorted(fixtures),
                  placement=opts.placement, balanced_fixture_order=True, commands=len(records) * len(design) * len(fixtures), phases=opts.phases,
                  comparisons=comparisons, samples=records)
    pending = opts.output.with_suffix(".writing")
    pending.write_text(json.dumps(output, sort_keys=True) + "\n")
    pending.replace(opts.output)
    print(json.dumps(comparisons["candidate/dev"], indent=2), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("dev", "candidate", "old-linker", "new-linker", "output"):
        parser.add_argument("--" + arg, required=True, type=lambda v: Path(v).absolute())
    parser.add_argument("--placement", choices=("stable", "switch"), default="stable")
    parser.add_argument("--phases", type=int, default=8)
    parser.add_argument("--lock", type=Path)
    options = parser.parse_args()
    if options.phases <= 0:
        parser.error("--phases must be positive")
    with (options.lock.open("a+b") if options.lock else nullcontext()) as lock:
        if lock is not None:
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX)
        measure(options)
