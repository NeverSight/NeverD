"""Measure the normal patch CLI on identical dynamic MIPS inputs from both sides of the GOT change."""
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import statistics
import subprocess
import sys
import tempfile
from zipfile import ZipFile

ROOT = Path.cwd()
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "mips-r25-command-cost"))
from balanced_release import interval
from command_time import Clock
from release_clients import bind

SHA = {
    "inputs": "330ae40b6d496e5812177bf9481739038ecc2daed77c0e3c5048bbb270986e6c",
    "r25": "eef0b2ffbe28c423c9b76209fbb13da5386a097a2d5488ab06199e416efb4858",
    "r26": "5705a0a551ef26c114e26db16a96353a21e3a793497706eb9797fe58d5c5d35a",
}
REVS = {"r25": "a18ac53d7f062522d6667c2f6afc2236764e8c29", "r26": "57b005c9e6d71aaa757007f17d2c079dae269838"}
CLIENTS = {"base": "f90f6890d08e11effb2fbf132ba2127d432d2d69", "current": "3450a52cf75d444ecbbd6d2ff2634210e465e614"}
MODES = ("section", "inplace")
OUT = ROOT / "results"

def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

def save(path, value):
    path.write_text(json.dumps(value, indent=2, sort_keys=True) + "\n")

def direct(work, exe, old, new, mode, case):
    manifest = json.loads((work / "link.json").read_bytes())
    objs = list(manifest["objects"])
    if mode != "original":
        objs[objs.index(manifest["original"])] = manifest["replacement"]
    layout = manifest["sectionLayout" if mode == "section" else "layout"]
    args = [old if mode == "original" else new, "--dynamic-linker", "/" + case["libdir"] + "/" + case["loader"],
            "-rpath", "$ORIGIN/../" + case["libdir"], "-T", layout, "-o", exe, *objs]
    subprocess.run(args, cwd=work, capture_output=True, check=True)

def execute(exe, case, mode):
    result = {}
    for policy, flags in (("lazy", ["-U", "LD_BIND_NOW"]), ("now", ["-E", "LD_BIND_NOW=1"])):
        p = subprocess.run([case["qemu"], "-cpu", case["cpu"], "-L", exe.parents[1], *flags, exe, "call", "/unused"],
                           capture_output=True, timeout=60)
        expected = b"entered main\ncalls " + (b"14 20\n" if mode == "original" else b"18 24\n")
        assert (p.returncode, p.stdout, p.stderr) == (0, expected, b""), (exe, p.stdout, p.stderr)
        result[policy] = [p.returncode, p.stdout.decode()]
    return result

