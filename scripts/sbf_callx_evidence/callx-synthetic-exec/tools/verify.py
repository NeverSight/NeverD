"""Confirm explorer witnesses for open CALLX sites and write a ledger.

For every open site (final/remaining.csv) that an explorer round reached, the
first fixture that reached it is replayed with the unmodified LiteSVM build
(`harness`, no syscall overrides), and every resulting trace is checked by the
frozen NeverD worker (`--kind=callx-trace`).  A site is confirmed only when the
worker reports the same CALLX slot/target pair in a replayed trace.
"""
import argparse, csv, hashlib, json, subprocess, sys
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--root', required=True)
ap.add_argument('--assets', required=True)
ap.add_argument('--final', required=True)            # ledger directory of the base round
ap.add_argument('--rounds', nargs='+', required=True)
ap.add_argument('--out', required=True)
ap.add_argument('--only', nargs='*')
a = ap.parse_args()
root = Path(a.root)
replayer = root / 'harness/target/release/sbf-explore'
worker = root / 'worker'
out = Path(a.out)
out.mkdir(parents=True, exist_ok=True)

def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()

worker_sha = sha(worker)
programs = {r[0]: r for r in (l.rstrip('\n').split('\t') for l in open(root / 'programs.tsv'))}
remaining = {}
for r in csv.DictReader(open(Path(a.final) / 'remaining.csv')):
    remaining.setdefault(r['sample'], set()).add(int(r['slot']))

ledger = []
failures = []
for name in sorted(programs):
    if a.only and name not in a.only:
        continue
    _, fname, pid, loader, elf_sha = programs[name]
    so = Path(a.assets) / fname
    assert sha(so) == elf_sha, name
    # Fixtures in round order; each lists the pairs it first reached.
    want = {}
    for rnd in a.rounds:
        fdir = root / 'out' / name / rnd / 'fixtures'
        if not fdir.is_dir():
            continue
        for f in sorted(fdir.glob('*.json')):
            fx = json.loads(f.read_text())
            for slot, target, _step in fx['new_pairs']:
                if slot in remaining.get(name, ()) and slot not in want:
                    want[slot] = (target, f)
    if not want:
        continue
    by_fixture = {}
    for slot, (target, f) in want.items():
        by_fixture.setdefault(f, []).append((slot, target))
    for f, sites in sorted(by_fixture.items()):
        rdir = out / 'replay' / name / f.stem
        rdir.mkdir(parents=True, exist_ok=True)
        p = subprocess.run([str(replayer), '--so', str(so), '--program-id', pid, '--loader', loader,
                            '--out', str(rdir), '--replay', str(f)],
                           capture_output=True, text=True, cwd=rdir)
        if p.returncode != 0:
            failures.append({'program': name, 'fixture': str(f), 'stage': 'replay', 'stderr': p.stderr[-2000:]})
            continue
        observed = {}
        for regs in sorted((rdir / 'traces').glob('*.regs')):
            check = rdir / (regs.stem + '.check.json')
            q = subprocess.run([str(worker), str(so), '--kind=callx-trace', '--loader=loader-v3',
                                '--cluster=mainnet-beta', '--max-input-bytes=4294967296',
                                '--max-output-bytes=536870912', '--trace-registers=' + str(regs),
                                '--trace-program-id=' + pid, '--output=' + str(check)],
                               capture_output=True, text=True, cwd=rdir)
            if q.returncode != 0 or not check.exists():
                failures.append({'program': name, 'fixture': str(f), 'trace': regs.name, 'stage': 'worker',
                                 'stdout': q.stdout[-2000:], 'stderr': q.stderr[-2000:]})
                continue
            c = json.loads(check.read_text())
            for e in c['observed_edges']:
                observed.setdefault((e['callx_slot'], e['target_slot']),
                                    (regs.stem, e['first_step'], c['steps'], c['registers_sha256']))
        for slot, target in sites:
            hit = observed.get((slot, target))
            if hit is None:
                failures.append({'program': name, 'fixture': str(f), 'slot': slot, 'target': target,
                                 'stage': 'not_reproduced'})
                continue
            trace, step, steps, regs_sha = hit
            ledger.append({'program': name, 'sha256': elf_sha, 'slot': slot, 'target': target,
                           'fixture': str(f.relative_to(root)), 'fixture_sha256': sha(f),
                           'trace': trace, 'registers_sha256': regs_sha, 'first_step': step,
                           'trace_steps': steps, 'worker_sha256': worker_sha})
    print(name, len(want), sum(1 for r in ledger if r['program'] == name), flush=True)

(out / 'ledger.jsonl').write_text(''.join(json.dumps(r, sort_keys=True) + '\n' for r in ledger))
(out / 'failures.json').write_text(json.dumps(failures, indent=1))
print('confirmed', len(ledger), 'failures', len(failures))
