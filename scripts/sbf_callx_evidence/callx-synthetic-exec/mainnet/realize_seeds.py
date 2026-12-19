"""Realize mainnet-instruction fixtures into concolic seeds.

Each fixture is replayed by the unmodified replayer with --realize: every
signer becomes a real ed25519 keypair derived from a seed (substituted in
keys, owners and data), lamports are capped at 10^15 and no account is
executable unless the runtime provides it. The realized fixture and its
trace go to concolic/seeds-mainnet/<program>/<fixture>/, where steer.py
picks them up as seeds."""
import json, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE = Path(__file__).resolve().parent
X = HERE.parent
sys.path.insert(0, str(X / 'concolic'))
import steer  # noqa: E402

src = Path(sys.argv[1])
dest = X / 'concolic' / 'seeds-mainnet'
names = sys.argv[2:] or sorted(p.name for p in src.iterdir() if p.is_dir())


def one(name):
    _, fname, pid, loader, sha = steer.PROGRAMS[name]
    kept = 0
    for f in sorted((src / name).glob('*.json')):
        rdir = (dest / name / f.stem).resolve()
        if rdir.exists():
            kept += 1
            continue
        rdir.mkdir(parents=True)
        p = subprocess.run([str(steer.REPLAYER), '--so', str(steer.ASSETS / fname), '--program-id', pid, '--loader', loader,
                            '--out', str(rdir), '--realize', str(f.resolve())], capture_output=True, text=True, cwd=rdir,
                           timeout=300)
        traces = [r for r in (rdir / 'traces').glob('*.regs') if r.with_suffix('.program_id').read_text().strip() == pid] \
            if (rdir / 'traces').is_dir() else []
        if p.returncode or not traces or not list((rdir / 'fixtures').glob('*.json')):
            shutil.rmtree(rdir, ignore_errors=True)
            continue
        (rdir / 'source.json').write_text(json.dumps(json.loads(f.read_text()).get('source', {}), indent=1))
        kept += 1
    return name, kept


with ThreadPoolExecutor(6) as pool:
    for name, kept in pool.map(one, names):
        print(name, kept, flush=True)
