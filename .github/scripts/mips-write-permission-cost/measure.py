"""Compare the integrated Release clients with their own published SDKs on one macOS runner."""
import argparse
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

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, os.environ.get("MIPS_COMMAND_CLOCK", str(ROOT / "timing/.github/scripts/mips-r25-command-cost")))
from attribute import ORDERS
from command_time import Clock
from release_clients import bind
from cost_inputs import FORKS, TOOLS, prepare

DESIGN = json.loads((HERE / "design.json").read_bytes())
EPOCHS = 16
CYCLES = 4

def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def save(file, value):
    file.write_text(json.dumps(value, sort_keys=True, indent=2) + "\n")

def effect(rows, metric, contrast):
    values = []
    for phase in range(EPOCHS*CYCLES):
        deltas = []
        for row in rows:
            if row["phase"] != phase:
                continue
            times = {k:s[metric]/1e6 for k,s in row["times"].items()}
            if contrast == "release":
                delta = (times["b"]+times["d"]-times["a"]-times["c"])/2
            else:
                x,y = ("c","a") if contrast == "same-base" else ("d","b")
                delta = times[x]-times[y]
            deltas.append(delta)
        values.append(statistics.mean(deltas))
    # Keep all cycles from a chosen epoch and preserve the count for each disk-slot rotation.
    groups = [list(range(rotation,EPOCHS,4)) for rotation in range(4)]
    samples = []
    rng = random.Random(735261)
    for _ in range(12000):
        epochs = [rng.choice(group) for group in groups for _ in group]
        samples.append(statistics.median(values[e*CYCLES+c] for e in epochs for c in range(CYCLES)))
    samples.sort()
    return dict(ms=statistics.median(values), ci95_ms=[samples[300],samples[11699]], family98_75_ms=[samples[75],samples[-76]], phases=values)

def validate_clients(base, current):
    for directory, revision, llvm in zip((base, current), DESIGN["source"], FORKS, strict=True):
        actual = (directory / "revision").read_text().strip()
        if actual != revision:
            raise ValueError(f"{directory}: expected source {revision}, found {actual}")
        if llvm not in (directory / "sdk-buildinfo.txt").read_text():
            raise ValueError(f"{directory}: missing SDK revision {llvm}")


def measure(work, tasks, args):
    slots = [work/("slot-"+str(i)) for i in range(4)]
    for slot in slots:
        slot.mkdir()
    labels = dict(a=args.base, c=args.base, b=args.current, d=args.current)
    identities = {key:{n:sha(path/n) for n in ("neverd","libneverd.dylib")} for key,path in labels.items()}
    assert identities["a"] == identities["c"] and identities["b"] == identities["d"]
    assert identities["a"]["neverd"] != identities["b"]["neverd"]
    clock = Clock()
    calibration = clock.check(work)
    rows, starts = [], []
    warmups = 0
    keys = sorted(tasks)
    rng = random.Random(194673)
    for epoch in range(EPOCHS):
        rotation = ("abcd","bcda","cdab","dabc")[epoch%4]
        for i, cell in enumerate(rotation):
            for filename in identities[cell]:
                shutil.copy2(labels[cell]/filename,slots[i]/filename)
            assert bind(slots[i]) == identities[cell]["libneverd.dylib"]
        for cycle in range(-1,CYCLES):
            for key in rng.sample(keys,len(keys)):
                case,command,dest,expected = tasks[key]
                order = ORDERS[(keys.index(key)+cycle+epoch)%4]
                times = {}
                for cell in order:
                    slot = slots[rotation.index(cell)]
                    os.environ["DYLD_LIBRARY_PATH"] = str(slot)
                    times[cell] = clock.measure([slot/"neverd",*command],case)
                    assert sha(dest)==expected
                if cycle < 0:
                    warmups += 4
                else:
                    rows.append(dict(key=key,epoch=epoch,phase=CYCLES*epoch+cycle,order=order,rotation=rotation,times=times))
        for i in range(8):
            startup = {}
            for cell in ORDERS[(i+epoch)%4]:
                slot=slots[rotation.index(cell)]
                os.environ["DYLD_LIBRARY_PATH"]=str(slot)
                startup[cell]=clock.measure([slot/"neverd","--version"],work)
            starts.append(startup)
        print("Completed epoch",epoch+1,flush=True)
    assert (4*len(rows),warmups,4*len(starts))==(6144,1536,512)
    save(args.out/"timings.json",rows)
    save(args.out/"startup.json",starts)
    effects={f"{kind}/{mode}/{metric}/{contrast}":effect(
                 [row for row in rows if row["key"][1:]==(kind,mode)],metric,contrast)
             for kind in ("versioned","table-mixed") for mode in ("section","inplace") for metric in ("cpu","wall") for contrast in ("release","same-base","same-current")}
    save(args.out/"measured.json",dict(controller=os.environ["GITHUB_SHA"],primary=DESIGN["primary"],effects=effects,
        calibration=calibration,workload=sha(HERE/"workload.json"),timings=sha(args.out/"timings.json"),
        startup=sha(args.out/"startup.json"),identities=identities,source=DESIGN["source"],tools=TOOLS,
        measured=6144,warmups=warmups,startups=512))
    print("Primary elapsed and CPU effects (ms)", {key: effects[key]["ms"] for key in DESIGN["primary"]}, flush=True)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ("old","new","runtimes","base","current","out"):
        parser.add_argument("--"+name,required=True,type=lambda arg:Path(arg).resolve())
    parser.add_argument("--product-scripts",type=lambda arg:Path(arg).resolve(),default=ROOT/"product/scripts")
    parser.add_argument("--prepare-only",action="store_true")
    args=parser.parse_args()
    args.out.mkdir(parents=True,exist_ok=True)
    if not args.prepare_only:
        validate_clients(args.base, args.current)
    with tempfile.TemporaryDirectory(prefix="mips-public-writes-") as temp:
        work=Path(temp)
        tasks=prepare(work,args)
        if not args.prepare_only:
            measure(work,tasks,args)
