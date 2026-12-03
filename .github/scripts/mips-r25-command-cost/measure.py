"""Compare the public retained-input CLI with two unmodified LLD versions and an identical-binary control."""
import argparse
import hashlib
import itertools
import json
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from command_time import Clock
from stock_lld import CLIENT, EXE, NEW, OLD, digest

HERE = Path(__file__).resolve().parent
MODES = ("section", "inplace")


def write(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def read(path):
    return json.loads(path.read_bytes())


def direct(driver, manifest, mode, output, directory):
    objects = list(manifest["objects"])
    if mode != "original":
        objects[objects.index(manifest["original"])] = manifest["replacement"]
    script = manifest["sectionLayout" if mode == "section" else "layout"]
    subprocess.run([driver, "-static", "-T", script, "-o", output, *objects], cwd=directory, check=True)
    return digest(output)


def prepare(base, candidate, cli, product, temp):
    archive = HERE / "inputs.zip"
    expected, name = (HERE / "inputs.sha256").read_text().split()
    assert name == archive.name and expected == digest(archive)
    cells = {}
    with ZipFile(archive) as inputs:
        data = json.loads(inputs.read("inputs.json"))
        assert data["revision"] == OLD and len(data["cases"]) == 18
        for name, case in sorted(data["cases"].items()):
            work = temp / name
            work.mkdir(parents=True)
            for filename, value in case["inputs"].items():
                assert Path(filename).name == filename
                blob = inputs.read("objects/" + value)
                assert hashlib.sha256(blob).hexdigest() == value
                (work / filename).write_bytes(blob)
            spec = case["manifest"]
            write(work / "build.json", spec)
            old = product / "r25" / name
            new = product / "candidate" / name
            for d in (old, new):
                d.mkdir(parents=True)
            original = old / "original.elf"
            old_hashes = {"original": direct(base, spec, "original", original, work)}
            new_hashes = dict(old_hashes)
            shutil.copy2(original, new / original.name)
            for mode in MODES:
                old_hashes[mode] = direct(base, spec, mode, old / (mode + ".elf"), work)
                new_hashes[mode] = direct(candidate, spec, mode, new / (mode + ".elf"), work)
                out = work / "updated.elf"
                command = [cli, "patch", original, "--relink=build.json", "--mode=" + mode,
                           "--original-linker-path=" + str(base), "-o", out]
                cells[name, mode] = (work, command, out, {"a": old_hashes[mode], "b": new_hashes[mode], "d": old_hashes[mode]})
            if old_hashes != case["reference"]:
                raise ValueError((name, "host r25 reference", old_hashes, case["reference"]))
            write(old / "hashes.json", old_hashes)
            write(new / "hashes.json", new_hashes)
    return cells, expected


def summarize(rows):
    results = {}
    for mode in MODES:
        for kind in ("all", "native", "full", "thin"):
            selected = [row for row in rows if row["mode"] == mode and (kind == "all" or row["case"].endswith("/" + kind))]
            for metric in ("cpu", "wall"):
                for trial in ("candidate-minus-baseline", "identical-control"):
                    phases = []
                    for phase in sorted({row["phase"] for row in selected}):
                        pairs = [r["times"] for r in selected if r["phase"] == phase]
                        changes = [(q["b"][metric] - (q["a"][metric] + q["d"][metric]) / 2) if trial == "candidate-minus-baseline"
                                   else (q["d"][metric] - q["a"][metric]) for q in pairs]
                        phases.append(statistics.mean(changes) / 1e6)
                    rng = random.Random(42331)
                    sample = sorted(statistics.median(rng.choices(phases, k=len(phases))) for _ in range(4096))
                    results["/".join((mode, kind, metric, trial))] = dict(ms=statistics.median(phases), ci95_ms=[sample[102], sample[-103]])
    return results


def measure(base, candidate, cli, product, smoke):
    product.mkdir(parents=True, exist_ok=True)
    # LLD selects its driver from argv[0], including a symlink named ld.lld.
    base, candidate, cli = (p.absolute() for p in (base, candidate, cli))
    assert all(p.is_file() for p in (base, candidate, cli))
    for driver, rev in ((base, OLD), (candidate, NEW)):
        assert rev in subprocess.check_output([driver, "--version"], text=True)
    clock = Clock()
    calibration = clock.check(product)
    rows = []
    warmups = 0
    rng = random.Random(482631)
    with TemporaryDirectory(prefix="MIPS stock LLD ") as tmp:
        temp = Path(tmp)
        cells, inputs = prepare(base, candidate, cli, product, temp)
        slots = [temp / str(i) / ("ld.lld" + EXE) for i in range(3)]
        for slot in slots:
            slot.parent.mkdir()
        phases = 1 if smoke else 12
        rotations = ("abd",) if smoke else ("abd", "bda", "dab")
        for epoch, rotation in enumerate(rotations):
            for slot, label in zip(slots, rotation):
                src = candidate if label == "b" else base
                shutil.copy2(src, slot)
                assert digest(src) == digest(slot)
            for phase in range(-1, phases):
                if phase <= 0 or phase % 6 == 0:
                    orders = {c: rng.sample(list(itertools.permutations("abd")), 6) for c in cells}
                for case in rng.sample(list(cells), len(cells)):
                    directory, command, output, expected = cells[case]
                    sequence = orders[case][phase % 6]
                    times = {}
                    for label in sequence:
                        times[label] = clock.measure([*command, "--linker-path=" + str(slots[rotation.index(label)])], directory)
                        assert digest(output) == expected[label], (case, label)
                        if os.name == "nt" and times[label]["processes"] < 3:
                            raise ValueError(("incomplete CLI or LLD CPU attribution", times[label]))
                    if phase >= 0:
                        rows.append(dict(case=case[0], mode=case[1], phase=epoch * phases + phase,
                                         slots=rotation, order="".join(sequence), times=times))
                    else:
                        warmups += 3
            print("Finished LLD path rotation", epoch + 1, flush=True)
    expected_count = 108 if smoke else 3888
    assert len(rows) * 3 == expected_count
    data = product / "timings.json"
    write(data, rows)
    write(product / "measurement.json", dict(old=OLD, candidate=NEW, consumer=CLIENT, cli=digest(cli),
          lld=[digest(base), digest(candidate)], inputs=inputs, raw=digest(data), calibration=calibration,
          commands=expected_count, warmups=warmups, host=platform.platform(), controller=os.environ.get("GITHUB_SHA"),
          identical_control="a,d", phases=len(rotations) * phases, results=summarize(rows)))


def execute(artifacts):
    sys.path.insert(0, str(Path.cwd() / "scripts"))
    import check_mips_elf_relink as relink
    import check_mips_relink_float_archive as fixture
    reports = {}
    for host in ("Linux", "Windows"):
        directory = artifacts / ("cost-" + host)
        records = {}
        tools = read(directory / "toolchains.json")
        report = read(directory / "measurement.json")
        assert report["lld"] == [tools[k]["hash"] for k in ("r25", "candidate")]
        assert report["raw"] == digest(directory / "timings.json") and report["commands"] == 3888
        for tool in ("r25", "candidate"):
            for abi in relink.ABIS:
                for little in (False, True):
                    profile = relink.Profile(abi, little)
                    for enc in fixture.ENCODINGS:
                        key = f"{tool}/{profile.name}/{enc}"
                        p = directory / key
                        records[key] = fixture.execute(profile, p, read(p / "hashes.json"))
        assert len(records) == 36
        reports[host] = records
    write(artifacts / "execution.json", reports)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--base", type=Path, default=Path("drivers/r25/ld.lld" + EXE))
    ap.add_argument("--candidate", type=Path, default=Path("drivers/candidate/ld.lld" + EXE))
    ap.add_argument("--cli", type=Path, default=Path("consumer/build-check/bin/neverd" + EXE))
    ap.add_argument("--output", type=Path, default=Path("products"))
    ap.add_argument("--smoke", action="store_true")
    ap.add_argument("--execute", type=Path)
    options = ap.parse_args()
    if options.execute:
        execute(options.execute)
    else:
        measure(options.base, options.candidate, options.cli, options.output.resolve(), options.smoke)
