"""Qualify the selected-object reader against both the matching stock CLI and the previous public release."""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tarfile

import balanced_release as balanced
from measure import read, write
from release_clients import capture
from staged_reader import objects
from stock_lld import CLIENT, EXE, NEW, OLD, PACKAGES, digest, output, run

STOCK = "6e3f6f967a20179399c32ee34edd2d4e138b64f3"
TRIAL = "c191260b047ebbf0355631931b4af25714125895"
REL = "tools/neverd/cmd/NeverDCmdRelink.cpp"
STUDIES = ("isolate", "release")


def apple_drivers():
    versions = {
        "r25": (OLD, "aa81a683db104394aa793ff094ab8efc78eb2b9a67d176c42ea0c43cd8a7497e",
                "26f0332fc7dc16c34e158252b94be2d8c82dccb598089f39ef2257bb9683a60e"),
        "candidate": (NEW, "6e2926a67525b7afbdfe33a48eb7c346de1035f51b750c900cf8e5cbe16b92ca",
                      "a78af0ce9d98b5d2bd90295337a2e8dbe80d7f1addc1d316f2263f941ca88a76"),
    }
    records = {}
    for tag, (rev, archive_hash, expected) in versions.items():
        archive = Path("driver-source", tag, "mac-fork-tools.tar.gz")
        assert digest(archive) == archive_hash
        dest = Path("drivers", tag, "ld.lld").resolve()
        dest.parent.mkdir(parents=True)
        with tarfile.open(archive) as tar:
            member, = [m for m in tar.getmembers() if Path(m.name).as_posix() == "bin/ld.lld"]
            with tar.extractfile(member) as inp, dest.open("wb") as out:
                shutil.copyfileobj(inp, out)
        dest.chmod(0o755)
        assert digest(dest) == expected
        version = output(dest, "--version")
        assert rev in version
        records[tag] = dict(revision=rev, hash=expected, banner=version, source_archive=archive_hash)
    Path("products").mkdir(exist_ok=True)
    write(Path("products/toolchains.json"), records)


def build():
    os_name = platform.system()
    filename, old_hash, new_hash = PACKAGES[os_name]
    old = Path("consumer").resolve()
    repo = Path("product").resolve()
    target = repo / "build-check"
    assert output("git", "rev-parse", "HEAD", cwd=old) == CLIENT
    assert output("git", "rev-parse", TRIAL + "^", cwd=repo) == STOCK
    assert output("git", "diff", "--name-only", STOCK, TRIAL, cwd=repo) == REL
    assert digest(Path("candidate-sdk", filename)) == new_hash
    if os_name == "Darwin":
        apple_drivers()
    records = {"old": capture(old, old / "build-check", "old", OLD, old_hash)}
    drivers = read(Path("products/toolchains.json"))
    for tag, rev in (("r25", OLD), ("candidate", NEW)):
        exe = Path("drivers", tag, "ld.lld" + EXE)
        assert drivers[tag]["revision"] == rev and drivers[tag]["hash"] == digest(exe) and rev in output(exe, "--version")
    for path in (old / "build-check", Path("build-tablegen"), Path("lld-r25"), Path("lld-candidate"), Path("native-sdk")):
        if path.exists():
            shutil.rmtree(path)
    run("git", "checkout", "--detach", STOCK, cwd=repo)
    run("git", "submodule", "update", "--init", "--depth", "1", "third_party/capstone", "signatures", "third_party/unicorn", cwd=repo)
    args = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF",
            "-DNEVERD_ENABLE_CPU_EMULATION=OFF", "-DNEVERD_ENABLE_WEB_ANALYSIS=OFF",
            "-DNEVERD_LLVM_PREBUILT=ON", "-DNEVERD_LLVM_PREBUILT_TAG=neverd-llvm-v23.0.0-r26",
            "-DNEVERD_LLVM_PREBUILT_BASE_URL=" + Path("candidate-sdk").resolve().as_uri(),
            "-DNEVERD_LLVM_PREBUILT_SHA256=" + new_hash,
            "-DCMAKE_C_COMPILER_LAUNCHER=sccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=sccache"]
    if os_name == "Linux":
        args.append("-DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/14")
    run("cmake", "-S", repo, "-B", target, *args)
    source = repo / REL
    original = source.read_bytes()
    candidate = subprocess.check_output(["git", "show", TRIAL + ":" + REL], cwd=repo)
    assert hashlib.sha256(original.replace(b"\r\n", b"\n")).hexdigest() == "3d13601bf247010957e6f4428797c47e2e4a62c414443ad6b8f647c872331e51"
    assert hashlib.sha256(candidate).hexdigest() == "95aee962f45cea7288b8726c3cf76a0c8c84c691e52517027ff39131c3d8c7e2"
    command = [sys.executable, "scripts/build.py", target, "--config", "Release", "--parallel", "4", "--target", "neverd"]
    def collect(tag):
        run(*command, cwd=repo)
        record = capture(repo, target, tag, NEW, new_hash)
        assert record["source"] == STOCK
        record["source_commit"] = STOCK if tag == "stock" else TRIAL
        records[tag] = record
    collect("stock")
    prior = objects(target)
    try:
        source.write_bytes(candidate.replace(b"\n", b"\r\n") if b"\r\n" in original else candidate)
        collect("selected")
    finally:
        source.write_bytes(original)
    after = objects(target)
    changed = [k for k, v in prior.items() if after.get(k) != v]
    assert prior.keys() == after.keys() and len(changed) == 1 and "NeverDCmdRelink.cpp." in changed[0], changed
    old_files = records["stock"]["files"]
    new_files = records["selected"]["files"]
    assert old_files.keys() == new_files.keys() and {k for k in old_files if old_files[k] != new_files[k]} == {"neverd" + EXE}
    write(Path("products/clients.json"), dict(clients=records, changed_object=changed[0], object_count=len(prior)))
    with tarfile.open("native-tools.tar.gz", "w:gz", compresslevel=2) as tar:
        for name in ("release-clients", "drivers", "products/toolchains.json", "products/clients.json"):
            tar.add(name)


