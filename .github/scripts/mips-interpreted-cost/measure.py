"""Compare fixed Release installations on identical inputs and retain every executable for Linux."""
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
import tarfile
import time
from zipfile import ZipFile


ROOT = Path.cwd()
RESULT = ROOT / "results"
PRODUCTS = RESULT / "elf"
FORK = "a18ac53d7f062522d6667c2f6afc2236764e8c29"
PACKAGES = {
    "musl": ("mips-archive-cost", "d2b25d5e40d3068d2e6b65256d696cbc7bd8acfccecc01f1b6243b35791b2795",
             ("standard-fixed-o32-be", "standard-pie-n64-le", "allocator-fixed-n64-le", "allocator-pie-o32-be")),
    "bitcode": ("mips-lto-cost", "8e8d6b7fc7bba903111162c646b1182b6d101a7fdfa6af483d05aa30be12667e",
                ("full-fixed-o32-be", "full-pie-n64-le", "thin-fixed-n64-le", "thin-pie-o32-be")),
}


def read(path):
    return json.loads(path.read_bytes())


def save(path, value):
    path.write_text(json.dumps(value, separators=(",", ":")) + "\n", encoding="utf-8")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def install(work):
    package = ROOT / "fork-tools/mac-fork-tools.tar.gz"
    assert digest(package) == "aa81a683db104394aa793ff094ab8efc78eb2b9a67d176c42ea0c43cd8a7497e"
    lld = work / "ld.lld"
    with tarfile.open(package) as archive:
        member, = [item for item in archive if Path(item.name).name == "ld.lld"]
        assert member.isfile()
        with archive.extractfile(member) as source, lld.open("wb") as output:
            shutil.copyfileobj(source, output)
    assert digest(lld) == "26f0332fc7dc16c34e158252b94be2d8c82dccb598089f39ef2257bb9683a60e"
    lld.chmod(0o755)
    assert FORK in subprocess.check_output([lld, "--version"], text=True)

    common = ROOT / "install/base/libneverd.dylib"
    clients = {}
    builds = {}
    for label in ("base", "candidate"):
        folder = ROOT / "install" / label
        receipt = read(folder / "neverd-build-receipt.json")
        assert receipt["status"] == "success"
        builds[label] = {k: v["commit"] for k, v in receipt["snapshot"]["sources"].items() if "commit" in v}
        for mirror in range(2):
            position = "left" if (label == "base") == (mirror == 0) else "right"
            prefix = work / str(mirror) / position
            prefix.mkdir(parents=True)
            cli = prefix / "neverd"
            lib = prefix / common.name
            os.link(folder / "neverd", cli)
            os.link(common, lib)
            env = dict(os.environ, DYLD_LIBRARY_PATH=str(prefix))
            banner = subprocess.run([cli, "--version"], env=dict(env, DYLD_PRINT_LIBRARIES="1"),
                                    capture_output=True, text=True, check=True)
            assert str(lib) in banner.stderr
            clients[label, mirror] = cli, env
    assert builds["base"] == builds["candidate"] and builds["base"]
    save(RESULT / "installation.json", dict(clients={k: digest(clients[k, 0][0]) for k in builds},
                                             library=digest(common), linker=digest(lld), dependencies=builds,
                                             projects=[os.environ["BASE"], os.environ["CANDIDATE"]]))
    return clients, lld


def command_time(args, directory, env):
    start = time.perf_counter_ns()
    with subprocess.Popen(args, cwd=directory, env=env, stdout=subprocess.DEVNULL) as child:
        pid, status, usage = os.wait4(child.pid, 0)
        child.returncode = os.waitstatus_to_exitcode(status)
        wall = time.perf_counter_ns() - start
        assert pid == child.pid and child.returncode == 0
    return {"wall": wall, "cpu": round((usage.ru_utime + usage.ru_stime) * 1e9)}