def measure(tmp):
    old = ROOT / "kit/drivers/r25/ld.lld"
    new = ROOT / "kit/drivers/candidate/ld.lld"
    for label, driver in (("r25", old), ("r26", new)):
        assert sha(driver) == SHA[label]
        banner = subprocess.check_output([driver, "--version"], text=True)
        assert REVS[label] in banner and "NeverSight/llvm-project" in banner
    pack = HERE / "inputs.zip"
    assert sha(pack) == SHA["inputs"]
    paths = {k: ROOT / "clients" / k for k in CLIENTS}
    dependencies = {}
    for name, path in paths.items():
        receipt = json.loads((path / "neverd-build-receipt.json").read_bytes())
        assert receipt["status"] == "success" and receipt["configuration"] == "Release"
        dependencies[name] = {key: (value["commit"], value["sha256"])
                              for key, value in receipt["snapshot"]["sources"].items()}
    assert dependencies["base"] == dependencies["current"]
    libraries = {k: bind(p) for k, p in paths.items()}
    assert len(set(libraries.values())) == 2
    assert all((p / "revision").read_text().strip() == CLIENTS[k] for k, p in paths.items())
    clock = Clock()
    calibration = clock.check(tmp)
    tasks, verified, refusals = {}, {}, {}
    with ZipFile(pack) as source:
        cases = json.loads(source.read("cases.json"))
        assert len(cases) == 12
        for key, case in sorted(cases.items()):
            family = key.split("/")[1]
            work = tmp / key
            bin_dir = work / "bin"
            lib_dir = work / case["libdir"]
            bin_dir.mkdir(parents=True)
            lib_dir.mkdir()
            for name, expected in case["files"].items():
                assert Path(name).name == name
                (work / name).write_bytes(source.read("objects/" + expected))
                assert sha(work / name) == expected
            for name, expected in case["runtime"].items():
                original = ROOT / "headers" / case["sysroot"] / "dynamic" / name
                assert sha(original) == expected
                shutil.copy2(original, lib_dir / name)
                (work / name).symlink_to(lib_dir / name)
            shutil.copy2(work / "libweights.so.1", lib_dir / "libweights.so.1")
            for mode in ("original", *MODES):
                exe = bin_dir / ("reference-" + mode)
                direct(work, exe, old, new, mode, case)
                assert sha(exe) == case["reference"][mode]
                verified[key + "/reference/" + mode] = execute(exe, case, mode)
            original = bin_dir / "reference-original"
            for mode in MODES:
                target = bin_dir / "update"
                args = ["patch", original, "--relink=link.json", "--mode=" + mode,
                        "--original-linker-path=" + str(old), "--linker-path=" + str(new), "-o", target]
                for label, client in paths.items():
                    os.environ["LD_LIBRARY_PATH"] = str(client)
                    command = [client / "neverd", *args]
                    row = key + "/" + mode + "/" + label
                    if label == "base" and family == "object-got":
                        target.write_bytes(b"previous complete output")
                        target.chmod(0o751)
                        p = subprocess.run(command, cwd=work, capture_output=True, timeout=60)
                        assert p.returncode and b"unsupported imported data or TLS binding" in p.stderr
                        assert target.read_bytes() == b"previous complete output" and target.stat().st_mode & 0o777 == 0o751
                        refusals[row] = p.stderr.decode()
                    else:
                        subprocess.run(command, cwd=work, capture_output=True, check=True, timeout=60)
                        assert sha(target) == case["reference"][mode]
                        verified[row] = execute(target, case, mode)
                tasks[(key, mode)] = (work, args, target, case["reference"][mode])
    assert len(refusals) == 12 and len(verified) == 72
    timings = []
    for phase in range(-2, 24):
        order = list(sorted(tasks))
        random.Random(728960 + phase).shuffle(order)
        for i, (key, mode) in enumerate(order):
            work, args, dest, expected = tasks[(key, mode)]
            if key.endswith("/object-got"):
                clients = ("current", "current")
            else:
                clients = ("base", "current", "current", "base") if (phase + i) % 2 == 0 else ("current", "base", "base", "current")
            samples = []
            for name in clients:
                os.environ["LD_LIBRARY_PATH"] = str(paths[name])
                samples.append(clock.measure([paths[name] / "neverd", *args], work))
                assert sha(dest) == expected
            timings.append(dict(case=key, mode=mode, phase=phase, clients=clients, samples=samples))
    effects = {}
    for mode in MODES:
        for metric in ("cpu", "wall"):
            for family in ("function-got", "object-got"):
                values = []
                for phase in range(24):
                    rows = [r for r in timings if (r["phase"], r["mode"]) == (phase, mode) and r["case"].endswith("/" + family)]
                    assert len(rows) == 6
                    def mean(row, name):
                        return statistics.mean(s[metric] / 1e6 for who, s in zip(row["clients"], row["samples"]) if who == name)
                    values.append(statistics.mean(mean(r, "current") - (mean(r, "base") if family == "function-got" else 0) for r in rows))
                effects["/".join((family, mode, metric))] = interval(values)
    assert sum(len(r["samples"]) for r in timings if r["phase"] >= 0) == 1728
    save(OUT / "raw.json", timings)
    save(OUT / "runtime.json", verified)
    save(OUT / "baseline-refusals.json", refusals)
    save(OUT / "measurement.json", dict(inputs=SHA, linkers=REVS, sources=CLIENTS, libraries=libraries,
         commands=1728, warmups=144, target_processes=144, refusals=12, calibration=calibration, effects=effects,
         raw=sha(OUT / "raw.json"), runtime=sha(OUT / "runtime.json"), reference_scope="function-got measures candidate minus baseline; object-got reports absolute successful command CPU and elapsed time."))
    print(effects, flush=True)

if __name__ == "__main__":
    OUT.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mips-source-linked-cost-") as directory:
        measure(Path(directory))
