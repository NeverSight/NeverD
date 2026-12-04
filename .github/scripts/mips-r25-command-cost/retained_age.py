"""Cross two retained Clang producers with two native Release clients and linkers."""
import argparse
import itertools
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import subprocess
import sys
import tarfile
from tempfile import TemporaryDirectory
from zipfile import ZipFile

import balanced_release as balanced
from command_time import Clock
from measure import direct, read, write
from stock_lld import CLIENT, EXE, NEW, OLD, PACKAGES, digest

HERE = Path(__file__).resolve().parent
AGES = {"a": "r24", "b": "r24", "c": "r25", "d": "r25"}
KITS = {"a": ("old", "r25"), "b": ("stock", "candidate"),
        "c": ("old", "r25"), "d": ("stock", "candidate")}
REVS = {"r24": "57cbd6a13f0d5a926416ad79ba38318bc2498637", "r25": OLD}
INPUTS = {"r24": ("inputs-r24.zip", "2ad1c126cd996ada8d008b9f6ff0d4aff2f197960fa71a1bcd19cb40b78d5133"),
          "r25": ("inputs.zip", "0393ed873dd4599850018f1136992cfff01490c0235bdd357482baafa5fbecca")}
STOCK = "6e3f6f967a20179399c32ee34edd2d4e138b64f3"
MODES = ("section", "inplace")


def prepare(tmp, dest, drivers):
    import json
    jobs = {}
    for age, (filename, checksum) in INPUTS.items():
        path = HERE / filename
        assert digest(path) == checksum
        with ZipFile(path) as archive:
            data = json.loads(archive.read("inputs.json"))
            assert data["revision"] == REVS[age] and len(data["cases"]) == 18
            for tag, recipe in sorted(data["cases"].items()):
                folder = tmp / age / tag
                folder.mkdir(parents=True)
                manifest = recipe["manifest"]
                write(folder / "build.json", manifest)
                for name, expected in recipe["inputs"].items():
                    assert Path(name).name == name
                    (folder / name).write_bytes(archive.read("objects/" + expected))
                    assert digest(folder / name) == expected
                original = folder / "original.elf"
                assert direct(drivers["r25"], manifest, "original", original, folder) == recipe["reference"]["original"]
                for cell, producer in AGES.items():
                    if producer != age:
                        continue
                    group = dest / cell / tag
                    group.mkdir(parents=True)
                    shutil.copy2(original, group / "original.elf")
                    hashes = {"original": digest(original)}
                    for mode in MODES:
                        expected = direct(drivers[KITS[cell][1]], manifest, mode, group / (mode + ".elf"), folder)
                        hashes[mode] = expected
                        args = ["patch", original, "--relink=build.json", "--mode=" + mode,
                                "--original-linker-path=" + str(drivers["r25"]), "-o", folder / "published.elf"]
                        jobs[cell, tag, mode] = (folder, args, expected)
                    write(group / "hashes.json", hashes)
    return jobs


def effects(rows):
    result = {}
    for kind, mode, metric in itertools.product(("all", "native", "full", "thin"), MODES, ("cpu", "wall")):
        grouped = {"same-r24-inputs": [], "immediate-r25-upgrade": [],
                   "rotated-producer-and-updater": [], "producer-interaction": []}
        for phase in range(24):
            group = [r for r in rows if r["phase"] == phase and r["mode"] == mode
                     and (kind == "all" or r["tag"].endswith("/" + kind))]
            assert len(group) == (18 if kind == "all" else 6)
            deltas = {name: [] for name in grouped}
            for row in group:
                a, b, c, d = [row["times"][k][metric] / 1e6 for k in "abcd"]
                for key, value in zip(deltas, (b-a, d-c, d-a, (d-c)-(b-a))):
                    deltas[key].append(value)
            for key, values in deltas.items():
                grouped[key].append(statistics.mean(values))
        for key, values in grouped.items():
            result["/".join((kind, mode, metric, key))] = balanced.interval(values)
    return result


