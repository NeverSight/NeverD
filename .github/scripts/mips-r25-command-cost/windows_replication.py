"""Reuse the same Windows release binaries for the three paired archive measurements."""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
from zipfile import ZipFile

import balanced_release
import release_clients
from measure import read, write
from stock_lld import CLIENT, NEW, OLD, PACKAGES, digest

RETAINED = "97bcc9d89b4bef4f3e8ad53e71b72c752fa2a291"
NAMES = ("retained", "matching", "balanced")
HERE = Path(__file__).resolve().parent
SMOKE_HASH = "4b0f0d2b082fce4762ec0b346fb408eec09c53e098dac03d69562d45435d4982"


def probe(package):
    assert digest(package) == SMOKE_HASH
    root = Path("native-probe").resolve()
    with ZipFile(package) as archive:
        archive.extractall(root)
    directory = root / "bin"
    assert (directory / "neverd.exe").is_file() and (directory / "neverd.dll").is_file()
    old = subprocess.run([directory / "neverd.exe", "--help-hidden"], cwd=directory,
                         capture_output=True, timeout=45)
    loaded = release_clients.bind(directory)
    write(Path("probe.json"), dict(package=SMOKE_HASH, binary=digest(directory / "neverd.exe"),
                                   mapped=loaded, original_help_exit=old.returncode,
                                   original_help_bytes=len(old.stdout)+len(old.stderr)))
    print("Verified Windows CLI request and loaded library", loaded, flush=True)


def measure(study):
    products = Path("results").resolve()
    products.mkdir()
    for name in ("clients.json", "toolchains.json"):
        shutil.copy2(Path("products", name), products / name)
    drivers = {k: Path("drivers", k, "ld.lld.exe").resolve() for k in ("r25", "candidate")}
    info = read(products / "toolchains.json")
    _, prev, nxt = PACKAGES["Windows"]
    for k, expected, revision in (("r25", prev, OLD), ("candidate", nxt, NEW)):
        assert (digest(drivers[k]), expected, revision) == (info[k]["hash"], info[k]["sdk"], info[k]["revision"])
    clients = {k: Path("release-clients", k).resolve() for k in ("old", "new", "eager")}
    records = read(products / "clients.json")
    for k, root in clients.items():
        rec = records["clients"][k]
        assert rec["source"] == CLIENT and rec["package"] == (prev if k == "old" else nxt)
        assert rec["files"] == {p.name: digest(p) for p in root.iterdir()}
    if study == "retained":
        prior = Path("previous").resolve()
        assert subprocess.check_output(["git","-C",prior,"rev-parse","HEAD"],text=True).strip() == RETAINED
        method = prior / ".github/scripts/mips-r25-command-cost/release_clients.py"
        spec = importlib.util.spec_from_file_location("retained_release", method)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        module.bind = release_clients.bind
    elif study == "matching":
        method = HERE / "release_clients.py"
        module = release_clients
    else:
        method = HERE / "balanced_release.py"
        module = balanced_release
        os.environ["BALANCED_REPLICA"] = "windows-1"
    write(products / "controller.json", dict(controller=os.environ["GITHUB_SHA"], study=study, method=digest(method),
           binding=digest(HERE / "release_clients.py"), controller_script=digest(Path(__file__))))
    module.measure(products, clients, drivers)


def execute(root):
    sys.path.insert(0, str(Path.cwd() / "scripts"))
    from check_mips_elf_relink import Profile
    import check_mips_relink_float_archive as fixture

    by_study = {}
    for study in NAMES:
        directory = root / ("measured-" + study)
        receipt = read(directory / "measurement.json")
        assert receipt["controller"] == os.environ["GITHUB_SHA"] and receipt["commands"] == 6912
        assert digest(directory / "timings.json") == receipt["raw"]
        seen = {}
        for f in sorted(directory.rglob("hashes.json")):
            key = f.parent.relative_to(directory).as_posix()
            components = key.split("/")
            assert len(components) == (5 if study == "balanced" else 4)
            abi, endian = components[-2].split("-")
            assert components[-1] in fixture.ENCODINGS and endian in ("be","le")
            seen[key] = fixture.execute(Profile(abi, endian == "le"), f.parent, read(f))
        assert len(seen) == (288 if study == "balanced" else 144)
        by_study[study] = seen
    write(root / "execution.json", by_study)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    tasks = parser.add_mutually_exclusive_group(required=True)
    tasks.add_argument("--probe", type=Path)
    tasks.add_argument("--measure", choices=NAMES)
    tasks.add_argument("--execute", type=Path)
    args = parser.parse_args()
    if args.probe:
        probe(args.probe)
    elif args.execute:
        execute(args.execute)
    else:
        measure(args.measure)
