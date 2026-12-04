"""Build and identify both release consumers, then compare commands with their own shared libraries."""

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
from tempfile import TemporaryDirectory

from attribute import MODES, ORDERS
from command_time import Clock
from measure import read, write
from staged_reader import SOURCE, candidate_source, fetch_libraries, objects, prepare
from stock_lld import CLIENT, EXE, NEW, OLD, PACKAGES, digest, output, run

HERE = Path(__file__).resolve().parent
CELLS = {
    "a": ("old", "r25"),
    "b": ("eager", "candidate"),
    "c": ("new", "candidate"),
    "d": ("eager", "candidate"),
}
PRODUCERS = {"a": "r25", "b": "r25", "c": "candidate", "d": "candidate"}
TERMS = {
    "retained-reader-upgrade": ("b", "a"),
    "matched-stock-releases": ("c", "a"),
    "matched-private-reader": ("d", "a"),
    "fresh-vs-retained-on-r26": ("d", "b"),
    "reader-on-matched-r26": ("d", "c"),
}


def capture(client, build, tag, revision, package_hash):
    name = "neverd.dll" if EXE else "libneverd.dylib" if sys.platform == "darwin" else "libneverd.so"
    cache = (build / "CMakeCache.txt").read_text().splitlines()
    llvm_dir = Path(
        next(x.partition("=")[2] for x in cache if x.startswith("LLVM_DIR:PATH="))
    )
    prefix = llvm_dir.parents[2]
    info = prefix / "BUILDINFO.txt"
    assert "llvm_commit: " + revision in info.read_text()
    assert digest(prefix.parent / PACKAGES[platform.system()][0]) == package_hash
    query = output("ninja", "-t", "query", "bin/" + name, cwd=build)
    inputs = {
        (build / x.strip().lstrip("| ")).resolve()
        for x in query.splitlines()
        if x.startswith("    ")
    }
    linked = {}
    for lib in ("LLVMCore", "LLVMObject", "LLVMBitReader", "LLVMSupport"):
        path = prefix / "lib" / (lib + ".lib" if EXE else "lib" + lib + ".a")
        assert path.resolve() in inputs, (tag, path)
        linked[lib] = digest(path)
    paths = build / "bin"
    runtime = list(paths.glob("*.dll" if EXE else "*.dylib" if sys.platform == "darwin" else "*.so*"))
    assert paths / name in runtime
    artifact = Path("release-clients", tag).resolve()
    artifact.mkdir(parents=True)
    for f in [paths / ("neverd" + EXE), *runtime]:
        shutil.copy2(f, artifact / f.name)
    receipt = build / "neverd-build-receipt.json"
    assert read(receipt)["status"] == "success"
    return {
        "source": output("git", "rev-parse", "HEAD", cwd=client),
        "revision": revision,
        "package": package_hash,
        "buildinfo": digest(info),
        "build_receipt": digest(receipt),
        "link_inputs": linked,
        "files": {f.name: digest(f) for f in sorted(artifact.iterdir())},
    }


