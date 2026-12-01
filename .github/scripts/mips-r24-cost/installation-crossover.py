"""Run the real releases from the same inodes in counterbalanced installation periods."""
from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
import argparse
import json
import os
import random
import shutil
import subprocess
import sys

import components as base


def write_copy(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    with source.open("rb") as original, target.open("r+b" if target.exists() else "w+b") as destination:
        shutil.copyfileobj(original, destination, 1024 * 1024)
        destination.truncate()
    shutil.copymode(source, target)
    assert base.digest(source) == base.digest(target)
    stat = target.stat()
    return stat.st_dev, stat.st_ino


def install(root, versions, receipts, mapping, identities):
    actual = {}
    routes = {}
    for tag, bank in mapping.items():
        folder = root / ("bank-" + str(bank))
        for name in receipts[tag]["files"]:
            target = folder / name
            key = (bank, name)
            inode = write_copy(versions / tag / name, target)
            assert identities.setdefault(key, inode) == inode
        original = root / ("mirror-" + str(bank)) / "ld.lld"
        inode = write_copy(versions / tag / "ld.lld", original)
        assert identities.setdefault((bank, "mirror"), inode) == inode
        assert not original.samefile(folder / "ld.lld")
        env = base.environment(folder)
        env["DYLD_PRINT_LIBRARIES" if base.MAC else "LD_DEBUG"] = "1" if base.MAC else "libs"
        trace = base.checked([folder / "neverd", "--version"], env=env).stderr
        assert str(folder / base.LIB) in trace
        for tool in (folder / "ld.lld", original):
            assert receipts[tag]["llvm"] in base.checked([tool, "--version"]).stdout
        actual[tag] = folder
        routes[tag] = {"installed": folder / "ld.lld", "mirror": original}
    return actual, routes


def invocation(fixture, actual, routes, tag, route, mode, origin, spec, name):
    case, _, _ = fixture
    old = tag if route == "fresh" else "r23"
    source = case / "input.elf"
    source.unlink(missing_ok=True)
    os.link(case / (old + "-original.elf"), source)
    published = case / "published"
    args = [actual[tag] / "neverd", "patch", source, "--relink=" + str(case / "manifest.json"),
            "--linker-path=" + str(actual[tag] / "ld.lld"), "--mode=" + mode, "-o", published]
    if route != "fresh" or origin != "installed":
        args.append("--original-linker-path=" + str(routes[old][origin]))
    return args, published, spec["outputs"][tag][name][mode]


def sample(label, fixtures, actual, routes, spec):
    tag, route, mode, origin = label.split("/")
    sums = {}
    for name, fixture in fixtures.items():
        case = fixture[0]
        args, target, expected = invocation(fixture, actual, routes, tag, route, mode, origin, spec, name)
        measured = base.timed(args, case, base.environment(actual[tag]))
        assert base.digest(target) == expected
        for k, v in measured.items():
            sums[k] = max(sums.get(k,0), v) if k == "peak_bytes" else sums.get(k,0) + v
    return sums


def main(options):
    spec = base.read(base.HERE / "inputs.json")
    sources, _ = base.check_installations(options.versions, spec)
    labels = ["/".join(row) for row in product(base.TAGS, ("fresh","upgrade"), base.MODES, ("installed","mirror"))]
    assert len(labels) == 16
    randomizer = random.Random(120147)
    reference_order = randomizer.sample(labels, len(labels))
    positions = [0,1,1,0,1,0,0,1]
    ids = {}
    phases = []
    records = []
    with TemporaryDirectory(prefix="mips-release-placement-", dir=options.versions.parent) as tmp:
        root = Path(tmp)
        fixtures = base.cases(root, base.HERE / "fixtures.zip", spec, options.versions)
        for phase, old_slot in enumerate(positions[:2] if options.smoke else positions):
            # Reinstall both versions even when the same physical assignment repeats.
            # Every written path and inode is retained across all periods.
            assignment = {"r23": old_slot, "r24": 1 - old_slot}
            actual, routes = install(root, options.versions, sources, assignment, ids)
            for label in labels:
                sample(label, fixtures, actual, routes, spec)
            # Each treatment occupies every order position twice within each
            # physical assignment, with one forward and one reverse ordering.
            ordering = reference_order if phase < 4 else reference_order[::-1]
            index = sum(p == old_slot for p in positions[(phase//4)*4:phase])
            offsets = randomizer.sample(range(8*index,8*index+8),8)
            for block, offset in enumerate(offsets[:1] if options.smoke else offsets):
                sequence = ordering[offset:] + ordering[:offset]
                samples = {key:sample(key, fixtures, actual, routes, spec) for key in sequence}
                records.append(dict(period=phase, old_bank=old_slot, order=sequence, step=block, samples=samples))
            phases.append(dict(period=phase, assignment=assignment, files={str(bank)+"/"+name:list(ino) for (bank,name),ino in ids.items()}))
            print("Completed installation period",phase+1,"old release in bank",old_slot,flush=True)
    result = dict(smoke=options.smoke, records=records, periods=phases, cases=sorted(fixtures), sources=sources,
                  inputs=spec["archive"], expected=spec["outputs"], previous_harness=base.digest(Path(base.__file__)),
                  harness=base.digest(Path(__file__)), host=base.platform.platform(), controller=os.environ.get("GITHUB_SHA"))
    temp = options.out.with_suffix(".writing")
    temp.write_text(json.dumps(result,separators=(",",":"))+"\n")
    temp.replace(options.out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("versions",type=lambda s:Path(s).resolve())
    parser.add_argument("out",type=Path)
    parser.add_argument("--smoke",action="store_true")
    main(parser.parse_args())
