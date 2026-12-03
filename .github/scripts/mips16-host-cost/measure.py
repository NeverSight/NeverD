"""Time complete MIPS relinks with matched toolchains and retained bitcode on a dedicated macOS runner."""
import json
import os
from pathlib import Path
import random
import shutil
import statistics as stats
import subprocess
import sys
import tarfile
from time import perf_counter_ns

root = Path.cwd()
project = root / "consumer"
sys.path.insert(0, str(project / "scripts"))
import check_mips_relink_float_archive as fixture
import check_mips_elf_relink as relink

OLD = "0afaa67ec93f3460fbffed6b31dab8dc24df8c21"
NEW = "a18ac53d7f062522d6667c2f6afc2236764e8c29"
cli = project / "build-check/bin/neverd"
work = root / "cost-work"
products = root / "cost-products"
for path in (work, products):
    path.mkdir(exist_ok=True)


def unpack(label, revision):
    receipt = root / ("source-" + label)
    meta = json.loads((receipt / "mac-fork-tools.json").read_bytes())
    source = json.loads((receipt / "source.json").read_bytes())
    archive = receipt / "mac-fork-tools.tar.gz"
    if meta["source"] != revision or source["source"] != revision or source["tree"] != meta["tree"]:
        raise ValueError("Unexpected fork in " + label)
    if relink.digest(archive) != meta["archive"]:
        raise ValueError("Unexpected tool archive for " + label)
    prefix = work / "tools" / label
    seen = set()
    with tarfile.open(archive, "r|gz") as transport:
        for entry in transport:
            name = Path(entry.name)
            if (name.is_absolute() or ".." in name.parts or not entry.isfile()
                    or entry.name not in meta["files"] or entry.name in seen):
                raise ValueError(f"Unexpected archive member {name}")
            target = prefix / name
            target.parent.mkdir(parents=True, exist_ok=True)
            with transport.extractfile(entry) as src, target.open("wb") as dest:
                shutil.copyfileobj(src, dest)
            if relink.digest(target) != meta["files"][entry.name]:
                raise ValueError(f"Wrong hash for {name}")
            if name.parts[0] == "bin":
                target.chmod(0o755)
            seen.add(entry.name)
    if seen != meta["files"].keys():
        raise ValueError("Incomplete tool set for " + label)
    tools = relink.tools_in(prefix / "bin")
    for exe in (tools.clang, tools.lld):
        if revision not in subprocess.check_output([exe, "--version"], text=True):
            raise ValueError(f"Wrong version in {exe}")
    return tools