def prepare(work, lld):
    jobs = {}
    actions = {}
    for group, (source, expected, names) in PACKAGES.items():
        path = ROOT / "fixtures/.github/scripts" / source / "inputs.zip"
        assert digest(path) == expected
        with ZipFile(path) as pack:
            index = json.loads(pack.read("inputs.json"))["cases"]
            for name in names:
                case = index[name]
                manifest = case["manifest"]
                directory = work / name
                directory.mkdir()
                for filename, checksum in case["inputs"].items():
                    assert Path(filename).name == filename
                    data = pack.read("objects/" + checksum)
                    assert hashlib.sha256(data).hexdigest() == checksum
                    (directory / filename).write_bytes(data)
                save(directory / "manifest.json", manifest)
                for mode in ("original", "section", "inplace"):
                    inputs = list(manifest["objects"])
                    if mode != "original":
                        inputs[inputs.index(manifest["original"])] = manifest["replacement"]
                    layout = manifest["sectionLayout" if mode == "section" else "layout"]
                    flags = ["-static", "-pie", "--no-dynamic-linker"] if case["pie"] else ["-static"]
                    target = directory / (mode + ".elf")
                    subprocess.run([lld, *flags, "-T", layout, "-o", target, *inputs], cwd=directory, check=True)
                    product = PRODUCTS / f"{name}-{mode}.elf"
                    shutil.copyfile(target, product)
                    checksum = digest(product)
                    jobs[product.name] = {"digest": checksum, "pie": case["pie"], "mode": mode,
                                          "group": group, "little": name.endswith("-le"), "wide": "n64" in name}
                    if mode != "original":
                        argv = ["patch", "original.elf", "--relink=manifest.json", "--mode="+mode,
                                "--linker-path="+str(lld), "-o", target]
                        actions[group, name, mode] = directory, argv, target, checksum
    save(RESULT / "jobs.json", jobs)
    return actions


def compare():
    work = ROOT / "cost-work"
    work.mkdir()
    PRODUCTS.mkdir(parents=True)
    clients, lld = install(work)
    actions = prepare(work, lld)
    rng = random.Random(212722)
    phases = 32
    rows = []
    for phase in range(-4, phases):
        for group, name, mode in rng.sample(list(actions), len(actions)):
            directory, argv, target, checksum = actions[group, name, mode]
            for mirror in rng.sample(range(2), 2):
                order = ("base", "candidate") if (phase + mirror) % 2 == 0 else ("candidate", "base")
                times = {}
                for label in order:
                    cli, env = clients[label, mirror]
                    times[label] = command_time([cli, *argv], directory, env)
                    assert digest(target) == checksum
                if phase >= 0:
                    rows.append(dict(group=group, case=name, mode=mode, mirror=mirror,
                                     phase=phase, order=order, times=times))
        print("completed phase", phase, flush=True)
    result = {}
    for group in PACKAGES:
        for mode in ("section", "inplace"):
            for metric in ("cpu", "wall"):
                deltas = []
                bases = []
                for phase in range(phases):
                    pair = [r["times"] for r in rows if r["phase"] == phase and r["mode"] == mode and r["group"] == group]
                    assert len(pair) == 8
                    deltas.append(statistics.mean((t["candidate"][metric]-t["base"][metric])/1e6 for t in pair))
                    bases.append(statistics.mean(t["base"][metric]/1e6 for t in pair))
                boot = random.Random(96181)
                interval = sorted(statistics.median(boot.choices(deltas, k=phases)) for _ in range(10000))
                result[group+"/"+mode+"/"+metric] = dict(delta_ms=statistics.median(deltas),
                                                         base_ms=statistics.median(bases),
                                                         ci95_ms=[interval[249], interval[-250]])
    save(RESULT / "samples.json", rows)
    save(RESULT / "verified.json", dict(commands=len(rows)*2, warmups=len(actions)*4*4,
                                        host=platform.platform(), results=result, samples=digest(RESULT/"samples.json"),
                                        install=digest(RESULT/"installation.json"), reference=digest(RESULT/"jobs.json")))
    print(json.dumps(result, indent=2))


def execute():
    results = {}
    for name, job in read(RESULT / "jobs.json").items():
        path = PRODUCTS / name
        assert digest(path) == job["digest"]
        path.chmod(0o755)
        qemu = ("qemu-mips64" if job["wide"] else "qemu-mips") + ("el" if job["little"] else "")
        run = subprocess.run([qemu, "-cpu", "MIPS64R2-generic" if job["wide"] else "24Kf", path],
                             input=b"G", capture_output=True, timeout=60)
        expected = (34 if job["group"] == "bitcode" else 25) + (0 if job["mode"] == "original" else 12)
        word = 8 if job["wide"] else 4
        assert run.returncode == expected and len(run.stdout) == word and not run.stderr
        endian = "little" if job["little"] else "big"
        entry = int.from_bytes(path.read_bytes()[24:24+word], endian)
        slide = int.from_bytes(run.stdout, endian) - 8 - entry
        assert (slide > 0 and slide % 65536 == 0) if job["pie"] else slide == 0
        results[name] = {"exit": run.returncode, "slide": slide, "digest": job["digest"]}
    assert len(results) == 24
    save(RESULT / "execution.json", results)


if __name__ == "__main__":
    execute() if sys.argv[1:] == ["--execute"] else compare()
