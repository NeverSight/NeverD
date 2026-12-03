import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys

build, report = map(Path, sys.argv[1:])
report.mkdir(parents=True, exist_ok=True)
suffix = ".exe" if os.name == "nt" else ""
rows = []
modes = ["main", "small", "large", "parallel"]
for turn in range(10):
    for index in range(len(modes)):
        mode = modes[(index + turn) % len(modes)]
        for kind in (["before", "after"] if (modes.index(mode) + turn) % 2 == 0 else ["after", "before"]):
            binary = (build / (kind + suffix)).resolve()
            first, warm, cpu, count = subprocess.check_output([str(binary), mode], text=True, timeout=30).split()
            assert int(count) == {"main": 129, "small": 129, "large": 4097, "parallel": 516}[mode]
            rows.append(dict(turn=turn, mode=mode, kind=kind, first_us=float(first), warm_us=float(warm), cpu_us=float(cpu)))
(report / "samples.json").write_text(json.dumps(rows))
summary = {"platform": platform.platform(), "arch": platform.machine(), "modes": {}}
for mode in modes:
    metrics = {}
    for metric in ["first_us", "warm_us", "cpu_us"]:
        values = [[r[metric] for r in rows if r["mode"] == mode and r["kind"] == kind] for kind in ["before", "after"]]
        metrics[metric] = [round(statistics.median(series), 3) for series in values]
    summary["modes"][mode] = metrics
print(json.dumps(summary), flush=True)
(report / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
