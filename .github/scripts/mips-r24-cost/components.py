"""Measure complete MIPS updates and isolate the host CLI, original linker and replacement linker."""
import argparse
import hashlib
import json
import os
import platform
import random
import shutil
import subprocess
import sys
import time
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
TAGS = ("r23", "r24")
MODES = ("inplace", "section")
MAC = sys.platform == "darwin"
LIB = "libneverd.dylib" if MAC else "libneverd.so"


def read(path):
    return json.loads(path.read_bytes())


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def checked(args, cwd=None, env=None):
    return subprocess.run(args, cwd=cwd, env=env, check=True, capture_output=True, text=True)


def timed(args, cwd, env):
    start = time.perf_counter_ns()
    with subprocess.Popen(args, cwd=cwd, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as child:
        pid, status, usage = os.wait4(child.pid, 0)
        elapsed = time.perf_counter_ns() - start
        assert pid == child.pid
        child.returncode = os.waitstatus_to_exitcode(status)
        if child.returncode:
            diagnostic = subprocess.run(args, cwd=cwd, env=env, capture_output=True, text=True)
            raise RuntimeError((child.returncode, list(map(str, args)), diagnostic.stderr[-1600:]))
    return dict(cpu=usage.ru_stime + usage.ru_utime, user=usage.ru_utime, system=usage.ru_stime,
                wall=elapsed / 1e9, minor=usage.ru_minflt, major=usage.ru_majflt,
                voluntary=usage.ru_nvcsw, involuntary=usage.ru_nivcsw,
                peak_bytes=usage.ru_maxrss * (1 if MAC else 1024))


def environment(directory):
    env = os.environ.copy()
    env["DYLD_LIBRARY_PATH" if MAC else "LD_LIBRARY_PATH"] = str(directory)
    return env


def check_installations(versions, spec):
    receipts = {}
    traces = {}
    for tag in TAGS:
        path = versions / tag
        receipt = read(path / "source.json")
        releases = spec["releases"][tag]
        for key in ("neverd", "llvm", "linker_fork", "sdk"):
            assert receipt[key] == releases[key], (tag, key)
        for name, fingerprint in receipt["files"].items():
            assert Path(name).name == name and digest(path / name) == fingerprint
        assert {"neverd", "ld.lld", LIB}.issubset(receipt["files"])
        fork = checked([path / "ld.lld", "--version"]).stdout.strip()
        assert "https://github.com/NeverSight/llvm-project " + receipt["llvm"] in fork
        env = environment(path)
        env["DYLD_PRINT_LIBRARIES" if MAC else "LD_DEBUG"] = "1" if MAC else "libs"
        trace = checked([path / "neverd", "--version"], env=env).stderr
        assert str(path / LIB) in trace, (tag, trace[-1000:])
        receipts[tag] = receipt
        traces[tag] = dict(library=receipt["files"][LIB], version=fork)
    assert receipts["r23"]["files"][LIB] != receipts["r24"]["files"][LIB]
    assert receipts["r23"]["files"]["ld.lld"] != receipts["r24"]["files"]["ld.lld"]
    return receipts, traces


def command(linker, manifest, role, output):
    layout = manifest["sectionLayout"] if role == "section" else manifest["layout"]
    serial = ["--threads=1"] if output.parent.name.startswith("small-") else []
    return [linker, "-static", "-T", layout, "-o", output, *serial, *manifest["objects"]]


def cases(root, source, spec, versions, size):
    assert digest(source) == spec["archive"]
    work = {}
    with ZipFile(source) as archive:
        fixtures = json.loads(archive.read("index.json"))
        small = {f"small-{abi}-{end}" for abi, end in product(("o32", "n32", "n64"), ("be", "le"))}
        assert {name for name in fixtures if name.startswith("small-")} == small
        groups = {"small": small, "large": {"large-n64-be", "large-o32-le"}}
        assert set(fixtures) == groups["large"] | groups["small"]
        for name in sorted(groups[size]):
            case = root / name
            case.mkdir()
            for part, expected in fixtures[name].items():
                assert Path(part).name == part
                f = case / part
                f.write_bytes(archive.read(f"{name}/{part}"))
                assert digest(f) == expected
            manifest = read(case / "manifest.json")
            total = sum((case / n).stat().st_size for n in manifest["objects"])
            assert len(manifest["objects"]) <= 16 and (total <= 1024 * 1024) == (size == "small")
            # Pass the same object spellings to LLD that NeverD uses for both links.
            direct_dirs = {}
            for role in ("original", *MODES):
                workdir = case / role
                workdir.mkdir()
                for layout in (manifest["layout"], manifest["sectionLayout"]):
                    os.link(case / layout, workdir / layout)
                for obj in manifest["objects"]:
                    selected = manifest["replacement"] if role != "original" and obj == manifest["original"] else obj
                    os.link(case / selected, workdir / obj)
                direct_dirs[role] = workdir
                for tag in TAGS:
                    output = case / f"{tag}-{role}.elf"
                    checked(command(versions / tag / "ld.lld", manifest, role, output), cwd=workdir)
                    assert digest(output) == spec["outputs"][tag][name][role]
            work[name] = case, manifest, direct_dirs
    return work


def links(root, versions):
    routes = {}
    for tag in TAGS:
        original = versions / tag / "ld.lld"
        for kind in ("hard", "copy"):
            dest = root / tag / kind / "ld.lld"
            dest.parent.mkdir(parents=True)
            if kind == "hard":
                os.link(original, dest)
            else:
                shutil.copyfile(original, dest)
                shutil.copymode(original, dest)
            assert dest.samefile(original) == (kind == "hard")
            assert digest(dest) == digest(original)
            routes[tag, kind] = dest
    return routes


def treatments():
    rows = {}
    for consumer, old, new, mode in product(TAGS, TAGS, TAGS, MODES):
        key = f"cli/{consumer}/{old}/{new}/{mode}"
        rows[key] = ("cli", consumer, old, new, mode, "hard")
    for tag, mode in product(TAGS, MODES):
        base = f"cli/{tag}/{tag}/{tag}/{mode}"
        rows[base + "-copy"] = ("cli", tag, tag, tag, mode, "copy")
        rows[base + "-repeat"] = rows[base]
    for tag, role in product(TAGS, ("original", *MODES)):
        rows[f"ld/{tag}/{role}"] = ("ld", tag, role)
    for tag in TAGS:
        rows[f"startup/{tag}"] = ("startup", tag)
    return rows


def sample(treatment, fixtures, routes, versions, spec):
    group, consumer, *rest = treatment
    env = environment(versions / consumer)
    totals = {}
    for name, (case, manifest, direct) in fixtures.items():
        cwd = case
        if group == "cli":
            old, new, mode, which = rest
            input_path = case / "input.elf"
            input_path.unlink(missing_ok=True)
            os.link(case / f"{old}-original.elf", input_path)
            target = case / "published"
            args = [versions / consumer / "neverd", "patch", input_path,
                    "--relink=" + str(case / "manifest.json"),
                    "--original-linker-path=" + str(routes[old, which]),
                    "--linker-path=" + str(versions / new / "ld.lld"),
                    "--mode=" + mode, "-o", target]
            expected = spec["outputs"][new][name][mode]
        elif group == "ld":
            role, = rest
            cwd = direct[role]
            target = case / "linked"
            target.unlink(missing_ok=True)
            args = command(versions / consumer / "ld.lld", manifest, role, target)
            expected = spec["outputs"][consumer][name][role]
        else:
            args = [versions / consumer / "neverd", "--version"]
            expected = None
        metrics = timed(args, cwd, env)
        if expected is not None:
            assert digest(target) == expected, (treatment, name)
        for key, value in metrics.items():
            if key == "peak_bytes":
                totals[key] = max(totals.get(key, 0), value)
            else:
                totals[key] = totals.get(key, 0) + value
    return totals


def main(opts):
    spec = read(HERE / "inputs.json")
    receipts, load = check_installations(opts.versions, spec)
    design = treatments()
    rng = random.Random(120146)
    records = []
    with TemporaryDirectory(prefix="mips-components-", dir=opts.versions.parent) as temp:
        fixture_root = Path(temp)
        fixtures = cases(fixture_root, HERE / "fixtures.zip", spec, opts.versions, opts.size)
        routes = links(fixture_root, opts.versions)
        def collect(key):
            return sample(design[key], fixtures, routes, opts.versions, spec)
        for key in design:
            collect(key)
        # Every treatment occupies each order position once per full phase.
        # Reverse the second phase and vary the order of the rotations.
        seed_order = rng.sample(list(design), len(design))
        for phase in range(1 if opts.smoke else 2):
            order = seed_order if phase == 0 else seed_order[::-1]
            rotations = [0] if opts.smoke else rng.sample(range(len(order)), len(order))
            for block, offset in enumerate(rotations):
                sequence = order[offset:] + order[:offset]
                values = {key: collect(key) for key in sequence}
                records.append(dict(phase=phase, block=block, order=sequence, samples=values))
            print("Completed phase", phase + 1, flush=True)
    result = dict(size=opts.size, host=platform.platform(), arch=platform.machine(), image=os.environ.get("ImageVersion"),
                  controller=os.environ.get("GITHUB_SHA"), source_run=os.environ.get("STAGE_RUN"),
                  artifact=os.environ.get("STAGE_ARTIFACT"), inputs=spec["archive"],
                  direct={tag: {name: spec["outputs"][tag][name] for name in fixtures} for tag in TAGS},
                  receipts=receipts, loader=load, treatments=design, commands_per_sample=len(fixtures),
                  harness=digest(Path(__file__)), smoke=opts.smoke, records=records)
    partial = opts.out.with_suffix(".writing")
    partial.write_text(json.dumps(result, separators=(",", ":")) + "\n")
    partial.replace(opts.out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("versions", type=lambda s: Path(s).resolve())
    parser.add_argument("out", type=Path)
    parser.add_argument("--size", choices=("small", "large"), required=True)
    parser.add_argument("--smoke", action="store_true")
    main(parser.parse_args())