def measure(study):
    with tarfile.open("native-tools.tar.gz") as tar:
        tar.extractall(filter="data")
    info = read(Path("products/clients.json"))
    kit = read(Path("products/toolchains.json"))
    left = ("stock", "candidate") if study == "isolate" else ("old", "r25")
    balanced.CELLS = {"a": left, "b": ("selected", "candidate"), "c": left, "d": ("selected", "candidate")}
    clients = {k: Path("release-clients", k).resolve() for k in (left[0], "selected")}
    drivers = {tag: Path("drivers", tag, "ld.lld" + EXE).resolve() for tag in ("r25", "candidate")}
    assert all(digest(p) == kit[k]["hash"] for k, p in drivers.items())
    for tag, directory in clients.items():
        assert {f.name: digest(f) for f in directory.iterdir()} == info["clients"][tag]["files"]
    dest = Path("results").resolve()
    balanced.measure(dest, clients, drivers)
    data = read(dest / "measurement.json")
    assert data["commands"] == 6912 and data["warmups"] == 2304 and len(data["bindings"]) == 16
    write(dest / "native-tools.json", dict(study=study, info=info, drivers=kit, archive=digest(Path("native-tools.tar.gz"))))


def execute(root):
    sys.path.insert(0, str(Path("scripts").resolve()))
    from check_mips_elf_relink import Profile
    import check_mips_relink_float_archive as fixture
    records = {}
    for system in ("Linux", "macOS", "Windows"):
        for study in STUDIES:
            name = "stage-" + system + "-" + study
            folder = root / name
            sample = read(folder / "measurement.json")
            producer = "WINDOWS_MEASUREMENT_CONTROLLER" if system == "Windows" else "UNIX_MEASUREMENT_CONTROLLER"
            controller = os.environ.get(producer, os.environ["GITHUB_SHA"])
            assert sample["controller"] == controller and sample["commands"] == 6912
            assert digest(folder / "timings.json") == sample["raw"] and digest(folder / "startup.json") == sample["startup"]
            checked = {}
            for ref in sorted(folder.glob("*/*/*/*/*/hashes.json")):
                group = ref.parent
                abi, byte_order = group.parent.name.split("-")
                checked[group.relative_to(folder).as_posix()] = fixture.execute(Profile(abi, byte_order == "le"), group, read(ref))
            assert len(checked) == 288
            records[name] = checked
    write(root / "execution.json", records)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--build", action="store_true")
    mode.add_argument("--measure", choices=STUDIES)
    mode.add_argument("--execute", type=Path)
    args = parser.parse_args()
    if args.build:
        build()
    elif args.measure:
        measure(args.measure)
    else:
        execute(args.execute)
