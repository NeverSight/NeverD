"""Realize explorer corpus inputs and keep the runs closest to open sites as
concolic seeds.

Each corpus input of the latest explorer round is replayed by the unmodified
replayer with --realize (real ed25519 signers, lamports capped at 10^15, no
fabricated executables), which writes the realized fixture and its traces.
A run is scored by the smallest static distance (steer.static_distance) of
any slot it executed; the best runs per program are kept, with at most a few
per closest slot so the seeds differ. Everything else is deleted."""
import collections, json, shutil, subprocess, sys, tempfile
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402
X = steer.X
KEEP, PER_SLOT = 40, 3


def seed(name):
    out = HERE / 'seeds' / name
    if (out / 'done.json').exists():
        return name, json.loads((out / 'done.json').read_text())
    rounds = sorted((X / 'out' / name).glob('r*'), key=lambda p: int(p.name[1:]))
    corpus = [p / 'corpus.jsonl' for p in rounds if (p / 'corpus.jsonl').exists()]
    if not corpus:
        return name, dict(inputs=0)
    sites = steer.open_sites(name)
    if not sites:
        return name, dict(inputs=0, open_sites=0)
    im = sbfsym.entry.Image(name)
    dist = steer.static_distance(im, sites)
    _, fname, pid, loader, sha = steer.PROGRAMS[name]
    scored = []
    work = Path(tempfile.mkdtemp(prefix='seed-' + name + '-', dir=str(HERE)))
    lines = corpus[-1].read_text().splitlines()
    for k, line in enumerate(lines):
        rdir = work / str(k)
        rdir.mkdir()
        f = rdir / 'input.json'
        f.write_text(line)
        p = subprocess.run([str(steer.REPLAYER), '--so', str(steer.ASSETS / fname), '--program-id', pid,
                            '--loader', loader, '--out', str(rdir), '--realize', str(f)],
                           capture_output=True, text=True, cwd=rdir, timeout=120)
        best, at = None, None
        if p.returncode == 0:
            for r in sorted((rdir / 'traces').glob('*.regs')):
                if r.with_suffix('.program_id').read_text().strip() != pid:
                    continue
                pcs = set(sbfsym.load_trace(r)[:, 11].tolist())
                for pc in pcs:
                    d = dist.get(int(pc))
                    if d is not None and (best is None or d < best):
                        best, at = d, int(pc)
        if best is None:
            shutil.rmtree(rdir)
            continue
        scored.append((best, at, k))
    scored.sort()
    kept, per = [], collections.Counter()
    for best, at, k in scored:
        if len(kept) >= KEEP or per[at] >= PER_SLOT:
            shutil.rmtree(work / str(k))
            continue
        per[at] += 1
        dest = out / str(k)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(work / str(k)), str(dest))
        kept.append(dict(index=k, best=best, closest=at))
    shutil.rmtree(work, ignore_errors=True)
    doc = dict(inputs=len(lines), corpus=str(corpus[-1].relative_to(X)), scored=len(scored), kept=kept, open_sites=len(sites))
    out.mkdir(parents=True, exist_ok=True)
    (out / 'done.json').write_text(json.dumps(doc, indent=1) + '\n')
    return name, doc


if __name__ == '__main__':
    names = sys.argv[1:] or sorted(steer.PROGRAMS)
    with ProcessPoolExecutor(8) as pool:
        for name, doc in pool.map(seed, names):
            print(name, doc.get('inputs'), doc.get('scored'), len(doc.get('kept', [])),
                  min((k['best'] for k in doc.get('kept', [])), default=None), flush=True)
