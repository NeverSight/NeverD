"""Measure producer/reader pairs for the same source programs using complete NeverD commands."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from command_time import Clock
from measure import direct, read, write
from stock_lld import CLIENT, EXE, NEW, OLD, digest

HERE = Path(__file__).resolve().parent
PAIRS = {"a": ("r25", "r25"), "b": ("r25", "candidate"),
         "c": ("candidate", "r25"), "d": ("candidate", "candidate")}
ORDERS = ("abdc", "bcad", "cdba", "dacb")
MODES = ("section", "inplace")


def prepare(temp, products, drivers, cli):
    cells = {}
    checked_inputs = {}
    for label, archive in (("r25", "inputs.zip"), ("candidate", "fresh.zip")):
        package = HERE / archive
        expected, name = package.with_suffix(".sha256").read_text().split()
        assert name == archive and digest(package) == expected
        checked_inputs[label] = expected
        with ZipFile(package) as source:
            metadata = json.loads(source.read("inputs.json"))
            assert metadata["revision"] == {"r25": OLD, "candidate": NEW}[label]
            assert len(metadata["cases"]) == 18
            for name, record in sorted(metadata["cases"].items()):
                work = temp / label / name
                work.mkdir(parents=True)
                for filename, identity in record["inputs"].items():
                    data = source.read("objects/" + identity)
                    assert Path(filename).name == filename and hashlib.sha256(data).hexdigest() == identity
                    (work / filename).write_bytes(data)
                spec = record["manifest"]
                write(work / "build.json", spec)
                original = work / "original.elf"
                original_hash = direct(drivers[label], spec, "original", original, work)
                for pair, (producer, reader) in PAIRS.items():
                    if producer != label:
                        continue
                    output = products / pair / name
                    output.mkdir(parents=True)
                    shutil.copyfile(original, output / original.name)
                    hashes = {"original": original_hash}
                    for mode in MODES:
                        result = work / "observed.elf"
                        hashes[mode] = direct(drivers[reader], spec, mode, output / (mode + ".elf"), work)
                        command = [cli, "patch", original, "--relink=build.json", "--mode=" + mode,
                                   "--original-linker-path=" + str(drivers[label]), "-o", result]
                        cells.setdefault((name, mode), {})[pair] = work, command, result, hashes[mode]
                    write(output / "hashes.json", hashes)
    assert len(cells) == 36 and all(row.keys() == PAIRS.keys() for row in cells.values())
    return cells, checked_inputs


def summarize(rows, phases):
    result = {}
    for mode in MODES:
        for subgroup in ("all", "native", "full", "thin"):
            selected = [row for row in rows if row["mode"] == mode
                        and (subgroup == "all" or row["case"].endswith("/" + subgroup))]
            for metric in ("cpu", "wall"):
                by_phase = []
                for phase in range(phases):
                    samples = [row["times"] for row in selected if row["phase"] == phase]
                    assert len(samples) == (18 if subgroup == "all" else 6)
                    by_phase.append({k: statistics.mean(v[k][metric] for v in samples) / 1e6 for k in PAIRS})
                terms = {
                    "old-input-new-reader": lambda x: x["b"] - x["a"],
                    "new-input-new-reader": lambda x: x["d"] - x["c"],
                    "matched-toolchains": lambda x: x["d"] - x["a"],
                    "reader-producer-interaction": lambda x: ((x["b"] - x["a"]) - (x["d"] - x["c"])) / 2,
                }
                for name, fn in terms.items():
                    values = [fn(phase) for phase in by_phase]
                    rng = random.Random(261204)
                    distribution = sorted(statistics.median(rng.choices(values, k=len(values))) for _ in range(4096))
                    result["/".join((mode, subgroup, metric, name))] = {
                        "ms": statistics.median(values), "ci95_ms": [distribution[102], distribution[-103]]}
    return result


def measure(smoke):
    products = Path("products").resolve()
    products.mkdir(exist_ok=True)
    drivers = {name: Path("drivers", name, "ld.lld" + EXE).resolve() for name in ("r25", "candidate")}
    cli = Path("consumer/build-check/bin/neverd" + EXE).resolve()
    tools = read(products / "toolchains.json")
    assert all(digest(driver) == tools[key]["hash"] for key, driver in drivers.items())
    assert "LLVM_OVERRIDE_PRODUCER" not in os.environ
    clock = Clock()
    calibration = clock.check(products)
    rng = random.Random(260403)
    measured = []
    warmups = 0
    with TemporaryDirectory(prefix="MIPS producer and reader ") as raw:
        temp = Path(raw)
        cells, inputs = prepare(temp, products, drivers, cli)
        slots = [temp / str(i) / ("ld.lld" + EXE) for i in range(4)]
        for slot in slots:
            slot.parent.mkdir()
        epochs = ("abcd",) if smoke else ("abcd", "bcda", "cdab", "dabc")
        count = 1 if smoke else 8
        for epoch, rotation in enumerate(epochs):
            for slot, pair in zip(slots, rotation):
                driver = drivers[PAIRS[pair][1]]
                shutil.copy2(driver, slot)
                assert digest(slot) == digest(driver)
            for j in range(-1, count):
                for case in rng.sample(list(cells), len(cells)):
                    if j < 0:
                        order = ORDERS[0]
                    else:
                        order = ORDERS[(j + sorted(cells).index(case) + epoch) % 4]
                    times = {}
                    for pair in order:
                        work, command, result, expected = cells[case][pair]
                        times[pair] = clock.measure([*command, "--linker-path=" + str(slots[rotation.index(pair)])], work)
                        assert digest(result) == expected and (os.name != "nt" or times[pair]["processes"] >= 3)
                    if j < 0:
                        warmups += len(order)
                    else:
                        measured.append(dict(case=case[0], mode=case[1], phase=count*epoch+j,
                                             slots=rotation, order=order, times=times))
            print("Completed path rotation", rotation, flush=True)
    phases = len(epochs) * count
    raw = products / "timings.json"
    write(raw, measured)
    write(products / "measurement.json", dict(old=OLD, new=NEW, consumer=CLIENT, cli=digest(cli),
         drivers={k: digest(v) for k, v in drivers.items()}, packages=inputs, raw=digest(raw),
         calibration=calibration, host=platform.platform(), controller=os.environ.get("GITHUB_SHA"),
         phases=phases, warmups=warmups, commands=len(measured)*4, results=summarize(measured, phases)))


def execute(directory):
    sys.path.insert(0, str(Path.cwd() / "scripts"))
    import check_mips_elf_relink as relink
    import check_mips_relink_float_archive as fixture
    result = {}
    for host in ("Linux", "Windows"):
        product = directory / ("cost-" + host)
        status = read(product / "measurement.json")
        assert status["raw"] == digest(product / "timings.json") and status["commands"] == 4608
        tests = {}
        for pair in PAIRS:
            for abi in relink.ABIS:
                for little in (False, True):
                    p = relink.Profile(abi, little)
                    for encoding in fixture.ENCODINGS:
                        key = f"{pair}/{p.name}/{encoding}"
                        folder = product / key
                        tests[key] = fixture.execute(p, folder, read(folder / "hashes.json"))
        assert len(tests) == 72
        result[host] = tests
    write(directory / "execution.json", result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--execute", type=Path)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    if args.execute:
        execute(args.execute)
    else:
        measure(args.smoke)