def build_clients():
    client = Path("consumer").resolve()
    build = client / "build-check"
    path = client / "tools/neverd/cmd/NeverDCmdRelink.cpp"
    original = path.read_bytes()
    canonical = path.read_text(encoding="utf-8")
    assert hashlib.sha256(canonical.encode()).hexdigest() == SOURCE
    assert output("git", "rev-parse", "HEAD", cwd=client) == CLIENT
    package, old_hash, new_hash = PACKAGES[platform.system()]
    archive = Path("candidate-sdk", package).resolve()
    assert digest(archive) == new_hash
    records = {"old": capture(client, build, "old", OLD, old_hash)}
    toolchains = read(Path("products/toolchains.json"))
    for label, revision in (("r25", OLD), ("candidate", NEW)):
        driver = Path("drivers", label, "ld.lld" + EXE)
        assert (
            toolchains[label]["revision"] == revision
            and digest(driver) == toolchains[label]["hash"]
        )
    # The native drivers and their SDK input identities are retained. Reuse the
    # worker disk for the second consumer's ordinary CMake package installation.
    assert Path(os.environ["GITHUB_WORKSPACE"]).resolve() == Path.cwd().resolve()
    for generated in ("build-tablegen", "lld-r25", "lld-candidate", "native-sdk"):
        shutil.rmtree(Path.cwd() / generated)
    run(
        "cmake",
        "-S",
        client,
        "-B",
        build,
        "-DNEVERD_LLVM_PREBUILT=ON",
        "-DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r26",
        "-DNEVERD_LLVM_PREBUILT_BASE_URL=" + archive.parent.as_uri(),
        "-DNEVERD_LLVM_PREBUILT_SHA256=" + new_hash,
    )
    command = [
        sys.executable,
        "scripts/build.py",
        build,
        "--config",
        "Release",
        "--parallel",
        "4",
        "--target",
        "neverd",
    ]
    run(*command, cwd=client)
    records["new"] = capture(client, build, "new", NEW, new_hash)
    prior_objects = objects(build)
    modified = candidate_source(canonical).encode()
    try:
        path.write_bytes(
            modified.replace(b"\n", b"\r\n") if b"\r\n" in original else modified
        )
        run(*command, cwd=client)
        records["eager"] = capture(client, build, "eager", NEW, new_hash)
    finally:
        path.write_bytes(original)
    after_objects = objects(build)
    assert prior_objects.keys() == after_objects.keys()
    changed = [k for k, v in after_objects.items() if v != prior_objects[k]]
    assert len(changed) == 1 and "NeverDCmdRelink.cpp." in changed[0], changed
    library = "neverd.dll" if EXE else "libneverd.so"
    assert records["eager"]["files"][library] == records["new"]["files"][library]
    assert (
        records["eager"]["files"]["neverd" + EXE]
        != records["new"]["files"]["neverd" + EXE]
    )
    write(
        Path("products/clients.json"),
        {
            "clients": records,
            "original_source": SOURCE,
            "eager_source": hashlib.sha256(modified).hexdigest(),
            "changed_object": changed[0],
            "object_count": len(after_objects),
        },
    )


def bind(directory):
    program = directory / ("neverd" + EXE)
    if sys.platform == "darwin":
        library = directory / "libneverd.dylib"
        os.environ["DYLD_LIBRARY_PATH"] = str(directory)
        checked = subprocess.run(
            [program, "--version"],
            capture_output=True,
            text=True,
            env=dict(os.environ, DYLD_PRINT_LIBRARIES="1"),
            check=True,
        )
        paths = [
            Path(line[line.index("/") :].strip())
            for line in checked.stderr.splitlines()
            if line.endswith("/" + library.name)
        ]
    elif os.name == "nt":
        library = directory / "neverd.dll"
        # Keep a real request waiting for input while Windows reports the DLL mapped by this process.
        ir = b"define i32 @loader_probe() { ret i32 7 }\n"
        with subprocess.Popen(
            [program, "optimize-ir", "--json", "-"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        ) as child:
            try:
                script = (
                    "[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false); "
                    f"for ($i = 0; $i -lt 80; $i++) {{ $p = Get-Process -Id {child.pid} -ErrorAction Stop; "
                    "$dll = @($p.Modules | Where-Object ModuleName -eq 'neverd.dll'); "
                    "if ($dll.Count -eq 1) { $dll[0].FileName; exit 0 }; Start-Sleep -Milliseconds 50 }; exit 1"
                )
                observation = subprocess.run(
                    ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script],
                    capture_output=True, encoding="utf-8", timeout=30,
                )
            finally:
                result, errors = child.communicate(ir, timeout=45)
            if child.returncode or observation.returncode:
                raise RuntimeError((program, child.returncode, errors[-1000:],
                                    observation.returncode, observation.stderr[-1000:]))
            report = json.loads(result)
            assert report["ok"] and "@loader_probe" in report["outputIR"] and "ret i32 7" in report["outputIR"]
            paths = [Path(s) for s in observation.stdout.splitlines() if s.strip()]
    else:
        library = directory / "libneverd.so"
        os.environ["LD_LIBRARY_PATH"] = str(directory)
        lines = output("ldd", program).splitlines()
        paths = [
            Path(line.split("=>", 1)[1].rsplit(" (", 1)[0].strip())
            for line in lines
            if line.strip().startswith(library.name + " => ")
        ]
    assert len(paths) == 1 and paths[0].samefile(library), (directory, paths)
    return digest(library)


