"""Compare the actual LLVM bitcode reader on the saved Full LTO and ThinLTO MIPS objects."""
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import statistics
import subprocess
import tarfile
from tempfile import TemporaryDirectory
from zipfile import ZipFile

METHOD = Path(__file__).resolve().parent
BASE = "57b005c9e6d71aaa757007f17d2c079dae269838"
TRIAL = "cf413302dcf3e5a3ab9bd36439c41f83450ce1ab"
R25 = "a18ac53d7f062522d6667c2f6afc2236764e8c29"
PACKAGE = "b6effb3867abf27f68c682f6c89dee83cac955f79485fcc601c9a09df20e8054"
SOURCE = "llvm/lib/Bitcode/Reader/MetadataLoader.cpp"
MATRIX_CHECKSUM = "529f2f46c954781146a4ae433078deac66cc5fd75cd552bc004b62bff53d77b0"
ROUNDTRIP = "1543ac73a19dbb8d7d01e93cec0089ceb7317f2e2c2dda59944cddb463fbe4a2"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def checked(*args, cwd=None):
    return subprocess.check_output(list(map(str, args)), cwd=cwd, timeout=480)


def save(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")


def open_sdk(tmp):
    archive = Path("input-sdk/neverd-llvm-linux-x86_64.tar.xz")
    assert digest(archive.read_bytes()) == PACKAGE
    assert archive.with_name(archive.name + ".sha256").read_text().split() == [PACKAGE, archive.name]
    with tarfile.open(archive) as package:
        package.extractall(tmp / "sdk", filter="data")
    sdk = tmp / "sdk/neverd-llvm-linux-x86_64"
    info = (sdk / "BUILDINFO.txt").read_text()
    assert "llvm_commit: " + BASE in info and "X86;ARM;AArch64;Mips" in info
    return sdk


def build_readers(tmp, sdk):
    programs = {}
    evidence = {}
    for side, revision in (("baseline", BASE), ("trial", TRIAL)):
        tree = Path("fork-" + side).resolve()
        assert checked("git", "rev-parse", "HEAD", cwd=tree).decode().strip() == revision
        source = tree / SOURCE
        build = tmp / ("objects-" + side)
        checked("cmake", "-S", METHOD, "-B", build, "-G", "Ninja",
                "-DCMAKE_BUILD_TYPE=Release", "-DLLVM_DIR=" + str(sdk / "lib/cmake/llvm"),
                "-DNEVERD_READER_SOURCE=" + str(source))
        checked("cmake", "--build", build, "--parallel", 2)
        program = build / "metadata-read-cost"
        assert checked(program, "verify").decode().strip() == "51 fixed and 256 custom IDs in two independent orders"
        assert digest(checked(program, "roundtrip")) == ROUNDTRIP
        programs[side] = program
        evidence[side] = {"commit": revision, "reader": digest(source.read_bytes()),
                          "program": digest(program.read_bytes()), "roundtrip": ROUNDTRIP}
    before = (Path("fork-baseline") / SOURCE).read_bytes()
    after = (Path("fork-trial") / SOURCE).read_bytes()
    needle = b"SmallString<8> Name(Record.begin() + 1, Record.end());"
    assert before.count(needle) == 1 and before.replace(needle, needle.replace(b"<8>", b"<32>")) == after
    return programs, evidence


def collect_objects(tmp, programs, archiver):
    groups = {}
    identities = {}
    fixture = METHOD.parent / "mips-r25-command-cost"
    for owner, archive, revision in (("retained", "inputs", R25), ("matching", "fresh", BASE)):
        pack = fixture / (archive + ".zip")
        assert digest(pack.read_bytes()) == pack.with_suffix(".sha256").read_text().split()[0]
        with ZipFile(pack) as z:
            manifest = json.loads(z.read("inputs.json"))
            assert manifest["revision"] == revision
            for case, spec in manifest["cases"].items():
                if case.endswith("/native"):
                    continue
                path = tmp / "retained.a"
                key = spec["inputs"]["retained.a"]
                path.write_bytes(z.read("objects/" + key))
                assert digest(path.read_bytes()) == key
                group = owner + "/" + case.rsplit("/", 1)[1]
                objects = groups.setdefault(group, [])
                members = checked(archiver, "t", path).decode().splitlines()
                assert len(members) == 4 and set(members) == {"regular-caller.o", "regular-select.o", "alternate-caller.o", "alternate-select.o"}
                for member in members:
                    b = checked(archiver, "p", path, member)
                    assert b.startswith(b"BC\xc0\xde") and revision.encode() in b
                    obj = tmp / (group.replace("/", "-") + "-" + str(len(objects)) + ".o")
                    obj.write_bytes(b)
                    objects.append(obj)
                    symbols = [checked(p, "symbols", obj) for p in programs.values()]
                    assert symbols[0] == symbols[1] and symbols[0]
                    identities["/".join((owner, case, member))] = {"sha256": digest(b), "symbols": digest(symbols[0])}
    assert len(groups) == 4 and all(len(objects) == 24 for objects in groups.values())
    checksum = digest(json.dumps(identities, sort_keys=True, separators=(",", ":")).encode())
    assert checksum == MATRIX_CHECKSUM
    return groups, identities


def measure(programs, groups):
    cpu = min(os.sched_getaffinity(0))
    os.sched_setaffinity(0, {cpu})
    samples = []
    iterations = 90
    for phase in range(-2, 24):
        order = ("baseline", "trial", "trial", "baseline")
        keys = sorted(groups)
        if phase % 2:
            order = ("trial", "baseline", "baseline", "trial")
            keys.reverse()
        for group in keys:
            times = {side: [] for side in programs}
            checks = set()
            for side in order:
                output = checked(programs[side], iterations, *groups[group])
                count, check, ns = map(int, output.split())
                assert count > 0 and ns > 0
                checks.add((count, check))
                times[side].append(ns / (1000 * iterations * len(groups[group])))
            assert len(checks) == 1
            if phase >= 0:
                samples.append({"phase": phase, "group": group, "us_per_object": times})
    effects = {}
    for name in groups:
        pairs = [statistics.mean(row["us_per_object"]["trial"]) - statistics.mean(row["us_per_object"]["baseline"])
                 for row in samples if row["group"] == name]
        assert len(pairs) == 24
        rng = random.Random(53981)
        ci = sorted(statistics.median(rng.choices(pairs, k=len(pairs))) for _ in range(8192))
        effects[name] = {"median_us": statistics.median(pairs), "ci95_us": [ci[204], ci[-205]]}
    return samples, effects, cpu


def main():
    results = Path("results")
    results.mkdir()
    with TemporaryDirectory(prefix="mips-llvm-kind-") as raw:
        tmp = Path(raw)
        programs, evidence = build_readers(tmp, open_sdk(tmp))
        groups, identities = collect_objects(tmp, programs, "llvm-ar-18")
        samples, effects, cpu = measure(programs, groups)
    save(results / "objects.json", identities)
    save(results / "timings.json", samples)
    receipt = {"controller": os.environ["GITHUB_SHA"], "machine": platform.platform(), "cpu_affinity": cpu,
               "compiler": checked("clang++-18", "--version").decode().splitlines()[0],
               "sdk": PACKAGE, "variants": evidence, "control_output": ROUNDTRIP,
               "objects": MATRIX_CHECKSUM, "raw": digest((results / "timings.json").read_bytes()),
               "effects": effects, "repetitions": 24, "warmup_phases": 2,
               "reads": 24 * 4 * 4 * 24 * 90, "warmup_reads": 2 * 4 * 4 * 24 * 90}
    save(results / "measurement.json", receipt)
    print(json.dumps(effects, indent=2))


if __name__ == "__main__":
    main()
