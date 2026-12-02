"""Compare a single LLD source against two actual LLVM bitcode readers."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
from tempfile import TemporaryDirectory

SCRIPTS = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("public_relink_cli", SCRIPTS/"mips-lto-cli-cost/compare.py")
public_cli = importlib.util.module_from_spec(spec)
spec.loader.exec_module(public_cli)
execute, reference = public_cli.execute, public_cli.reference
from producers import FORK, PARENT, unpack
from trace import digest, timed


def main(args):
    assert not {"LLD_VERSION", "LLVM_OVERRIDE_PRODUCER", "LLVM_FORCE_VC_REVISION"} & os.environ.keys()
    source = {key: getattr(args, key).absolute() for key in ("old", "new", "retained", "current")}
    cli = args.cli.absolute()
    versions = {k: subprocess.check_output([p, "--version"], text=True).strip() for k, p in source.items()}
    assert PARENT in versions["old"] and FORK in versions["new"]
    assert versions["retained"] == versions["current"] and args.revision in versions["retained"]
    assert PARENT not in versions["retained"] and FORK not in versions["current"]
    packages = {"old": SCRIPTS/"mips-lto-cost/inputs.zip", "new": SCRIPTS/"mips-lto-phases/current.zip"}
    metrics = []
    verified = {}
    warmups = 0
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        data = {k: unpack(p, p.with_suffix(".sha256"), root/k, PARENT if k == "old" else FORK)
                for k, p in packages.items()}
        assert data["old"].keys() == data["new"].keys() and len(data["old"]) == 8
        slots = [root/"slots"/str(i)/"ld.lld" for i in range(4)]
        for slot in slots:
            slot.parent.mkdir(parents=True)
            slot.touch(mode=0o755)
        inodes = [p.stat().st_ino for p in slots]
        for kind, cases in data.items():
            # The two identical control drivers measure path and timer variation.
            builds = {"a": source[kind], "b": source["retained"], "c": source["current"], "d": source[kind]}
            cells = [(n, m) for n in sorted(cases) for m in ("inplace", "section")]
            if args.smoke:
                cells = [cell for cell in cells if cell[0] in ("full-fixed-o32-be", "thin-pie-n64-le")]
            checks = {}
            for name in sorted({n for n, _ in cells}):
                case = cases[name]
                directory = root/kind/name
                (directory/"manifest.json").write_text(json.dumps(case["manifest"])+"\n")
                original = directory/"original.elf"
                reference(directory, case, "original", source[kind], original)
                verified[f"{kind}/{name}/original"] = execute(original, name, case, True)
                for mode in ("section", "inplace"):
                    for code in "abc":
                        direct = directory/"direct.elf"
                        reference(directory, case, mode, builds[code], direct)
                        output = directory/"updated.elf"
                        command = [cli, "patch", original, "--relink=manifest.json", "--mode="+mode,
                                   "--original-linker-path="+str(source[kind]), "--linker-path="+str(builds[code]), "-o", output]
                        subprocess.run(command, cwd=directory, stdout=subprocess.DEVNULL, check=True)
                        assert direct.read_bytes() == output.read_bytes()
                        checks[name, mode, code] = digest(output)
                        verified[f"{kind}/{name}/{mode}/{code}"] = execute(output, name, case, False)
                    assert checks[name, mode, "b"] == checks[name, mode, "c"]
                    checks[name, mode, "d"] = checks[name, mode, "a"]
            rng = random.Random(92824)
            rotations = ("abcd",) if args.smoke else ("abcd", "bcda", "cdab", "dabc")
            for epoch, order in enumerate(rotations):
                for key, dest in zip(order, slots):
                    shutil.copyfile(builds[key], dest)
                    dest.chmod(0o755)
                    assert digest(dest) == digest(builds[key])
                assert [p.stat().st_ino for p in slots] == inodes
                for i in range(-1, 1 if args.smoke else 8):
                    if i <= 0 or i % 4 == 0:
                        starting = {cell: rng.sample(list("abcd"), 4) for cell in cells}
                    for name, mode in rng.sample(cells, len(cells)):
                        d = root/kind/name
                        output = d/"updated.elf"
                        seq = starting[name, mode]
                        seq = seq[i % 4:] + seq[:i % 4]
                        readings = {}
                        for key in seq:
                            command = [cli, "patch", d/"original.elf", "--relink=manifest.json", "--mode="+mode,
                                       "--original-linker-path="+str(source[kind]),
                                       "--linker-path="+str(slots[order.index(key)]), "-o", output]
                            readings[key] = timed(command, d)
                            assert digest(output) == checks[name, mode, key]
                        if i < 0:
                            warmups += len(seq)
                        else:
                            metrics.append(dict(producer=kind, phase=epoch*8+i, slots=order, name=name,
                                                mode=mode, order=seq, times=readings))
                print(kind, "rotation", epoch+1, flush=True)
    args.output.mkdir(parents=True, exist_ok=True)
    raw = args.output/"times.json"
    raw.write_text(json.dumps(metrics, separators=(",", ":"))+"\n")
    meta = dict(controller=os.environ.get("GITHUB_SHA"), run=os.environ.get("GITHUB_RUN_ID"),
                revision=args.revision, cli=digest(cli), drivers={k:digest(p) for k,p in source.items()},
                versions=versions, cores={"retained":PARENT,"current":FORK}, checks=verified,
                inputs={k:digest(p) for k,p in packages.items()}, warmups=warmups,
                measured=4*len(metrics), samples=digest(raw), source=digest(Path(__file__)))
    (args.output/"meta.json").write_text(json.dumps(meta, indent=2)+"\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for k in ("cli", "old", "new", "retained", "current", "output"):
        parser.add_argument("--"+k, type=Path, required=True)
    parser.add_argument("--revision", required=True)
    parser.add_argument("--smoke", action="store_true")
    main(parser.parse_args())
