"""Time public MIPS relinks with natural bitcode from both fork releases."""
import argparse
import json
import os
import random
import shutil
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

SCRIPTS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SCRIPTS / "mips-lto-phases"))
from producers import FORK, PARENT, unpack
from trace import digest, timed


def reference(directory, case, stage, linker, dst):
    spec = case["manifest"]
    flags = ["-static", "-pie", "--no-dynamic-linker"] if case["pie"] else ["-static"]
    objects = list(spec["objects"])
    if stage != "original":
        objects[objects.index(spec["original"])] = spec["replacement"]
    layout = spec["sectionLayout" if stage == "section" else "layout"]
    subprocess.run([linker, *flags, "-T", layout, "-o", dst, *objects], cwd=directory, check=True)


def execute(path, name, case, original):
    abi, endian = name.split("-")[-2:]
    order = "big" if endian == "be" else "little"
    width = 8 if abi == "n64" else 4
    driver = "qemu-" + ("mips64" if abi == "n64" else "mips") + ("el" if endian == "le" else "")
    proc = subprocess.run([driver, str(path)], capture_output=True, timeout=20)
    assert proc.returncode == (34 if original else 46) and not proc.stderr and len(proc.stdout) == width
    entry = int.from_bytes(path.read_bytes()[24:24 + width], order)
    pc = int.from_bytes(proc.stdout, order) - 8
    assert (pc > entry and (pc - entry) % 65536 == 0) if case["pie"] else pc == entry
    return dict(exit=proc.returncode, entry=entry, runtimeEntry=pc, sha256=digest(path))


def measure(cli, source, output, smoke):
    assert not {"LLVM_OVERRIDE_PRODUCER", "LLD_VERSION"} & os.environ.keys()
    versions = {k: subprocess.check_output([p, "--version"], text=True).strip() for k, p in source.items()}
    assert PARENT in versions["b"] and FORK in versions["c"]
    archives = {"b": SCRIPTS / "mips-lto-cost/inputs.zip", "c": SCRIPTS / "mips-lto-phases/current.zip"}
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        cases = {k: unpack(p, p.with_suffix(".sha256"), root/k, PARENT if k=="b" else FORK) for k,p in archives.items()}
        assert cases["b"].keys() == cases["c"].keys() and len(cases["b"]) == 8
        names = sorted(cases["b"])
        if smoke:
            names = ["thin-pie-n64-le", "full-fixed-o32-be"]
        cells = [(n, mode) for n in names for mode in ("section", "inplace")]
        slots = [root / str(i) / "ld.lld" for i in range(2)]
        for slot in slots:
            slot.parent.mkdir()
            slot.touch(mode=0o755)
        inodes = [p.stat().st_ino for p in slots]
        verified = {}
        checks = {}
        for prod, data in cases.items():
            for name in names:
                item = data[name]
                work = root / prod / name
                (work/"manifest.json").write_text(json.dumps(item["manifest"])+"\n")
                original = work/"original.elf"
                reference(work,item,"original",source[prod],original)
                verified[prod+"/"+name+"/original"] = execute(original,name,item,True)
                for cons in source:
                    for mode in ("section", "inplace"):
                        ref = work / "direct.elf"
                        out = work / "update.elf"
                        reference(work,item,mode,source[cons],ref)
                        argv = [cli,"patch",original,"--relink=manifest.json","--mode="+mode,
                                "--original-linker-path="+str(source[prod]),"--linker-path="+str(source[cons]),"-o",out]
                        subprocess.run(argv,cwd=work,stdout=subprocess.DEVNULL,check=True)
                        assert ref.read_bytes() == out.read_bytes()
                        checks[prod+cons,name,mode] = digest(out)
                        verified[prod+cons+"/"+name+"/"+mode] = execute(out,name,item,False)
        def call(name, mode, key, current):
            prod, cons = key
            work = root / prod / name
            output = work / "update.elf"
            argv = [cli,"patch",work/"original.elf","--relink=manifest.json","--mode="+mode,
                    "--original-linker-path="+str(slots[current.index(prod)]),
                    "--linker-path="+str(slots[current.index(cons)]),"-o",output]
            value = timed(argv, work)
            assert digest(output) == checks[key,name,mode]
            return value
        rows = []
        rng = random.Random(725013)
        warmups = 0
        for epoch, marks in enumerate(("bc",) if smoke else ("bc","cb","cb","bc")):
            for driver, dest in zip(marks,slots):
                shutil.copyfile(source[driver], dest)
                dest.chmod(0o755)
                assert digest(dest) == digest(source[driver])
            assert [p.stat().st_ino for p in slots] == inodes
            for i in range(-1, 1 if smoke else 8):
                if i <= 0 or i%4 == 0:
                    orders = {cell: rng.sample(["bb","bc","cb","cc"],4) for cell in cells}
                for name, mode in rng.sample(cells,len(cells)):
                    order = orders[name,mode]
                    order = order[i%4:] + order[:i%4]
                    values = {key:call(name,mode,key,marks) for key in order}
                    if i == -1:
                        warmups += len(values)
                    else:
                        rows.append(dict(phase=epoch*8+i,epoch=epoch,slots=marks,name=name,mode=mode,order=order,times=values))
            print("Completed driver rotation", epoch+1, flush=True)
    output.mkdir(parents=True,exist_ok=True)
    raw = output/"cli-rows.json"
    raw.write_text(json.dumps(rows,separators=(",",":"))+"\n")
    meta = dict(controller=os.environ.get("GITHUB_SHA"),run=os.environ.get("GITHUB_RUN_ID"),
                cli=digest(cli),sources={"b":PARENT,"c":FORK},versions=versions,drivers={k:digest(p) for k,p in source.items()},
                packages={k:digest(p) for k,p in archives.items()},verified=verified,warmups=warmups,
                measured=4*len(rows),samples=digest(raw),consumer=os.environ.get("NEVERD_SOURCE"))
    (output/"cli-meta.json").write_text(json.dumps(meta,indent=2)+"\n")
    print(f"{len(verified)} verified Linux processes, {meta['measured']} timed CLI calls",flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for name in ("cli","baseline","candidate","output"):
        parser.add_argument("--"+name, required=True, type=Path)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    # Preserve the ld.lld driver name if it is a symlink to lld.
    measure(args.cli.absolute(), {"b":args.baseline.absolute(),"c":args.candidate.absolute()}, args.output, args.smoke)
