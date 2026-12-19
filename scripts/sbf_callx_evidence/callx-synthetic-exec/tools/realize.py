"""Re-derive synthetic witnesses from realizable inputs.

For every confirmed synthetic witness, the fixture is made realizable by the
unmodified replayer (`sbf-explore --realize`: real ed25519 keypairs for every
signer, lamports capped at 10^15 per account, no fabricated executable
accounts) and replayed; each resulting trace is checked by the frozen worker.
A witness stays only when the same CALLX slot/target pair is reproduced.
"""
import argparse, hashlib, json, subprocess
from pathlib import Path

ap = argparse.ArgumentParser()
ap.add_argument('--root', required=True)
ap.add_argument('--assets', required=True)
ap.add_argument('--ledgers', nargs='+', required=True)
ap.add_argument('--out', required=True)
a = ap.parse_args()
root = Path(a.root)
out = Path(a.out)
out.mkdir(parents=True, exist_ok=True)
replayer = root / 'harness/target/release/sbf-explore'
worker = root / 'worker'
sha = lambda p: hashlib.sha256(Path(p).read_bytes()).hexdigest()
programs = {r[0]: r for r in (l.rstrip('\n').split('\t') for l in open(root / 'programs.tsv'))}
rows = [json.loads(l) for p in a.ledgers for l in open(p)]
kept, dropped = [], []
for w in rows:
    name = w['program']
    _, fname, pid, loader, elf_sha = programs[name]
    so = Path(a.assets) / fname
    fixture = root / w['fixture']
    rdir = out / 'replay' / name / f"{w['slot']}-{fixture.stem}"
    rdir.mkdir(parents=True, exist_ok=True)
    p = subprocess.run([str(replayer), '--so', str(so), '--program-id', pid, '--loader', loader,
                        '--out', str(rdir), '--realize', str(fixture)], capture_output=True, text=True, cwd=rdir)
    hit = None
    if p.returncode == 0:
        for regs in sorted((rdir / 'traces').glob('*.regs')):
            check = rdir / (regs.stem + '.check.json')
            q = subprocess.run([str(worker), str(so), '--kind=callx-trace', '--loader=loader-v3',
                                '--cluster=mainnet-beta', '--max-input-bytes=4294967296',
                                '--max-output-bytes=536870912', '--trace-registers=' + str(regs),
                                '--trace-program-id=' + pid, '--output=' + str(check)],
                               capture_output=True, text=True, cwd=rdir)
            if q.returncode or not check.exists():
                continue
            c = json.loads(check.read_text())
            for e in c['observed_edges']:
                if e['callx_slot'] == w['slot'] and e['target_slot'] == w['target']:
                    hit = (regs.stem, e['first_step'], c['steps'], c['registers_sha256'])
    if hit is None:
        dropped.append(dict(program=name, slot=w['slot'], target=w['target'], fixture=w['fixture'],
                            replay_exit=p.returncode, stderr=p.stderr[-500:]))
        continue
    fixtures = sorted((rdir / 'fixtures').glob('*.json'))
    realized = fixtures[-1]
    trace, step, steps, regs_sha = hit
    kept.append(dict(w, fixture=str(realized.relative_to(root)), fixture_sha256=sha(realized),
                     trace=trace, registers_sha256=regs_sha, first_step=step, trace_steps=steps,
                     realizable=dict(signers='ed25519 keypairs', lamports_cap=10**15, executable='runtime-provided only'),
                     derived_from=w['fixture']))
(out / 'ledger.jsonl').write_text(''.join(json.dumps(r, sort_keys=True) + '\n' for r in kept))
(out / 'dropped.json').write_text(json.dumps(dropped, indent=1))
print('kept', len(kept), 'dropped', len(dropped))
for d in dropped:
    print('dropped', d['program'], d['slot'], d['target'])
