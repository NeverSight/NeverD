"""Separate whole-process costs from LLD phases on stable, exchanged driver paths."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "mips-lto-cost"))
from compare import digest, inputs, timed

PARENT = "57cbd6a13f0d5a926416ad79ba38318bc2498637"
STAGES = ("original", "section", "inplace")


def link(driver, directory, case, stage, traced):
    spec = case["manifest"]
    flags = ["-static", "-pie", "--no-dynamic-linker"] if case["pie"] else ["-static"]
    args = list(spec["objects"])
    if stage != "original":
        args[args.index(spec["original"])] = spec["replacement"]
    script = spec["sectionLayout" if stage == "section" else "layout"]
    out = directory / "current.elf"
    if traced:
        flags += ["--time-trace=trace.json", "--time-trace-granularity=0"]
    result = timed([driver, *flags, "-T", script, "-o", out, *args], directory)
    assert digest(out) == case["outputs"][stage]
    if traced:
        events = json.loads((directory / "trace.json").read_bytes())["traceEvents"]
        totals = {e["name"][6:]: e["dur"] for e in events
                  if e.get("ph") == "X" and e["name"].startswith("Total ")}
        assert {"ExecuteLinker", "Parse input files", "Load input files"} <= totals.keys()
        if directory.name.startswith(("full-", "thin-")):
            assert "LTO" in totals
        result["totals_us"] = totals
    return result


def compare(paths, out, rounds, smoke):
    os.environ["LLD_VERSION"] = "Linker: LLD 23.0.0 (https://github.com/NeverSight/llvm-project " + PARENT + ")"
    drivers = {k: digest(v) for k, v in paths.items()}
    assert drivers["b"] != drivers["c"]
    rows = []
    rng = random.Random(1703)
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        cases = inputs(root)
        cases = {name: c for name, c in cases.items() if name.startswith(("standard-", "full-", "thin-"))
                 and name.endswith(("o32-be", "n64-le")) and c.get("prior", True)}
        assert len(cases) == 12
        if smoke:
            cases = {k: v for k, v in cases.items() if k.endswith("fixed-o32-be")}
        cells = [(n, stage) for n in sorted(cases) for stage in STAGES]
        slots = [root / str(i) / "ld.lld" for i in range(4)]
        for s in slots:
            s.parent.mkdir()
            s.touch(mode=0o755)
        inodes = [s.stat().st_ino for s in slots]
        assert len(set(inodes)) == 4
        # Each revision occupies each pair of physical files equally, including the
        # first and last epochs. Every invocation writes the same destination.
        for epoch, contents in enumerate(("bccb", "cbbc", "cbbc", "bccb") if not smoke else ("bccb",)):
            for source, slot in zip(contents, slots):
                shutil.copyfile(paths[source], slot)
                slot.chmod(0o755)
                assert digest(slot) == drivers[source]
            assert [s.stat().st_ino for s in slots] == inodes
            for trace in (False, True):
                for n, stage in cells:
                    for slot in slots:
                        link(slot, root / n, cases[n], stage, trace)
                for base in range(rounds):
                    mixed = rng.sample(cells, len(cells))
                    for n, stage in mixed:
                        sequence = list(range(4))
                        seed = int.from_bytes(hashlib.sha256(f"{epoch}/{trace}/{n}/{stage}/{base//4}".encode()).digest()[:8], "little")
                        random.Random(seed).shuffle(sequence)
                        offset = base % 4
                        sequence = sequence[offset:] + sequence[:offset]
                        samples = [link(slots[i], root / n, cases[n], stage, trace) for i in sequence]
                        rows.append(dict(epoch=epoch, round=base, case=n, stage=stage, traced=trace,
                                         order=sequence, revisions=contents, values=samples))
    out.mkdir(parents=True, exist_ok=True)
    meta = dict(drivers=drivers, rounds=rounds, cases=len(cases), measured=len(rows)*4,
                controller=os.environ.get("GITHUB_SHA"), run=os.environ.get("GITHUB_RUN_ID"))
    (out / "phase-rows.json").write_text(json.dumps(rows, separators=(",", ":")) + "\n")
    meta["samples"] = digest(out / "phase-rows.json")
    (out / "phase-meta.json").write_text(json.dumps(meta, indent=2) + "\n")
    print(meta, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for arg in ("baseline", "candidate", "output"):
        parser.add_argument("--" + arg, type=Path, required=True)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    compare({"b": args.baseline.resolve(), "c": args.candidate.resolve()}, args.output,
            1 if args.smoke else 4, args.smoke)