def summarize(rows, phases):
    results = {}
    for size in ("small", "large"):
        for mode in MODES:
            for kind in ("all", "native", "full", "thin"):
                selected = [
                    r
                    for r in rows
                    if r["size"] == size
                    and r["mode"] == mode
                    and (kind == "all" or r["case"].endswith("/" + kind))
                ]
                for metric in ("cpu", "wall"):
                    for term, (new, old) in TERMS.items():
                        deltas = []
                        for phase in range(phases):
                            times = [
                                r["times"] for r in selected if r["phase"] == phase
                            ]
                            assert len(times) == (18 if kind == "all" else 6)
                            deltas.append(
                                statistics.mean(
                                    (v[new][metric] - v[old][metric]) / 1e6
                                    for v in times
                                )
                            )
                        rng = random.Random(421112)
                        boot = sorted(
                            statistics.median(rng.choices(deltas, k=phases))
                            for _ in range(4096)
                        )
                        results["/".join((size, mode, kind, metric, term))] = {
                            "ms": statistics.median(deltas),
                            "ci95_ms": [boot[102], boot[-103]],
                        }
    return results


def measure(products, clients, drivers, libraries=None, smoke=False):
    clock = Clock()
    calibration = clock.check(products)
    rows, bindings, startup = [], [], []
    warmups = 0
    rng = random.Random(53191)
    with TemporaryDirectory(prefix="neverd-sdk-cost-") as raw:
        root = Path(raw)
        libraries = libraries or fetch_libraries(root)
        cases = {}
        for producer in ("r25", "candidate"):
            inputs = prepare(
                root / producer / "inputs",
                root / producer / "direct",
                drivers,
                libraries,
                producer,
            )
            for key, references in inputs.items():
                for cell, (_, linker) in CELLS.items():
                    if producer == PRODUCERS[cell]:
                        cases.setdefault(key, {})[cell] = references[linker]
        assert len(cases) == 72 and all(set(v) == set(CELLS) for v in cases.values())
        ranks = {k: i for i, k in enumerate(sorted(cases))}
        keys = sorted(cases)
        if smoke:
            keys = [k for k in keys if k[0] == "o32-le/native"]
            assert len(keys) == 4
        slots = [root / ("slot" + str(i)) for i in range(4)]
        for slot in slots:
            slot.mkdir()
        rotations = ("abcd",) if smoke else ("abcd", "bcda", "cdab", "dabc")
        for epoch, rotation in enumerate(rotations):
            for i, cell in enumerate(rotation):
                slot = slots[i]
                for f in slot.iterdir():
                    f.unlink()
                reader, version = CELLS[cell]
                for f in clients[reader].iterdir():
                    dest = slot / f.name
                    try:
                        os.link(f.resolve(), dest)
                    except OSError:
                        shutil.copy2(f, dest)
                shutil.copy2(drivers[version], slot / ("ld.lld" + EXE))
                bindings.append(
                    {
                        "epoch": epoch,
                        "cell": cell,
                        "slot": i,
                        "library": bind(slot),
                        "client": digest(slot / ("neverd" + EXE)),
                        "driver": digest(slot / ("ld.lld" + EXE)),
                    }
                )
            for j in range(-1, 1 if smoke else 6):
                for key in rng.sample(keys, len(keys)):
                    order = ORDERS[(epoch + j + ranks[key]) % 4]
                    times = {}
                    for cell in order:
                        slot = slots[rotation.index(cell)]
                        directory, args, dest, expected = cases[key][cell]
                        if os.name != "nt":
                            os.environ[
                                "DYLD_LIBRARY_PATH"
                                if sys.platform == "darwin"
                                else "LD_LIBRARY_PATH"
                            ] = str(slot)
                        times[cell] = clock.measure(
                            [
                                slot / ("neverd" + EXE),
                                *args,
                                "--linker-path=" + str(slot / ("ld.lld" + EXE)),
                            ],
                            directory,
                        )
                        assert digest(dest) == expected
                        assert not EXE or times[cell]["processes"] >= 3
                        if epoch == 0 and j == -1:
                            tag, mode, size = key
                            out = products / size / cell / tag
                            out.mkdir(parents=True, exist_ok=True)
                            shutil.copy2(dest, out / (mode + ".elf"))
                            if not (out / "original.elf").exists():
                                shutil.copy2(
                                    directory / "original.elf", out / "original.elf"
                                )
                    if j < 0:
                        warmups += 4
                    else:
                        rows.append(
                            dict(
                                case=key[0],
                                mode=key[1],
                                size=key[2],
                                phase=epoch * 6 + j,
                                order=order,
                                rotation=rotation,
                                times=times,
                            )
                        )
            # The same slots now run commands that exit before opening a MIPS
            # input. Keep their samples outside the full patch measurements.
            for j in range(1 if smoke else 12):
                for i, program in enumerate(("neverd", "ld.lld")):
                    order = ORDERS[(epoch + j + i) % 4]
                    times = {}
                    for cell in order:
                        slot = slots[rotation.index(cell)]
                        if os.name != "nt":
                            key = (
                                "DYLD_LIBRARY_PATH"
                                if sys.platform == "darwin"
                                else "LD_LIBRARY_PATH"
                            )
                            os.environ[key] = str(slot)
                        times[cell] = clock.measure(
                            [slot / (program + EXE), "--version"], slot
                        )
                        assert not EXE or times[cell]["processes"] == 1
                    startup.append(
                        dict(
                            epoch=epoch,
                            sample=j,
                            program=program,
                            order=order,
                            times=times,
                        )
                    )
            print("Completed release SDK rotation", rotation, flush=True)
    for p in products.glob("*/*/*/*/original.elf"):
        write(
            p.with_name("hashes.json"),
            {kind: digest(p.with_name(kind + ".elf")) for kind in ("original", *MODES)},
        )
    write(products / "timings.json", rows)
    write(products / "startup.json", startup)
    phases = 1 if smoke else 24
    assert (len(rows) * 4, warmups, len(bindings)) == (
        (16, 16, 4) if smoke else (6912, 1152, 16)
    )
    write(
        products / "measurement.json",
        dict(
            host=platform.platform(),
            controller=os.environ.get("GITHUB_SHA"),
            consumer=CLIENT,
            old=OLD,
            new=NEW,
            bindings=bindings,
            matrix=CELLS,
            calibration=calibration,
            retained=digest(HERE / "inputs.zip"),
            fresh=digest(HERE / "fresh.zip"),
            producers=PRODUCERS,
            libraries=read(HERE / "libc-packages.json"),
            phases=phases,
            commands=len(rows) * 4,
            warmups=warmups,
            raw=digest(products / "timings.json"),
            startup=digest(products / "startup.json"),
            results={} if smoke else summarize(rows, phases),
        ),
    )


