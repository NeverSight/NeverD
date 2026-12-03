"""Compare two complete release consumers with equal execution counts and private installation files."""
import argparse
import itertools
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import sys
from tempfile import TemporaryDirectory

from attribute import MODES, ORDERS
from command_time import Clock
from measure import read, write
from release_clients import bind, build_clients
from staged_reader import fetch_libraries, prepare
from stock_lld import CLIENT, EXE, NEW, OLD, digest

HERE = Path(__file__).resolve().parent
CELLS = {"a": ("old", "r25"), "b": ("eager", "candidate"),
         "c": ("old", "r25"), "d": ("eager", "candidate")}
COHORTS = ("retained", "matching")


def install(slots, clients, drivers, rotation):
    bindings = []
    filenames = ["neverd" + EXE, "ld.lld" + EXE,
                 "neverd.dll" if EXE else "libneverd.dylib" if sys.platform == "darwin" else "libneverd.so"]
    for i, cell in enumerate(rotation):
        client, driver = CELLS[cell]
        slot = slots[i]
        for path in slot.iterdir():
            path.unlink()
        for path in clients[client].iterdir():
            shutil.copy2(path, slot / path.name)
        shutil.copy2(drivers[driver], slot / filenames[1])
        binding = {"cell": cell, "slot": i, "library": bind(slot),
                   "client": digest(slot / filenames[0]), "driver": digest(slot / filenames[1])}
        assert binding["library"] == digest(clients[client] / filenames[2])
        assert binding["client"] == digest(clients[client] / filenames[0])
        assert binding["driver"] == digest(drivers[driver])
        bindings.append(binding)
    for name in filenames:
        for first, second in itertools.combinations(slots, 2):
            assert not (first / name).samefile(second / name)
    return bindings


def interval(values):
    rng = random.Random(188061)
    draws = sorted(statistics.median(rng.choices(values, k=len(values))) for _ in range(4096))
    return {"ms": statistics.median(values), "ci95_ms": [draws[102], draws[-103]]}


def contrasts(times, metric):
    a, b, c, d = (times[cell][metric] / 1e6 for cell in "abcd")
    return {"release": (b + d - a - c) / 2, "same-r25": c - a, "same-r26": d - b}


def effects(rows, phases):
    result = {}
    for cohort, size, mode, kind, metric in itertools.product(
        COHORTS, ("small", "large"), MODES, ("all", "native", "full", "thin"), ("cpu", "wall")
    ):
        group = [r for r in rows if (r["cohort"], r["size"], r["mode"]) == (cohort, size, mode)
                 and (kind == "all" or r["case"].endswith("/" + kind))]
        contrast = {}
        for phase in range(phases):
            contrasts_in_phase = [contrasts(r["times"], metric) for r in group if r["phase"] == phase]
            assert len(contrasts_in_phase) == (18 if kind == "all" else 6)
            for name in contrasts_in_phase[0]:
                contrast.setdefault(name, []).append(statistics.mean(v[name] for v in contrasts_in_phase))
        for name, values in contrast.items():
            result["/".join((cohort, size, mode, kind, metric, name))] = interval(values)
    return result


def select_directory(slot):
    if not EXE:
        os.environ["DYLD_LIBRARY_PATH" if sys.platform == "darwin" else "LD_LIBRARY_PATH"] = str(slot)


