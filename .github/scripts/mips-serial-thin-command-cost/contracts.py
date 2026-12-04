"""Verify serial scheduling on real retained MIPS archive members outside the timed region."""
import json
from pathlib import Path
import subprocess

from build import checksum


def run(arguments, directory):
    subprocess.run(arguments, cwd=directory, check=True, timeout=90)


def check(jobs, drivers, output):
    schedules = {}
    trace = output / "link.json"
    selected = output / "selected.tsv"
    product = output / "check.elf"
    for (age, case, version), (work, _, expected) in sorted(jobs.items()):
        if not case.endswith("/thin"):
            continue
        recipe = json.loads((work / "build.json").read_bytes())
        objects = [recipe["replacement"] if item == recipe["original"] else item for item in recipe["objects"]]
        for threads in (1, 2):
            run([drivers[version], "-static", "--threads=" + str(threads), "--time-trace=" + str(trace),
                 "--time-trace-granularity=0", "--why-extract=" + str(selected), "-T", recipe["layout"],
                 *objects, "-o", product], work)
            assert checksum(product) == expected["inplace"]
            events = json.loads(trace.read_bytes())["traceEvents"]
            main, = [e["tid"] for e in events if e.get("ph") == "X" and e["name"] == "ExecuteLinker"]
            backends = [e for e in events if e.get("ph") == "X" and e["name"] == "Run ThinLTO backend thread (in-process)"]
            assert len(backends) == 2 and len(selected.read_text().splitlines()) == 3
            active = sorted({e["tid"] for e in backends})
            if version == "trial" and threads == 1:
                assert active == [main]
            else:
                assert main not in active and 1 <= len(active) <= threads
            schedules[f"{case}/{version}/{threads}"] = dict(
                caller=active == [main], threads=len(active), image=checksum(product),
                selected=selected.read_text().splitlines()[1:], modules=[e["args"]["detail"] for e in backends])
    assert len(schedules) == 36
    for path in (trace, selected, product):
        path.unlink()
    proof = dict(schedules=schedules)
    (output / "contracts.json").write_text(json.dumps(proof, sort_keys=True, indent=2) + "\n")
    return checksum(output / "contracts.json")
