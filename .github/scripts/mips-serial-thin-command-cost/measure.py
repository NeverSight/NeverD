"""Time source-backed patch commands with real, distinct fork revisions and previously retained MIPS objects."""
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
import tarfile
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from build import REVISIONS, checksum
from contracts import check as check_contracts

ROOT = Path.cwd().resolve()
FIXTURES = Path(__file__).resolve().parent.parent / "mips-r25-command-cost"
sys.path.insert(0, str(FIXTURES))
from balanced_release import select_directory
from command_time import Clock
from release_clients import bind
from retained_age import INPUTS, REVS
from measure import direct as link_direct

sys.path.insert(0, str(ROOT / "scripts"))
from check_mips_elf_relink import Profile
from check_mips_relink_float_archive import execute as run_fixture

CLIENT = {"libneverd.so": "7e5b67b7125df116ce71746a7b45fe317723da45613194bb280915c07a0d9257",
          "neverd": "0c24c406076d862a625f3c47aa7a038b7507efca446232d9abd38b93b40f354a"}
OLD_LLD = "eef0b2ffbe28c423c9b76209fbb13da5386a097a2d5488ab06199e416efb4858"
MODES = ("section", "inplace")
VERSIONS = tuple(REVISIONS)
ORDERS = tuple(itertools.permutations(VERSIONS))
PLAN = json.loads(Path(__file__).with_name("focused-plan.json").read_bytes())
EPOCHS, CYCLES = PLAN["epochs"], PLAN["cycles"]
CADENCE = PLAN["cadence"]


def read(path):
    return json.loads(path.read_bytes())


def write(path, data):
    path.write_text(json.dumps(data, sort_keys=True, indent=2) + "\n")


def prepare(tmp, output, original_linker, drivers):
    jobs = {}
    for age, (filename, sha) in INPUTS.items():
        if age != "r25":
            continue
        pack = FIXTURES / filename
        assert checksum(pack) == sha
        with ZipFile(pack) as archive:
            manifest = json.loads(archive.read("inputs.json"))
            assert len(manifest["cases"]) == 18 and manifest["revision"] == REVS[age]
            for case, spec in manifest["cases"].items():
                work = tmp / "inputs" / age / case
                work.mkdir(parents=True)
                recipe = spec["manifest"]
                write(work / "build.json", recipe)
                for name, expected in spec["inputs"].items():
                    assert Path(name).name == name
                    data = archive.read("objects/" + expected)
                    assert hashlib.sha256(data).hexdigest() == expected
                    (work / name).write_bytes(data)
                original = work / "original.elf"
                assert link_direct(original_linker, recipe, "original", original, work) == spec["reference"]["original"]
                for version, driver in drivers.items():
                    dest = output / "elf" / age / case / version
                    dest.mkdir(parents=True)
                    shutil.copy2(original, dest / "original.elf")
                    expected = {}
                    for mode in MODES:
                        expected[mode] = link_direct(driver, recipe, mode, work / "direct.elf", work)
                    jobs[age, case, version] = work, dest, expected
    return jobs