def measure(products, clients, drivers, libraries=None, smoke=False):
    products.mkdir(parents=True, exist_ok=True)
    clock = Clock()
    calibration = clock.check(products)
    rows, startup, bindings = [], [], []
    warmups = 0
    rng = random.Random(195144)
    with TemporaryDirectory(prefix="neverd-balanced-release-") as raw:
        root = Path(raw)
        libs = libraries or fetch_libraries(root)
        refs = {key: prepare(root / key / "inputs", root / key / "direct", drivers, libs, key)
                for key in ("r25", "candidate")}
        assert set(refs["r25"]) == set(refs["candidate"]) and len(refs["r25"]) == 72
        keys = sorted((cohort, *key) for cohort in COHORTS for key in refs["r25"])
        if smoke:
            keys = [k for k in keys if k[1] in ("o32-le/native", "n32-be/full")]
        ranks = {key: n for n, key in enumerate(keys)}
        slots = [root / ("slot" + str(i)) for i in range(4)]
        for slot in slots:
            slot.mkdir()
        rotations = ("abcd",) if smoke else ("abcd", "bcda", "cdab", "dabc")
        for epoch, rotation in enumerate(rotations):
            bindings.extend(dict(epoch=epoch, **b) for b in install(slots, clients, drivers, rotation))
            for j in range(-1, 1 if smoke else 3):
                for case in rng.sample(keys, len(keys)):
                    cohort, tag, mode, size = case
                    order = ORDERS[(ranks[case] + epoch + j) % 4]
                    times = {}
                    for cell in order:
                        reader, driver = CELLS[cell]
                        producer = "candidate" if cohort == "matching" and driver == "candidate" else "r25"
                        directory, args, dest, expected = refs[producer][tag, mode, size][driver]
                        slot = slots[rotation.index(cell)]
                        select_directory(slot)
                        times[cell] = clock.measure([slot / ("neverd" + EXE), *args,
                                                     "--linker-path=" + str(slot / ("ld.lld" + EXE))], directory)
                        assert (not EXE or times[cell]["processes"] == 3) and digest(dest) == expected
                        if j == -1 and epoch == 0:
                            out = products / cohort / size / cell / tag
                            out.mkdir(parents=True, exist_ok=True)
                            shutil.copy2(dest, out / (mode + ".elf"))
                            if not (out / "original.elf").exists():
                                shutil.copy2(directory / "original.elf", out / "original.elf")
                    if j < 0:
                        warmups += 4
                    else:
                        rows.append(dict(cohort=cohort, size=size, mode=mode, case=tag,
                                         phase=3 * epoch + j, order=order, rotation=rotation, times=times))
            for j in range(1 if smoke else 12):
                for i, program in enumerate(("neverd", "ld.lld")):
                    order = ORDERS[(epoch + j + i) % 4]
                    times = {}
                    for cell in order:
                        slot = slots[rotation.index(cell)]
                        select_directory(slot)
                        times[cell] = clock.measure([slot / (program + EXE), "--version"], slot)
                        assert not EXE or times[cell]["processes"] == 1
                    startup.append(dict(program=program, epoch=epoch, sample=j, order=order, times=times))
            print("Completed balanced rotation", rotation, flush=True)
    for original in products.glob("*/*/*/*/*/original.elf"):
        write(original.with_name("hashes.json"),
              {mode: digest(original.with_name(mode + ".elf")) for mode in ("original", *MODES)})
    assert len(rows) * 4 == (64 if smoke else 6912)
    assert warmups == (64 if smoke else 2304)
    assert len(startup) * 4 == (8 if smoke else 384)
    write(products / "timings.json", rows)
    write(products / "startup.json", startup)
    host = dict(platform=platform.platform(), processor=platform.processor())
    if sys.platform.startswith("linux"):
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            name, _, value = line.partition(":")
            if name.strip() in ("model name", "cpu family", "stepping", "microcode", "cache size"):
                host.setdefault(name.strip(), value.strip())
    write(products / "measurement.json",
          dict(host=host, fork={"old": OLD, "new": NEW}, consumer=CLIENT, matrix=CELLS,
               controller=os.environ.get("GITHUB_SHA"), replica=os.environ.get("BALANCED_REPLICA", "local"),
               bindings=bindings, commands=len(rows)*4, warmups=warmups, calibration=calibration,
               retained=digest(HERE / "inputs.zip"), fresh=digest(HERE / "fresh.zip"),
               raw=digest(products / "timings.json"), startup=digest(products / "startup.json"),
               results={} if smoke else effects(rows, 12)))


def execute(path):
    sys.path.insert(0, str(Path.cwd() / "scripts"))
    import check_mips_elf_relink as relink
    import check_mips_relink_float_archive as fixture

    observed = {}
    for directory in sorted(path.glob("balanced-*")):
        evidence = read(directory / "measurement.json")
        assert evidence["commands"] == 6912 and evidence["warmups"] == 2304
        assert digest(directory / "timings.json") == evidence["raw"]
        assert digest(directory / "startup.json") == evidence["startup"]
        cases = {}
        for ref in sorted(directory.glob("*/*/*/*/*/hashes.json")):
            group = ref.parent
            key = group.relative_to(directory).as_posix()
            cohort, size, cell, tag, kind = key.split("/")
            assert cohort in COHORTS and size in ("small", "large") and cell in CELLS and kind in fixture.ENCODINGS
            abi, endian = tag.split("-")
            cases[key] = fixture.execute(relink.Profile(abi, endian == "le"), group, read(ref))
        assert len(cases) == 288
        observed[directory.name] = cases
    assert set(observed) == {"balanced-linux-1", "balanced-linux-2", "balanced-windows-1"}
    write(path / "execution.json", observed)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--execute", type=Path)
    args = parser.parse_args()
    if args.execute:
        execute(args.execute)
    else:
        build_clients()
        drivers = {k: Path("drivers", k, "ld.lld" + EXE).resolve() for k in ("r25", "candidate")}
        assert all(digest(f) == read(Path("products/toolchains.json"))[k]["hash"] for k, f in drivers.items())
        clients = {k: Path("release-clients", k).resolve() for k in ("old", "eager")}
        measure(Path("products").resolve(), clients, drivers)
