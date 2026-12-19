"""Collect concolic-round traces that pass near an open site for projection.

Every trace a concolic round replayed (unmodified replayer, realized or
data-patched realized fixtures) is linked under traces/<program>/traces/ when
it executes a slot within NEAR static steps of an open site."""
import json, os, sys
from pathlib import Path
X = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(X / 'concolic'))
import sbfsym  # noqa: E402
import steer  # noqa: E402
NEAR = 490
rounds = [Path(p) for p in sys.argv[1:]]
for name in sorted(steer.PROGRAMS):
    runs = [r for rd in rounds for r in sorted((rd / name / 'runs').glob('*/traces/*.regs'))]
    if not runs:
        continue
    sites = steer.open_sites(name)
    dist = steer.static_distance(sbfsym.entry.Image(name), sites)
    pid = steer.PROGRAMS[name][2]
    dest = X / 'projection-c1' / 'traces' / name / 'traces'
    kept = 0
    for r in runs:
        if r.with_suffix('.program_id').read_text().strip() != pid:
            continue
        pcs = set(sbfsym.load_trace(r)[:, 11].tolist())
        if min((dist[p] for p in pcs if p in dist), default=10 ** 9) > NEAR:
            continue
        dest.mkdir(parents=True, exist_ok=True)
        for suffix in ('.regs', '.exec.sha256', '.program_id', '.insns'):
            src = r.with_suffix(suffix)
            if src.exists() and not (dest / src.name).exists():
                os.link(src, dest / src.name)
        kept += 1
    print(name, len(runs), kept, flush=True)
