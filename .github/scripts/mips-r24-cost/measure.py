"""Compare complete native releases for fresh and cross-release source-backed MIPS links."""
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from time import perf_counter
from zipfile import ZipFile
import argparse, hashlib, json, os, platform, random, subprocess, sys

HERE = Path(__file__).resolve().parent
WIN = os.name == "nt"
MAC = sys.platform == "darwin"
EXE = ".exe" if WIN else ""
CLI = "neverd" + EXE
LLD = "ld.lld" + EXE
LIB = "neverd.dll" if WIN else ("libneverd.dylib" if MAC else "libneverd.so")
if WIN:
    from windows_cpu import child_cpu
else:
    import resource

    def child_cpu():
        r = resource.getrusage(resource.RUSAGE_CHILDREN)
        return r.ru_utime + r.ru_stime


def read(path):
    return json.loads(path.read_bytes())


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def install_link(source, dest):
    if dest.exists() and dest.samefile(source):
        return
    stage = dest.with_name(".next-" + dest.name)
    os.link(source, stage)
    os.replace(stage, dest)


def run(exe, *args, cwd=None, env=None):
    return subprocess.run([exe, *args], cwd=cwd, env=env, capture_output=True,
                          text=True, check=True)


def run_benchmark(options):
    spec = read(HERE / "inputs.json")
    inputs = HERE / "fixtures.zip"
    if digest(inputs) != spec["archive"]:
        raise ValueError("The benchmark input archive changed")
    receipts = {k: read(options.installs / k / "source.json") for k in spec["releases"]}
    for tag, receipt in receipts.items():
        expected = spec["releases"][tag]
        assert (receipt["neverd"], receipt["llvm"], receipt["sdk"]) == (
            expected["neverd"], expected["llvm"], expected["sdk"])
        for name in (CLI, LIB, LLD):
            assert name in receipt["files"]
        for n, h in receipt["files"].items():
            assert Path(n).name == n and digest(options.installs / tag / n) == h
        version = run(options.installs / tag / LLD, "--version").stdout.strip()
        assert receipt["linker_fork"] == expected["linker_fork"]
        assert "https://github.com/NeverSight/llvm-project " + expected["linker_fork"] in version
        if not options.smoke:
            assert receipt["llvm"] == receipt["linker_fork"]
    if not options.smoke:
        assert all(receipts["r23"][n] != receipts["r24"][n] for n in ("neverd", "llvm", "sdk"))
        assert receipts["r23"]["files"][LLD] != receipts["r24"]["files"][LLD]
    tags = ("r23", "r24", "r23-repeat", "r24-repeat")
    cells = list(product(("fresh", "upgrade"), ("small", "large"), ("section", "inplace")))
    records = []
    with TemporaryDirectory(prefix="neverd-release-cost-", dir=options.installs) as tmp, ZipFile(inputs) as archive:
        root = Path(tmp)
        slot = root / "bin"
        slot.mkdir()
        env = dict(os.environ, PATH=str(slot) + os.pathsep + os.environ["PATH"])
        if not WIN:
            env["DYLD_LIBRARY_PATH" if MAC else "LD_LIBRARY_PATH"] = str(slot)
        active = None
        def install(tag):
            nonlocal active
            if active == tag:
                return
            for n in receipts[tag]["files"]:
                install_link(options.installs / tag / n, slot / n)
            if active is not None:
                for n in receipts[active]["files"].keys() - receipts[tag]["files"].keys():
                    (slot / n).unlink()
            active = tag

        for tag in receipts:
            install(tag)
            trace = dict(env)
            if not WIN:
                trace["DYLD_PRINT_LIBRARIES" if MAC else "LD_DEBUG"] = "1" if MAC else "libs"
            probe = run(slot / CLI, "--version", env=trace)
            if not WIN:
                assert any(str(slot / LIB) in line for line in probe.stderr.splitlines()), probe.stderr[-800:]
        fixtures = json.loads(archive.read("index.json"))
        assert set(fixtures) == set(spec["outputs"]["r23"]) == set(spec["outputs"]["r24"])
        direct = {tag: {} for tag in receipts}
        for case, files in fixtures.items():
            assert Path(case).name == case
            work = root / case
            work.mkdir()
            for name, h in files.items():
                assert Path(name).name == name
                f = work / name
                f.write_bytes(archive.read(case + "/" + name))
                assert digest(f) == h
            m = read(work / "manifest.json")
            for tag in receipts:
                values = {}
                for role in ("original", "section", "inplace"):
                    objs = [n if role == "original" or n != m["original"] else m["replacement"] for n in m["objects"]]
                    dest = work / (tag + "-" + role + ".elf")
                    layout = m["sectionLayout"] if role == "section" else m["layout"]
                    run(options.installs / tag / LLD, "-static", "-T", layout, "-o", dest, *objs, cwd=work)
                    values[role] = digest(dest)
                assert values == spec["outputs"][tag][case], (tag, case, values)
                direct[tag][case] = values

        def sample(label, route, size, mode):
            tag = label.split("-")[0]
            install(tag)
            cases = sorted(k for k in fixtures if k.startswith(size + "-"))
            if WIN and not options.smoke:
                cases *= (8 + len(cases) - 1) // len(cases)
            cpu = wall = 0.0
            peak = None
            for case in cases:
                work = root / case
                old = "r23" if route == "upgrade" else tag
                install_link(work / (old + "-original.elf"), work / "input.elf")
                target = work / "published"
                args = [slot / CLI, "patch", work / "input.elf", "--relink=" + str(work / "manifest.json"),
                        "--linker-path=" + str(slot / LLD), "--mode=" + mode, "-o", target]
                if route == "upgrade":
                    args.append("--original-linker-path=" + str(options.installs / "r23" / LLD))
                t0, start = child_cpu(), perf_counter()
                with subprocess.Popen(args, cwd=work, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as child:
                    if WIN:
                        child.wait()
                    else:
                        pid, status, usage = os.wait4(child.pid, 0)
                        assert pid == child.pid
                        child.returncode = os.waitstatus_to_exitcode(status)
                        n = usage.ru_maxrss * (1 if MAC else 1024)
                        peak = n if peak is None else max(peak, n)
                    wall += perf_counter() - start
                    cpu += child_cpu() - t0
                    if child.returncode:
                        retry = subprocess.run(args, cwd=work, env=env, capture_output=True)
                        raise RuntimeError((case, tag, route, mode, child.returncode, retry.stderr.decode(errors="replace")[-1400:]))
                assert digest(target) == direct[tag][case][mode], (tag, route, case, mode)
            return dict(cpu=cpu, wall=wall, peak_bytes=peak, commands=len(cases))

        for cell in cells:
            for tag in tags:
                sample(tag, *cell)
        designs = ((0, 1, 3, 2), (1, 2, 0, 3), (2, 3, 1, 0), (3, 0, 2, 1))
        rng = random.Random(120106)
        phases = 1 if options.smoke else 2
        blocks = 1 if options.smoke else 8
        for phase in range(phases):
            for block in range(blocks):
                orders = {cell: rng.sample(designs, 4) for cell in cells}
                for j in range(4):
                    for cell in (cells if (block + j) % 2 else cells[::-1]):
                        order = [tags[k] for k in orders[cell][j]]
                        samples = {tag: sample(tag, *cell) for tag in order}
                        records.append(dict(route=cell[0], size=cell[1], mode=cell[2], phase=phase,
                                            block=block, order=order, samples=samples))
            print("Completed phase", phase + 1, flush=True)
    result = dict(host=platform.platform(), arch=platform.machine(), controller=os.environ.get("GITHUB_SHA"),
                  inputs=spec["archive"], direct=direct, sources=receipts, rounds=phases * blocks * 4,
                  smoke=options.smoke, records=records, harness=digest(Path(__file__)))
    out = options.out
    out.parent.mkdir(parents=True, exist_ok=True)
    temp = out.with_suffix(".writing")
    temp.write_text(json.dumps(result, indent=2) + "\n")
    temp.replace(out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("installs", type=lambda s: Path(s).resolve())
    parser.add_argument("out", type=Path)
    parser.add_argument("--smoke", action="store_true")
    run_benchmark(parser.parse_args())