def effects(rows):
    grouped = {}
    for row in rows:
        group = row["mode"], row["case"].split("/")[-1], row["phase"]
        grouped.setdefault(group, []).append(row)
    groups = {}
    gen = random.Random(PLAN["seed"])
    by_rotation = [list(range(i, EPOCHS, 3)) for i in range(3)]
    draws = [[index for stratum in by_rotation for index in gen.choices(stratum, k=len(stratum))]
             for _ in range(4096)]
    for mode, member, metric in itertools.product(MODES, CADENCE, ("cpu", "wall")):
        phases = range(0, EPOCHS * CYCLES, CADENCE[member])
        for left, right in (("r26", "r25"), ("trial", "r25"), ("trial", "r26")):
            epoch_means = [[] for _ in range(EPOCHS)]
            for phase in phases:
                six = grouped[mode, member, phase]
                assert len(six) == len({row["case"] for row in six}) == 6
                delta = statistics.mean((row["times"][left][metric] - row["times"][right][metric]) / 1e6
                                        for row in six)
                epoch_means[phase // CYCLES].append(delta)
            estimates = sorted(statistics.median(v for epoch in draw for v in epoch_means[epoch]) for draw in draws)
            summary = dict(ms=statistics.median(itertools.chain.from_iterable(epoch_means)),
                           ci95_ms=[estimates[102], estimates[-103]], phases=len(phases))
            if member == "thin" and metric == "cpu" and (left, right) == ("trial", "r25"):
                summary["family_ci97_5_ms"] = [estimates[51], estimates[-52]]
            groups["/".join(("r25", mode, member, metric, left + "-" + right))] = summary
    return groups


def qualify(tmp, output):
    with tarfile.open("toolkit/native-tools.tar.gz") as archive:
        archive.extractall(tmp / "kit", filter="data")
    kit = tmp / "kit"
    original_linker = kit / "drivers/r25/ld.lld"
    assert checksum(original_linker) == OLD_LLD
    assert REVISIONS["r25"] in subprocess.check_output([original_linker, "--version"], text=True)
    client = kit / "release-clients/old"
    assert read(kit / "products/clients.json")["clients"]["old"]["files"] == CLIENT
    assert all(checksum(client / name) == value for name, value in CLIENT.items())
    builds = read(ROOT / "readers/build.json")
    drivers = {v: ROOT / "readers" / v / "ld.lld" for v in VERSIONS}
    for v, driver in drivers.items():
        identity = builds["variants"][v]
        assert checksum(driver) == identity["binary"] and identity["revision"] == REVISIONS[v]
        assert REVISIONS[v] in subprocess.check_output([driver, "--version"], text=True)
    jobs = prepare(tmp, output, original_linker, drivers)
    select_directory(client)
    assert bind(client) == CLIENT["libneverd.so"]
    contracts = check_contracts(jobs, drivers, original_linker, client, output)
    keys = sorted({(age, case, mode) for age, case, _ in jobs for mode in MODES})
    assert len(keys) == 36
    slots = [tmp / ("slot-" + str(i)) for i in range(3)]
    for slot in slots:
        slot.mkdir()
        for name in CLIENT:
            shutil.copy2(client / name, slot / name)
    clock = Clock()
    calibration = clock.check(tmp)
    rng = random.Random(872191)
    rows, startup, bindings = [], [], []
    warmups = 0
    for epoch in range(EPOCHS):
        slot_shift = epoch % len(VERSIONS)
        rotation = VERSIONS[slot_shift:] + VERSIONS[:slot_shift]
        installed = dict(zip(rotation, slots))
        for v, slot in installed.items():
            shutil.copy2(drivers[v], slot / "ld.lld")
            select_directory(slot)
            library = bind(slot)
            assert library == CLIENT["libneverd.so"]
            assert checksum(slot / "ld.lld") == builds["variants"][v]["binary"]
            bindings.append(dict(epoch=epoch, revision=REVISIONS[v], slot=slot.name, library=library))
        for cycle in range(-1, CYCLES):
            phase = epoch * CYCLES + cycle
            for age, case, mode in rng.sample(keys, len(keys)):
                cadence = CADENCE[case.split("/")[-1]]
                if cycle >= 0 and phase % cadence:
                    continue
                times = {}
                order = ORDERS[(keys.index((age, case, mode)) + phase // cadence) % len(ORDERS)]
                for v in order:
                    folder, dest, expected = jobs[age, case, v]
                    slot = installed[v]
                    select_directory(slot)
                    target = folder / "published.elf"
                    times[v] = clock.measure([slot / "neverd", "patch", folder / "original.elf",
                                               "--relink=build.json", "--mode=" + mode,
                                               "--original-linker-path=" + str(original_linker),
                                               "--linker-path=" + str(slot / "ld.lld"), "-o", target], folder)
                    assert checksum(target) == expected[mode]
                    if epoch == 0 and cycle == -1:
                        shutil.copy2(target, dest / (mode + ".elf"))
                if cycle < 0:
                    warmups += len(order)
                else:
                    rows.append(dict(phase=phase, case=case, mode=mode, age=age, order=order, times=times))
        for cycle in range(len(ORDERS)):
            ordered = ORDERS[cycle % len(ORDERS)]
            startup.append({v: clock.measure([installed[v] / "ld.lld", "--version"], installed[v]) for v in ordered})
        print("Completed rotation", rotation, flush=True)
    assert len(rows) * 3 == PLAN["timed_commands"] and warmups == PLAN["warmups"] and len(startup) * 3 == PLAN["startups"]
    runtime = {}
    for (age, case, v), (folder, dest, expected) in sorted(jobs.items()):
        abi, endian = case.split("/")[0].split("-")
        runtime["/".join((age, case, v))] = run_fixture(Profile(abi, endian == "le"), dest,
            dict(original=checksum(folder / "original.elf"), **expected))
    assert len(runtime) * 3 == PLAN["executions"]
    for name, data in (("builds", builds), ("timings", rows), ("runtime", runtime), ("startup", startup)):
        write(output / (name + ".json"), data)
    write(output / "measurement.json", dict(controller=os.environ["GITHUB_SHA"], linux=platform.platform(),
          revisions=REVISIONS, cpus=sorted(os.sched_getaffinity(0)), command_count=len(rows)*3, warmups=warmups,
          startups=len(startup)*3, executions=len(runtime)*3, inputs=INPUTS, original_linker=OLD_LLD, client=CLIENT,
          calibration=calibration, bindings=bindings, contracts=contracts, plan=PLAN, effects=effects(rows),
          records={name: checksum(output / (name + ".json")) for name in ("builds", "timings", "runtime", "startup")}))


if __name__ == "__main__":
    assert platform.system() == "Linux" and not {"LLD_VERSION","LLVM_OVERRIDE_PRODUCER","LLVM_FORCE_VC_REVISION"}.intersection(os.environ)
    results = ROOT / "results"
    results.mkdir()
    with TemporaryDirectory(prefix="mips-fork-commands-") as raw:
        qualify(Path(raw), results)
