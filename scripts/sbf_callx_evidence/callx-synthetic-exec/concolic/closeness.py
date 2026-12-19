"""Closest approach to a dispatch-free open site by seed origin: explorer
seeds versus mainnet-instruction seeds (stack-aware distance, steer.Distance)."""
import json, sys
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import sbfsym  # noqa: E402
import steer  # noqa: E402
rows = {}
for res in sorted((HERE / 'c3').glob('*/result.json')):
    name = res.parent.name
    s = steer.Search(name, res.parent, 0, 0, 0, 0, direct=True)
    best = {'explorer': steer.INF, 'mainnet': steer.INF}
    for f, r in steer.realized_seeds(name):
        kind = 'mainnet' if 'seeds-mainnet' in str(f) else 'explorer'
        best[kind] = min(best[kind], s.distance.trace_best(sbfsym.load_trace(r)))
    rows[name] = {k: (None if v >= steer.INF else v) for k, v in best.items()}
    print(name, rows[name], flush=True)
(HERE / 'closeness.json').write_text(json.dumps(rows, indent=1) + '\n')
closer = sum(1 for v in rows.values() if v['mainnet'] is not None and (v['explorer'] is None or v['mainnet'] < v['explorer']))
print('programs', len(rows), 'mainnet seeds closer in', closer)
