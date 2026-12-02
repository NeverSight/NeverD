"""Cross each native LLD with bitcode emitted naturally by both complete fork toolchains."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from trace import PARENT, STAGES, digest, link

HERE = Path(__file__).resolve().parent
FORK = "76f4fac4781bfba671631ffabcb21ccd9bd58125"


def unpack(archive, expected, dest, revision):
    assert digest(archive) == expected.read_text().strip()
    with ZipFile(archive) as z:
        manifest = json.loads(z.read("inputs.json"))
        assert manifest["producer"] == revision
        cases = {n: c for n, c in manifest["cases"].items() if n.endswith(("o32-be", "n64-le"))}
        assert len(cases) == 8
        for name, case in cases.items():
            directory = dest / name
            directory.mkdir(parents=True)
            for filename, h in case["inputs"].items():
                assert Path(filename).name == filename
                blob = z.read("objects/" + h)
                assert hashlib.sha256(blob).hexdigest() == h
                (directory / filename).write_bytes(blob)
    return cases


def main():
    parser = argparse.ArgumentParser()
    for arg in ("baseline", "candidate", "output"):
        parser.add_argument("--" + arg, type=Path, required=True)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    drivers = {k: p.resolve() for k, p in (("b", args.baseline), ("c", args.candidate))}
    assert "LLVM_OVERRIDE_PRODUCER" not in os.environ
    os.environ["LLD_VERSION"] = "Linker: LLD 23.0.0 (https://github.com/NeverSight/llvm-project " + PARENT + ")"
    old = HERE.parent / "mips-lto-cost"
    data = {"b": (old / "inputs.zip", old / "inputs.sha256", PARENT), "c": (HERE / "current.zip", HERE / "current.sha256", FORK)}
    with TemporaryDirectory() as work:
        root = Path(work)
        cases = {key: unpack(pack, side, root / key, rev) for key, (pack, side, rev) in data.items()}
        assert cases["b"].keys() == cases["c"].keys()
        cells = [(n, s) for n in sorted(cases["b"]) for s in STAGES]
        if args.smoke:
            cells = [("full-fixed-o32-be", "section"), ("thin-pie-n64-le", "inplace")]
        slots = [root / ("slot" + str(i)) / "ld.lld" for i in range(2)]
        for s in slots:
            s.parent.mkdir()
            s.touch(mode=0o755)
        inodes = [s.stat().st_ino for s in slots]
        result = []
        rng = random.Random(2109)
        for epoch, marks in enumerate(("bc",) if args.smoke else ("bc", "cb", "cb", "bc")):
            for mark, s in zip(marks, slots):
                shutil.copyfile(drivers[mark], s)
                s.chmod(0o755)
                assert digest(s) == digest(drivers[mark])
            assert [s.stat().st_ino for s in slots] == inodes
            for trace in (False, True):
                for r in range(-1, 1 if args.smoke else 4):
                    for n, stage in rng.sample(cells, len(cells)):
                        order = ["bb", "bc", "cb", "cc"]
                        seed = int.from_bytes(hashlib.sha256(f"{epoch}/{trace}/{n}/{stage}".encode()).digest()[:8], "little")
                        random.Random(seed).shuffle(order)
                        shift = r % 4
                        order = order[shift:] + order[:shift]
                        values = {}
                        for key in order:
                            producer, consumer = key
                            values[key] = link(slots[marks.index(consumer)], root / producer / n,
                                               cases[producer][n], stage, trace)
                        if r >= 0:
                            result.append(dict(epoch=epoch, slots=marks, round=r, case=n, stage=stage,
                                               traced=trace, order=order, values=values))
    args.output.mkdir(exist_ok=True, parents=True)
    raw = args.output / "producer-rows.json"
    raw.write_text(json.dumps(result, separators=(",", ":")) + "\n")
    meta = dict(measured=4*len(result), samples=digest(raw), drivers={k: digest(p) for k, p in drivers.items()},
                packages={revision: digest(pack) for pack, _, revision in data.values()},
                controller=os.environ.get("GITHUB_SHA"), run=os.environ.get("GITHUB_RUN_ID"))
    (args.output / "producer-meta.json").write_text(json.dumps(meta, indent=2) + "\n")
    print(meta, flush=True)


if __name__ == "__main__":
    main()
