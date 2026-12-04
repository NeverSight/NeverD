"""Verify serial scheduling on real retained MIPS archive members outside the timed region."""
import json
from pathlib import Path
import re
import subprocess

from build import checksum


def run(arguments, directory):
    subprocess.run(arguments, cwd=directory, check=True, timeout=90)


def check(jobs, drivers, original_linker, client, output):
    schedules, commands = {}, {}
    trace = output / "link.json"
    selected = output / "selected.tsv"
    product = output / "check.elf"
    syscalls = output / "execve.txt"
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
        if version != "trial":
            continue
        for mode in ("section", "inplace"):
            run(["strace", "-f", "-qq", "-s", "2048", "-e", "trace=execve", "-o", syscalls,
                 client / "neverd", "patch", work / "original.elf", "--relink=build.json", "--mode=" + mode,
                 "--original-linker-path=" + str(original_linker), "--linker-path=" + str(drivers[version]),
                 "-o", product], work)
            assert checksum(product) == expected[mode]
            paths = []
            for line in syscalls.read_text().splitlines():
                match = re.search(r'execve\("([^"]+/ld\.lld)", \[(.*?)\], ', line)
                if match is None:
                    continue
                path, argv = match.groups()
                assert re.findall(r'"(--threads=[^"]+)"', argv) == ["--threads=1"], (path, argv)
                paths.append(Path(path))
            assert paths == [original_linker, drivers[version]], (paths, case, mode)
            commands[f"{case}/{mode}"] = dict(linkers=[checksum(path) for path in paths], threads=[1, 1],
                                               image=checksum(product))
    assert len(schedules) == 36 and len(commands) == 12
    for path in (trace, selected, product, syscalls):
        path.unlink()
    proof = dict(schedules=schedules, commands=commands)
    (output / "contracts.json").write_text(json.dumps(proof, sort_keys=True, indent=2) + "\n")
    return checksum(output / "contracts.json")