def execute(path):
    sys.path.insert(0, str(Path.cwd() / "scripts"))
    import check_mips_elf_relink as relink
    import check_mips_relink_float_archive as fixture

    observed = {}
    for host in ("Linux", "Windows"):
        directory = path / ("cost-" + host)
        evidence = read(directory / "measurement.json")
        assert evidence["commands"] == 6912 and evidence["warmups"] == 1152
        assert digest(directory / "timings.json") == evidence["raw"]
        cases = {}
        for ref in sorted(directory.glob("*/*/*/*/hashes.json")):
            d = ref.parent
            key = d.relative_to(directory).as_posix()
            size, cell, profile, encoding = key.split("/")
            abi, endian = profile.split("-")
            assert (
                size in ("small", "large")
                and cell in CELLS
                and encoding in fixture.ENCODINGS
            )
            cases[key] = fixture.execute(
                relink.Profile(abi, endian == "le"), d, read(ref)
            )
        assert len(cases) == 144
        observed[host] = cases
    write(path / "execution.json", observed)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--execute", type=Path)
    args = parser.parse_args()
    if args.execute:
        execute(args.execute)
    else:
        build_clients()
        drivers = {
            k: Path("drivers", k, "ld.lld" + EXE).resolve()
            for k in ("r25", "candidate")
        }
        assert all(
            digest(f) == read(Path("products/toolchains.json"))[k]["hash"]
            for k, f in drivers.items()
        )
        clients = {
            k: Path("release-clients", k).resolve() for k in ("old", "new", "eager")
        }
        measure(Path("products").resolve(), clients, drivers)
