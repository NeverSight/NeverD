"""Replay mainnet-instruction fixtures with the unmodified replayer and record
which open CALLX sites they execute. Traces are kept only for runs that
reach an open site (verify.py re-runs those); the rest are summarized."""
import json, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import numpy as np
HERE = Path(__file__).resolve().parent
X = HERE.parent
sys.path.insert(0, str(X / 'concolic'))
import steer  # noqa: E402


def one(name, fixtures, runs):
    _, fname, pid, loader, sha = steer.PROGRAMS[name]
    sites = steer.open_sites(name)
    out = dict(program=name, fixtures=0, replay_failed=0, steps=0, pcs=set(), hits={}, ended=[])
    for f in fixtures:
        rdir = (runs / name / f.stem).resolve()
        rdir.mkdir(parents=True, exist_ok=True)
        p = subprocess.run([str(steer.REPLAYER), '--so', str(steer.ASSETS / fname), '--program-id', pid, '--loader', loader,
                            '--out', str(rdir), '--replay', str(f.resolve())], capture_output=True, text=True, cwd=rdir,
                           timeout=300)
        out['fixtures'] += 1
        if p.returncode:
            out['replay_failed'] += 1
            shutil.rmtree(rdir, ignore_errors=True)
            continue
        doc = json.loads(p.stdout.strip().splitlines()[-1])
        for t in doc['traces']:
            r = rdir / 'traces' / (t + '.regs')
            if (rdir / 'traces' / (t + '.program_id')).read_text().strip() != pid:
                continue
            pcs = np.fromfile(r, dtype='<u8').reshape(-1, 12)[:, 11]
            out['steps'] += len(pcs)
            out['pcs'].update(np.unique(pcs).tolist())
        hit = False
        for s, t, st in doc['pairs']:
            if s in sites:
                hit = True
                out['hits'].setdefault(str(s), dict(target=t, step=st, fixture=str(f)))
        if not hit:
            shutil.rmtree(rdir, ignore_errors=True)
    out['pcs'] = len(out['pcs'])
    return out


if __name__ == '__main__':
    src, runs = Path(sys.argv[1]), Path(sys.argv[2])
    names = sys.argv[3:] or sorted(p.name for p in src.iterdir() if p.is_dir())
    results = {}
    with ThreadPoolExecutor(6) as pool:
        futs = {n: pool.submit(one, n, sorted((src / n).glob('*.json')), runs) for n in names}
        for n, fu in futs.items():
            r = fu.result()
            results[n] = r
            print(n, r['fixtures'], 'failed', r['replay_failed'], 'steps', r['steps'], 'pcs', r['pcs'],
                  'open-site hits', sorted(map(int, r['hits'])), flush=True)
    (runs / 'replay.json').write_text(json.dumps(results, indent=1) + '\n')
    print('programs', len(results), 'open sites hit', sum(len(r['hits']) for r in results.values()))
