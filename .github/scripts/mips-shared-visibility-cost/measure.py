"""Measure complete macOS MIPS shared-object updates on the same 18 inputs as the desktop comparison."""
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
sys.path.insert(0, str(HERE.parent / "mips-r25-command-cost"))
from attribute import ORDERS
from command_time import Clock
from release_clients import bind

FORKS = ("a18ac53d7f062522d6667c2f6afc2236764e8c29", "57b005c9e6d71aaa757007f17d2c079dae269838")
TOOLS = (("827466320d54657235b6354268def8cf9e928fd297b8d7a7c2e3a770036323d4", "26f0332fc7dc16c34e158252b94be2d8c82dccb598089f39ef2257bb9683a60e"),
         ("0de9e65a01da2e9ecebe1bafb7a4ab74f20d1a24ba8dd397dd001a2d7f93e284", "a78af0ce9d98b5d2bd90295337a2e8dbe80d7f1addc1d316f2263f941ca88a76"))
CLIENTS = ("1de5c74d6599a0f41f4d56e028d3b79a3d57831c", "257cffba4c2ad823a6d293c00ad66589cb41cc05")
EPOCHS = 12
CYCLES = 4

def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()

def save(file, value):
    file.write_text(json.dumps(value, sort_keys=True, indent=2) + "\n")

def run(*args, cwd):
    subprocess.run(args, cwd=cwd, check=True, capture_output=True, timeout=120)

def prepare(work, args):
    sys.path.insert(0, str(args.product_scripts))
    from check_mips_relink_dynamic import c_target_flags, dynamic_profiles

    rows = json.loads((HERE / "workload.json").read_bytes())
    profiles = dict(dynamic_profiles((2,)))
    for directory, revision, checksums in zip((args.old, args.new), FORKS, TOOLS):
        for name, expected in zip(("clang", "ld.lld"), checksums):
            exe = directory / name
            assert sha(exe) == expected and revision in subprocess.check_output([exe, "--version"], text=True)
    tasks = {}
    snapshots = args.out / "images"
    for key, reference in sorted(rows.items()):
        tag, visibility = key.split("/")
        profile = profiles[tag]
        case = work / key
        case.mkdir(parents=True)
        for file in ("bindings.c", "calc.c"):
            shutil.copy2(args.fixtures / file, case / file)
        for tool, file, obj, define in [(args.old, "bindings.c", "bindings.o", '-DVIS="' + visibility + '"'),
                                         (args.old, "calc.c", "calc.o", "-DDELTA=5"),
                                         (args.new, "calc.c", "new.o", "-DDELTA=9")]:
            run(tool / "clang", *c_target_flags(profile), "-ffunction-sections", define, "-c", file, "-o", obj, cwd=case)
        for name, section, which in [("base.ld", ".calc.base", "AFTER"), ("moved.ld", ".calc.update", "BEFORE")]:
            (case / name).write_text(f"SECTIONS {{ {section} : {{ *(.text.calc) }} }} INSERT {which} .text;\n")
        save(case / "build.json", dict(shared=True, objects=["bindings.o", "calc.o"], original="calc.o",
            replacement="new.o", function="calc", layout="base.ld", sectionLayout="moved.ld", section=".calc.update", linuxPageSize=4096))
        assert {n:sha(case/n) for n in reference["inputs"]} == reference["inputs"]
        for mode, linker, script, obj in [("original",args.old,"base.ld","calc.o"), ("section",args.new,"moved.ld","new.o"),
                                           ("inplace",args.new,"base.ld","new.o")]:
            image = case / (mode + ".so")
            run(linker / "ld.lld", "-shared", "--soname", "libcalculations.so.1", "-T", script, "-o", image,
                "bindings.o", obj, cwd=case)
            expected = reference["images"][mode]
            assert sha(image) == expected
            name = snapshots / tag / f"{visibility}-{mode}.so"
            name.parent.mkdir(parents=True, exist_ok=True)
            if mode == "original":
                shutil.copy2(image, name)
                continue
            dest = case / "updated.so"
            command = ["patch", case / "original.so", "--relink=build.json", "--mode=" + mode,
                       "--original-linker-path=" + str(args.old / "ld.lld"), "--linker-path=" + str(args.new / "ld.lld"), "-o", dest]
            for client in (args.base,args.current):
                os.environ["DYLD_LIBRARY_PATH"] = str(client)
                run(client / "neverd", *command, cwd=case)
                assert sha(dest) == expected
            shutil.copy2(dest,name)
            tasks[(tag,visibility,mode)] = (case,command,dest,expected)
    assert len(tasks) == 36 and len(list(snapshots.glob("*/*.so"))) == 54
    return tasks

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
    return dict(ms=statistics.median(values), ci95_ms=[samples[300],samples[11699]], phases=values)

def measure(work, tasks, args):
    slots = [work/("slot-"+str(i)) for i in range(4)]
    for slot in slots:
        slot.mkdir()
    labels = dict(a=args.base, c=args.base, b=args.current, d=args.current)
    identities = {key:{n:sha(path/n) for n in ("neverd","libneverd.dylib")} for key,path in labels.items()}
    assert identities["a"]["neverd"] != identities["b"]["neverd"] and identities["a"]["libneverd.dylib"] == identities["b"]["libneverd.dylib"]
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
    assert (4*len(rows),warmups,4*len(starts))==(6912,1728,384)
    save(args.out/"timings.json",rows)
    save(args.out/"startup.json",starts)
    effects={f"{mode}/{metric}/{contrast}":effect([row for row in rows if row["key"][2]==mode],metric,contrast)
             for mode in ("section","inplace") for metric in ("cpu","wall") for contrast in ("release","same-base","same-current")}
    save(args.out/"measured.json",dict(controller=os.environ["GITHUB_SHA"],primary="section/wall/release",effects=effects,
        calibration=calibration,workload=sha(HERE/"workload.json"),timings=sha(args.out/"timings.json"),
        startup=sha(args.out/"startup.json"),identities=identities,source=CLIENTS,tools=TOOLS,
        measured=6912,warmups=warmups,startups=384))
    print("Primary elapsed time (ms)",effects["section/wall/release"],flush=True)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ("old","new","fixtures","base","current","out"):
        parser.add_argument("--"+name,required=True,type=lambda arg:Path(arg).resolve())
    parser.add_argument("--product-scripts",type=lambda arg:Path(arg).resolve(),default=ROOT/"product/scripts")
    parser.add_argument("--prepare-only",action="store_true")
    args=parser.parse_args()
    args.out.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="mips-visibility-") as temp:
        work=Path(temp)
        tasks=prepare(work,args)
        if not args.prepare_only:
            measure(work,tasks,args)