def measure(args, directory):
    started = perf_counter_ns()
    with subprocess.Popen(args, cwd=directory, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as command:
        pid, status, usage = os.wait4(command.pid, 0)
        command.returncode = os.waitstatus_to_exitcode(status)
        if pid != command.pid or command.returncode:
            raise RuntimeError(command.stderr.read().decode(errors="replace"))
    return [(usage.ru_utime + usage.ru_stime) * 1000, (perf_counter_ns() - started) / 1e6]


tools = {k: unpack(k, rev) for k, rev in (("old", OLD), ("new", NEW))}
variants = {"a": ("old", "old"), "b": ("new", "new"), "c": ("old", "new"), "d": ("old", "old")}
oracles = {k: {} for k in "abc"}
cells = []
for abi in relink.ABIS:
    for little in (False, True):
        profile = relink.Profile(abi, little)
        for encoding in fixture.ENCODINGS:
            case = f"{profile.name}/{encoding}"
            for label, tool in tools.items():
                directory = work / label / case
                directory.mkdir(parents=True)
                variant = "a" if label == "old" else "b"
                hashes = fixture.build(profile, encoding, tool, cli, directory, products / variant / case)
                manifest = json.loads((directory / "build.json").read_bytes())
                manifest["replacement"] = "updated.o"
                relink.encode(directory / "build.json", manifest)
                oracles[variant][case] = hashes
            old = work / "old" / case
            manifest = json.loads((old / "build.json").read_bytes())
            mixed = products / "c" / case
            mixed.mkdir(parents=True)
            shutil.copy2(products / "a" / case / "original.elf", mixed / "original.elf")
            oracles["c"][case] = {"original": oracles["a"][case]["original"]}
            retained = [("updated.o" if path == manifest["original"] else path) for path in manifest["objects"]]
            for mode in relink.MODES:
                image = mixed / (mode + ".elf")
                layout = manifest["sectionLayout" if mode == "section" else "layout"]
                relink.run([tools["new"].lld, "-static", "-T", layout, "-o", image, *retained], cwd=old)
                oracles["c"][case][mode] = relink.digest(image)
                cells.append((case, mode))

for variant, cases in oracles.items():
    relink.encode(products / variant / "programs.json", cases)
if len(cells) != 36:
    raise ValueError("Missing benchmark configuration")

# Use byte-identical LLDs on separate inodes for the two installation policies.
# Changing the link count of the replaced file must not touch the installed one.
fixed = {}
replaced = {}
for label, tool in tools.items():
    installed = work / "installed" / label
    installed.mkdir(parents=True)
    fixed[label] = installed / "ld.lld"
    os.link(tool.lld, fixed[label])
    rotating = work / "replaced" / label
    rotating.mkdir(parents=True)
    replaced[label] = rotating / "ld.lld"
    shutil.copy2(tool.lld, replaced[label])
    assert relink.digest(replaced[label]) == relink.digest(tool.lld)
    assert not os.path.samefile(fixed[label], replaced[label])
active = work / "replaced/ld.lld"
swap = active.with_name("next")
def drivers(policy, producer, update):
    if policy == "installed":
        return tools[producer].lld, fixed[update]
    os.link(replaced[update], swap)
    os.replace(swap, active)
    swap.unlink(missing_ok=True)
    return replaced[producer], active

def summarize(rows, by_encoding=False):
    summary = {}
    for policy in ("installed", "replaced"):
        for mode in relink.MODES:
            for encoding in (("all", *fixture.ENCODINGS) if by_encoding else ("all",)):
                selected = [r for r in rows if r["installation"] == policy and r["mode"] == mode
                            and (encoding == "all" or r["case"].endswith("/" + encoding))]
                for metric, column in (("cpu",0), ("wall",1)):
                    for compare, variant in (("matched","b"), ("retained","c"), ("repeat-baseline","d")):
                        differences, bases = [], []
                        for phase in range(24):
                            times = [r["milliseconds"] for r in selected if r["phase"] == phase]
                            assert len(times) == (18 if encoding == "all" else 6)
                            baseline = [r["a"][column] if variant == "d" else
                                        (r["a"][column] + r["d"][column]) / 2 for r in times]
                            bases.append(stats.mean(baseline))
                            differences.append(stats.mean(r[variant][column] - prior
                                                          for r,prior in zip(times, baseline)))
                        rng = random.Random(69037)
                        bootstrap = sorted(stats.median(rng.choices(differences,k=24)) for _ in range(4096))
                        summary["/".join((policy,mode,encoding,metric,compare))] = dict(
                            ms=stats.median(differences), ci95=[bootstrap[102],bootstrap[-103]],
                            baseline_ms=stats.median(bases))
    return summary

# Alternate the two installation policies within each cell, and use the same
# Williams design for the four variants under either installation policy.
orders = ("abdc", "bcad", "cdba", "dacb")
rng = random.Random(20261203)
samples = []
previous = {"installed":None, "replaced":None}
for phase in range(-2,24):
    schedule = list(enumerate(cells))
    rng.shuffle(schedule)
    for ix,(case,mode) in schedule:
        order = orders[(phase + ix) % 4]
        policies = ("installed","replaced") if (phase + ix) % 2 else ("replaced","installed")
        for position, policy in enumerate(policies):
            before = previous[policy]
            observed = {}
            for variant in order:
                producer,update = variants[variant]
                original,driver = drivers(policy, producer, update)
                directory = work / producer / case
                actual = "a" if variant == "d" else variant
                cmd = [cli, "patch", products / actual / case / "original.elf", "--mode=" + mode,
                       "--relink=build.json", "--original-linker-path=" + str(original),
                       "--linker-path=" + str(driver), "-o", "timed.elf"]
                observed[variant] = measure(cmd, directory)
                if relink.digest(directory / "timed.elf") != oracles[actual][case][mode]:
                    raise ValueError((policy, variant, case, mode))
                previous[policy] = update
            if phase >= 0:
                samples.append(dict(phase=phase,case=case,mode=mode,order=order,position=position,
                                    installation=policy,previous=before,milliseconds=observed))
    if phase in (0,7,15,23):
        print("Completed", phase+1, "timed phases", flush=True)
relink.encode(products / "samples.json", samples)
summary = summarize(samples, by_encoding=True)
reviewed = subprocess.check_output(["git","rev-parse","HEAD"], cwd=project, text=True).strip()
relink.encode(products / "measurement.json", dict(
    old=OLD,new=NEW,consumer=reviewed,cli=relink.digest(cli),library=relink.digest(cli.with_name("libneverd.dylib")),
    tools={k:[relink.digest(t.clang),relink.digest(t.lld)] for k,t in tools.items()},
    samples=relink.digest(products / "samples.json"), commands=4*len(samples),warmups=2*36*4*2,cases=len(cells),
    summary=summary,method=relink.digest(Path(__file__))))
print(json.dumps({k:v for k,v in summary.items() if "/all/cpu/" in k}, indent=2), flush=True)
