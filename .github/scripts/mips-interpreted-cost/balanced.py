"""Replicate the whole-command cost on a second dedicated host with sham comparisons."""
import os
import random
import shutil
import statistics
import subprocess
import platform

from measure import PACKAGES, PRODUCTS, RESULT, ROOT, command_time, digest, install, prepare, save


def compare(clients, lld, work, phases=32, warmups=4):
    actions = prepare(work, lld)
    installations = {}
    for mirror in range(2):
        for label in ("base", "candidate"):
            installations["change", mirror, label] = clients[label, mirror]
            position = "left" if (label == "base") == (mirror == 0) else "right"
            prefix = work / "control" / str(mirror) / position
            prefix.mkdir(parents=True)
            cli = prefix / "neverd"
            lib = prefix / "libneverd.dylib"
            base = clients["base", mirror][0]
            shutil.copyfile(base, cli)
            cli.chmod(0o755)
            os.link(base.with_name(lib.name), lib)
            assert digest(cli) == digest(base)
            env = dict(os.environ, DYLD_LIBRARY_PATH=str(prefix))
            run = subprocess.run([cli, "--version"], env=dict(env, DYLD_PRINT_LIBRARIES="1"),
                                 capture_output=True, check=True)
            assert str(lib).encode() in run.stderr
            installations["control", mirror, label] = cli, env
    rows = []
    randomize = random.Random(34815)
    for phase in range(-warmups, phases):
        for group, name, mode in randomize.sample(list(actions), len(actions)):
            directory, argv, target, checksum = actions[group, name, mode]
            assignments = [(trial, mirror) for trial in ("change", "control") for mirror in range(2)]
            for trial, mirror in randomize.sample(assignments, len(assignments)):
                order = ("base", "candidate") if (phase + mirror) % 2 == 0 else ("candidate", "base")
                times = {}
                for label in order:
                    cli, env = installations[trial, mirror, label]
                    times[label] = command_time([cli, *argv], directory, env)
                    assert digest(target) == checksum
                if phase >= 0:
                    rows.append(dict(group=group, case=name, mode=mode, phase=phase,
                                     comparison=trial, mirror=mirror, order=order, times=times))
        if (phase + 1) % 4 == 0:
            print("Completed phase", phase + 1, flush=True)
    results = {}
    for group in PACKAGES:
        for mode in ("section", "inplace"):
            for metric in ("cpu", "wall"):
                series = {"change": [], "control": [], "change-minus-control": []}
                for phase in range(phases):
                    for trial in ("change", "control"):
                        pairs = [r["times"] for r in rows if r["group"] == group and r["mode"] == mode
                                 and r["phase"] == phase and r["comparison"] == trial]
                        assert len(pairs) == 8
                        series[trial].append(statistics.mean(
                            (v["candidate"][metric] - v["base"][metric]) / 1e6 for v in pairs))
                    series["change-minus-control"].append(series["change"][-1] - series["control"][-1])
                for trial, values in series.items():
                    boot = random.Random(33137)
                    distribution = sorted(statistics.median(boot.choices(values, k=phases)) for _ in range(10000))
                    results["/".join((group, mode, metric, trial))] = dict(
                        delta_ms=statistics.median(values), ci95_ms=[distribution[249], distribution[-250]])
    save(RESULT / "samples.json", rows)
    save(RESULT / "verified.json", dict(commands=len(rows)*2, warmups=warmups*len(actions)*8,
                                        host=platform.platform(), results=results, samples=digest(RESULT/"samples.json"),
                                        install=digest(RESULT/"installation.json"), reference=digest(RESULT/"jobs.json")))
    print(results, flush=True)


if __name__ == "__main__":
    work = ROOT / "cost-work"
    work.mkdir()
    PRODUCTS.mkdir(parents=True)
    compare(*install(work), work)
