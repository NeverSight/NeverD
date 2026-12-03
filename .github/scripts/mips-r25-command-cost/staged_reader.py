"""Measure the private snapshot reader on small and distribution-sized retained r25 archives."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import subprocess
import sys
import time
from tempfile import TemporaryDirectory
from urllib.request import urlopen
from zipfile import ZipFile

from attribute import MODES, ORDERS
from command_time import Clock
from measure import direct, read, write
from stock_lld import CLIENT, EXE, NEW, OLD, digest

HERE = Path(__file__).resolve().parent
PAIRS = {"a": ("stream", "r25"), "b": ("stream", "candidate"),
         "c": ("eager", "r25"), "d": ("eager", "candidate")}
SOURCE = "5c442c34a512d1d7d1ebfe002a7d3d652978abb2113517da307c6d7bd0b80a93"


def candidate_source(original):
    old = """  auto Buffer = readFile(Path);
  if (!Buffer)
    return Buffer.takeError();
  if (identify_magic"""
    new = """  // This path names the private copy made by the relink command. The
  // caller finishes inspecting it before starting the linker.
  auto Buffer = MemoryBuffer::getFile(Path, /*IsText=*/false,
                                      /*RequiresNullTerminator=*/true,
                                      /*IsVolatile=*/true);
  if (!Buffer)
    return createFileError(Path, Buffer.getError());
  if (identify_magic"""
    assert original.count(old) == 1
    return original.replace(old, new)


def objects(build):
    return {p.relative_to(build).as_posix(): digest(p) for p in build.rglob("*")
            if p.suffix in (".o", ".obj") and p.is_file()}


def build_clients(consumer):
    build = consumer / "build-check"
    program = build / "bin" / ("neverd" + EXE)
    old = program.with_name("stream-neverd" + EXE)
    eager = program.with_name("eager-neverd" + EXE)
    source = consumer / "tools/neverd/cmd/NeverDCmdRelink.cpp"
    before = source.read_bytes()
    canonical = source.read_text(encoding="utf-8")
    assert hashlib.sha256(canonical.encode()).hexdigest() == SOURCE
    baseline = objects(build)
    assert baseline
    shutil.copy2(program, old)
    modified = candidate_source(canonical).encode()
    checked_out = modified.replace(b"\n", b"\r\n") if b"\r\n" in before else modified
    try:
        source.write_bytes(checked_out)
        subprocess.run([sys.executable, "scripts/build.py", "build-check", "--config", "Release",
                        "--parallel", "4", "--target", "neverd"], cwd=consumer, check=True)
        after = objects(build)
        assert after.keys() == baseline.keys()
        changed = [path for path in baseline if baseline[path] != after[path]]
        assert len(changed) == 1 and "NeverDCmdRelink.cpp." in changed[0], changed
        shutil.copy2(program, eager)
    finally:
        source.write_bytes(before)
    assert digest(eager) != digest(old)
    return {"stream": old, "eager": eager}, {
        "sources": {"stream": SOURCE, "eager": hashlib.sha256(modified).hexdigest()},
        "objects_checked": len(after), "changed_object": changed[0],
        "objects": {"stream": baseline[changed[0]], "eager": after[changed[0]]}}


def fetch_libraries(root):
    libs = {}
    for tag, row in read(HERE / "libc-packages.json").items():
        d = root / tag
        d.mkdir()
        package = d / "target.deb"
        for attempt in range(3):
            try:
                with urlopen(row["url"], timeout=90) as stream, package.open("wb") as output:
                    shutil.copyfileobj(stream, output)
                break
            except OSError:
                if attempt == 2:
                    raise
                time.sleep(2 ** attempt)
        assert digest(package) == row["package"]
        # CMake bundles libarchive on Windows too, including ar and zstd support.
        entries = subprocess.check_output(["cmake", "-E", "tar", "tf", package], text=True).splitlines()
        payload, = [name for name in entries if name.startswith("data.tar.") and "/" not in name]
        subprocess.run(["cmake", "-E", "tar", "xf", package, payload], cwd=d, check=True)
        subprocess.run(["cmake", "-E", "tar", "xf", payload, "--", row["member"]], cwd=d, check=True)
        lib = d / row["member"]
        assert digest(lib) == row["sha256"] and lib.stat().st_size == row["size"]
        libs[tag] = lib
    return libs


def prepare(work, products, drivers, libraries, producer="r25"):
    cases = {}
    stem, revision = {"r25": ("inputs", OLD), "candidate": ("fresh", NEW)}[producer]
    package = HERE / (stem + ".zip")
    assert digest(package) == (HERE / (stem + ".sha256")).read_text().split()[0]
    with ZipFile(package) as src:
        data = json.loads(src.read("inputs.json"))
        assert data["revision"] == revision
        for key, case in data["cases"].items():
            for size in ("small", "large"):
                directory = work / size / key
                directory.mkdir(parents=True)
                for name, expected in case["inputs"].items():
                    assert Path(name).name == name
                    dest = directory / name
                    dest.write_bytes(src.read("objects/" + expected))
                    assert digest(dest) == expected
                manifest = dict(case["manifest"])
                if size == "large":
                    os.link(libraries[key.split("/")[0]], directory / "libc.a")
                    manifest["objects"] = [*manifest["objects"], "libc.a"]
                write(directory / "build.json", manifest)
                result = directory / "result.elf"
                original = directory / "original.elf"
                orig_hash = direct(drivers[producer], manifest, "original", original, directory)
                for release, driver in drivers.items():
                    if producer == "candidate" and release != producer:
                        continue
                    out = products / size / release / key
                    out.mkdir(parents=True)
                    shutil.copy2(original, out / original.name)
                    hashes = {"original": orig_hash}
                    for mode in MODES:
                        hashes[mode] = direct(driver, manifest, mode, out / (mode + ".elf"), directory)
                        args = ["patch", original, "--relink=build.json", "--mode=" + mode,
                                "--original-linker-path=" + str(drivers[producer]), "-o", result]
                        cases.setdefault((key, mode, size), {})[release] = directory, args, result, hashes[mode]
                    if size == "small" and release == producer:
                        assert hashes == case["reference"]
                    write(out / "hashes.json", hashes)
    assert len(cases) == 72
    return cases


def summarize(rows, phases):
    summary = {}
    for size in ("small", "large"):
        for mode in MODES:
            for group in ("all", "native", "full", "thin"):
                selected = [r for r in rows if r["size"] == size and r["mode"] == mode
                            and (group == "all" or r["case"].endswith("/" + group))]
                for metric in ("cpu", "wall"):
                    terms = {"eager-with-r26": ("d", "b"), "eager-with-r25": ("c", "a"),
                             "updated-toolchain-and-reader": ("d", "a"), "linker-alone": ("b", "a")}
                    for contrast, (new, old) in terms.items():
                        deltas = []
                        for phase in range(phases):
                            timed = [r["times"] for r in selected if r["phase"] == phase]
                            assert len(timed) == (18 if group == "all" else 6)
                            deltas.append(statistics.mean((r[new][metric]-r[old][metric])/1e6 for r in timed))
                        rng = random.Random(421112)
                        bs = sorted(statistics.median(rng.choices(deltas, k=phases)) for _ in range(4096))
                        summary["/".join((size, mode, group, metric, contrast))] = {
                            "ms": statistics.median(deltas), "ci95_ms": [bs[102], bs[-103]]}
    return summary


def measure(products, clients, drivers, details, smoke, existing_libs=None):
    products.mkdir(exist_ok=True)
    clock = Clock()
    calibration = clock.check(products)
    rng = random.Random(26125)
    rows = []
    warmups = 0
    with TemporaryDirectory(prefix="MIPS archive cost ") as raw:
        base = Path(raw)
        libraries = existing_libs or fetch_libraries(base)
        cases = prepare(base / "inputs", products, drivers, libraries)
        case_rank = {case: idx for idx, case in enumerate(sorted(cases))}
        cli_slots = [clients["stream"].with_name("archive-trial-" + str(i) + EXE) for i in range(4)]
        lld_slots = [base / str(i) / ("ld.lld" + EXE) for i in range(4)]
        for slot in lld_slots:
            slot.parent.mkdir()
        epochs = ("abcd",) if smoke else ("abcd", "bcda", "cdab", "dabc")
        count = 1 if smoke else 6
        try:
            for epoch, rotation in enumerate(epochs):
                for i, pair in enumerate(rotation):
                    reader, linker = PAIRS[pair]
                    shutil.copy2(clients[reader], cli_slots[i])
                    shutil.copy2(drivers[linker], lld_slots[i])
                for j in range(-1, count):
                    for key in rng.sample(sorted(cases), len(cases)):
                        order = ORDERS[(epoch+j+case_rank[key]) % 4]
                        times = {}
                        for pair in order:
                            slot = rotation.index(pair)
                            work, args, result, expected = cases[key][PAIRS[pair][1]]
                            times[pair] = clock.measure([cli_slots[slot], *args,
                                "--linker-path=" + str(lld_slots[slot])], work)
                            assert digest(result) == expected
                            assert os.name != "nt" or times[pair]["processes"] >= 3
                        if j < 0:
                            warmups += 4
                        else:
                            rows.append(dict(case=key[0], mode=key[1], size=key[2],
                                             order=order, rotation=rotation, phase=epoch*count+j, times=times))
                print("Finished path rotation", rotation, flush=True)
        finally:
            for slot in cli_slots:
                slot.unlink(missing_ok=True)
    phases = len(epochs)*count
    write(products / "timings.json", rows)
    write(products / "measurement.json", dict(
        host=platform.platform(), controller=os.environ.get("GITHUB_SHA"), consumer=CLIENT, old=OLD, new=NEW,
        clients={k:digest(p) for k,p in clients.items()}, drivers={k:digest(p) for k,p in drivers.items()},
        sources=details, calibration=calibration, retained_inputs=digest(HERE/"inputs.zip"),
        libraries={k:r["sha256"] for k,r in read(HERE/"libc-packages.json").items()}, phases=phases,
        commands=len(rows)*4, warmups=warmups, raw=digest(products/"timings.json"), results=summarize(rows, phases)))


def execute(directory):
    sys.path.insert(0, str(Path.cwd() / "scripts"))
    import check_mips_elf_relink as relink
    import check_mips_relink_float_archive as fixture
    report = {}
    for host in ("Linux", "Windows"):
        product = directory / ("cost-" + host)
        record = read(product / "measurement.json")
        assert record["commands"] == 6912 and record["warmups"] == 1152
        assert record["raw"] == digest(product / "timings.json")
        cases = {}
        for size in ("small", "large"):
            for driver in ("r25", "candidate"):
                for abi in relink.ABIS:
                    for little in (False, True):
                        profile = relink.Profile(abi,little)
                        for enc in fixture.ENCODINGS:
                            key = "/".join((size, driver, profile.name, enc))
                            d = product/key
                            cases[key] = fixture.execute(profile, d, read(d/"hashes.json"))
        assert len(cases) == 72
        report[host] = cases
    write(directory / "execution.json", report)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--smoke", action="store_true")
    parser.add_argument("--execute", type=Path)
    args = parser.parse_args()
    if args.execute:
        execute(args.execute)
    else:
        product = Path("products").resolve()
        drivers = {k:Path("drivers", k, "ld.lld"+EXE).resolve() for k in ("r25","candidate")}
        assert all(digest(p) == read(product/"toolchains.json")[k]["hash"] for k,p in drivers.items())
        clients, details = build_clients(Path("consumer").resolve())
        measure(product, clients, drivers, details, args.smoke)