def measure(tools, dest, smoke=False):
    info = read(tools / "products/clients.json")
    kit = read(tools / "products/toolchains.json")
    driver_paths = {k: (tools / "drivers" / k / ("ld.lld" + EXE)).resolve() for k in ("r25", "candidate")}
    clients = {k: (tools / "release-clients" / k).resolve() for k in ("old", "stock")}
    for key, rev, source, package in (("old", OLD, CLIENT, 1), ("stock", NEW, STOCK, 2)):
        record = info["clients"][key]
        assert record["revision"] == rev and record["source"] == source
        assert record["package"] == PACKAGES[platform.system()][package]
        assert all(digest(clients[key] / name) == v for name, v in record["files"].items())
    for key, rev in (("r25", OLD), ("candidate", NEW)):
        driver = driver_paths[key]
        assert kit[key]["hash"] == digest(driver) and kit[key]["revision"] == rev
        assert rev in subprocess.check_output([driver, "--version"], text=True)
    assert not {"LLVM_OVERRIDE_PRODUCER", "LLVM_FORCE_VC_REVISION", "LLD_VERSION"} & os.environ.keys()
    balanced.CELLS = KITS
    dest.mkdir(parents=True, exist_ok=True)
    clock = Clock()
    calibration = clock.check(dest)
    rng = random.Random(741964)
    rows, startup, bindings = [], [], []
    warmups = 0
    with TemporaryDirectory(prefix="neverd-two-producers-") as raw:
        tmp = Path(raw)
        slots = [tmp / ("slot" + str(i)) for i in range(4)]
        for slot in slots:
            slot.mkdir()
        jobs = prepare(tmp, dest, driver_paths)
        keys = sorted({(tag, mode) for _, tag, mode in jobs})
        assert len(keys) == 36
        if smoke:
            keys = [k for k in keys if k[0] in ("n32-be/full", "o32-le/native")]
        ranks = {k: i for i, k in enumerate(keys)}
        for epoch, rotation in enumerate(("abcd",) if smoke else ("abcd", "bcda", "cdab", "dabc")):
            bindings.extend(dict(epoch=epoch, **b) for b in balanced.install(slots, clients, driver_paths, rotation))
            for j in range(-1 if smoke else -2, 1 if smoke else 6):
                for tag, mode in rng.sample(keys, len(keys)):
                    order = balanced.ORDERS[(ranks[tag, mode] + epoch + j) % 4]
                    times = {}
                    for cell in order:
                        folder, args, expected = jobs[cell, tag, mode]
                        slot = slots[rotation.index(cell)]
                        balanced.select_directory(slot)
                        times[cell] = clock.measure([slot / ("neverd" + EXE), *args,
                            "--linker-path=" + str(slot / ("ld.lld" + EXE))], folder)
                        product = folder / "published.elf"
                        assert (not EXE or times[cell]["processes"] == 3) and digest(product) == expected
                        if epoch == 0 and j == (-1 if smoke else -2):
                            shutil.copy2(product, dest / cell / tag / (mode + ".elf"))
                    if j < 0:
                        warmups += 4
                    else:
                        rows.append(dict(tag=tag, mode=mode, phase=epoch*6+j, order=order, rotation=rotation, times=times))
            for j in range(1 if smoke else 12):
                for no, program in enumerate(("neverd", "ld.lld")):
                    order = balanced.ORDERS[(j + epoch + no) % 4]
                    times = {}
                    for cell in order:
                        slot = slots[rotation.index(cell)]
                        balanced.select_directory(slot)
                        times[cell] = clock.measure([slot / (program + EXE), "--version"], slot)
                        assert not EXE or times[cell]["processes"] == 1
                    startup.append(dict(epoch=epoch, program=program, times=times))
            print("Completed producer rotation", rotation, flush=True)
    assert (4*len(rows), warmups, 4*len(startup)) == ((16,16,8) if smoke else (3456,1152,384))
    write(dest / "timings.json", rows)
    write(dest / "startup.json", startup)
    write(dest / "measurement.json", dict(controller=os.environ.get("GITHUB_SHA"), host=platform.platform(),
          upstream=47252993494, clients=info["clients"], drivers=kit, revisions=REVS, cells=KITS,
          inputs=INPUTS, calibration=calibration, bindings=bindings, commands=4*len(rows), warmups=warmups,
          timings=digest(dest/"timings.json"), startup=digest(dest/"startup.json"), results={} if smoke else effects(rows)))


def execute(folder):
    sys.path.insert(0, str(Path("scripts").resolve()))
    from check_mips_elf_relink import Profile
    from check_mips_relink_float_archive import execute as execute_fixture
    results = {}
    for host in ("macOS", "Linux", "Windows"):
        root = folder / ("retained-" + host)
        proof = read(root / "measurement.json")
        producer = "WINDOWS_MEASUREMENT_CONTROLLER" if host == "Windows" else "UNIX_MEASUREMENT_CONTROLLER"
        controller = os.environ.get(producer, os.environ["GITHUB_SHA"])
        assert proof["controller"] == controller and proof["commands"] == 3456
        assert digest(root / "timings.json") == proof["timings"]
        assert digest(root / "startup.json") == proof["startup"]
        cases = {}
        for ref in sorted(root.glob("*/*/*/hashes.json")):
            cell, target, kind = ref.parent.relative_to(root).parts
            abi, endian = target.split("-")
            assert cell in AGES and kind in ("native", "full", "thin")
            cases["/".join((cell, target, kind))] = execute_fixture(Profile(abi, endian == "le"), ref.parent, read(ref))
        assert len(cases) == 72
        results[host] = cases
    write(folder / "execution.json", results)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--execute", type=Path)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    if args.execute:
        execute(args.execute)
    else:
        with TemporaryDirectory(prefix="neverd-authenticated-release-tools-") as raw:
            folder = Path(raw)
            with tarfile.open("native-tools.tar.gz") as archive:
                archive.extractall(folder, filter="data")
            measure(folder, Path("results").resolve(), args.smoke)
