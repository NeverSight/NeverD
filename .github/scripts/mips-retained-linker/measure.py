"""Paired full-CLI latency from old and new LLD sources linked to the same published r24 SDK."""
import argparse
import itertools
import json
import os
import random
import shutil
import subprocess
import time
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile

import qualify


def timed(command, directory):
    start = time.perf_counter_ns()
    with subprocess.Popen(command, cwd=directory, stdout=subprocess.DEVNULL) as proc:
        if os.name == "nt":
            proc.wait(timeout=120)
            cpu = None
        else:
            pid, status, usage = os.wait4(proc.pid, 0)
            assert pid == proc.pid
            proc.returncode = os.waitstatus_to_exitcode(status)
            cpu = round((usage.ru_utime + usage.ru_stime) * 1e9)
        wall = time.perf_counter_ns() - start
        if proc.returncode:
            raise subprocess.CalledProcessError(proc.returncode,command)
    return {"wall":wall, "cpu":cpu}


def measure(archive, base, candidate, cli, products, smoke, stock=False):
    shapes = sorted(s for s in qualify.read(products/"products.json")["cases"]
                    if s.endswith(("o32-be","n64-le")))
    assert len(shapes) == 8
    if smoke:
        shapes = ["full-fixed-o32-be","thin-pie-n64-le"]
    rows = []
    warmups = 0
    rng = random.Random(927015)
    with ZipFile(archive) as z, TemporaryDirectory(prefix="retained sdk cli ") as raw:
        root=Path(raw)
        data=json.loads(z.read("inputs.json"))
        assert data["producer"]==qualify.OLD
        cells={}
        for shape in shapes:
            case=data["cases"][shape]
            work=root/shape
            qualify.restore(z, case, work)
            for mode in ("section","inplace"):
                out=work/"updated.elf"
                qualify.direct(base, case, mode, out, work)
                old=qualify.digest(out)
                new=qualify.digest(products/shape/(mode+".elf"))
                command=[cli,"patch",products/shape/"original.elf","--relink=manifest.json","--mode="+mode,
                         "--original-linker-path="+str(base),"-o",out]
                cells[shape,mode]=(work,command,out,{"a":old,"b":new,"d":old})
        slots=[root/str(i)/("ld.lld"+qualify.EXE) for i in range(3)]
        for slot in slots:
            slot.parent.mkdir()
        rotations=("abd",) if smoke else ("abd","bda","dab")
        for epoch,rotation in enumerate(rotations):
            for slot,label in zip(slots,rotation):
                src=candidate if label=="b" else base
                tmp=slot.with_name("copy"+qualify.EXE)
                shutil.copy2(src,tmp)
                os.replace(tmp,slot)
                assert qualify.digest(slot)==qualify.digest(src)
            for phase in range(-1,1 if smoke else 12):
                if phase<=0 or phase%6==0:
                    order={cell:rng.sample(list(itertools.permutations("abd")),6) for cell in cells}
                for cell in rng.sample(list(cells),len(cells)):
                    sequence=order[cell][phase%6]
                    work,cmd,out,expected=cells[cell]
                    samples={}
                    for label in sequence:
                        samples[label]=timed([*cmd,"--linker-path="+str(slots[rotation.index(label)])],work)
                        assert qualify.digest(out)==expected[label]
                    if phase<0:
                        warmups+=3
                    else:
                        rows.append(dict(name=cell[0],mode=cell[1],phase=epoch*12+phase,slots=rotation,order=sequence,times=samples))
            print("Verified timing rotation",epoch+1,flush=True)
    assert (len(rows),warmups)==((4,12) if smoke else (576,144))
    if stock:
        products=products/"stock"
        products.mkdir(exist_ok=True)
    raw=products/"times.json";qualify.write(raw,rows)
    qualify.write(products/"measurement.json",dict(controller=os.getenv("GITHUB_SHA"),measured=3*len(rows),warmup=warmups,
         source=qualify.digest(Path(__file__)),samples=qualify.digest(raw),old=qualify.digest(base),candidate=qualify.digest(candidate),
         cli=qualify.digest(cli),inputs=qualify.digest(archive),cpu_scope="unavailable" if os.name=="nt" else "command and waited-for children",
         wall_scope="complete public CLI",slot_strategy="rotate all three native files across paths, then warm each path",
         placebo="a,d are identical r24 binaries",phases_per_slot_order=12,smoke=smoke))


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--smoke",action="store_true")
    parser.add_argument("--stock",action="store_true",help="measure the complete candidate SDK toolchain")
    args=parser.parse_args()
    name="ld.lld"+qualify.EXE
    measure(qualify.ROOT/".github/scripts/mips-lto-cost/inputs.zip",qualify.ROOT/"drivers/original"/name,
            qualify.ROOT/"drivers"/("current" if args.stock else "retained")/name,qualify.CONSUMER/"build-check/bin"/("neverd"+qualify.EXE),
            qualify.ROOT/"products",args.smoke,args.stock)
