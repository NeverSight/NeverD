"""Check the symbolic layer against recorded traces: under the original input
every symbolic register value must equal the traced value and every recorded
branch condition and pin must hold."""
import glob, json, sys, time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import sbfsym
X = Path(__file__).resolve().parents[1]
dirs = sorted(glob.glob(str(X / 'verify-realized*' / 'replay' / '*' / '*')))
limit = int(sys.argv[1]) if len(sys.argv) > 1 and sys.argv[1].isdigit() else len(dirs)
tot = dict(traces=0, values=0, bad=0, branches=0, bad_branches=0, pins=0, bad_pins=0, heals=0)
for d in dirs[:limit]:
    d = Path(d)
    fx = sorted((d / 'fixtures').glob('*.json'))
    rs = sorted((d / 'traces').glob('*.regs'))
    if not fx or not rs:
        continue
    fixture = json.loads(fx[-1].read_text())
    name = d.parent.name
    for r in rs:
        if (r.with_suffix('.program_id')).read_text().strip() != fixture['program_id']:
            continue
        R = sbfsym.load_trace(r)
        t0 = time.time()
        c = sbfsym.Concolic(name, fixture, R, fixture['program_id'], extra='--extra' in sys.argv, lengths='--lengths' in sys.argv)
        c.validate = []
        c.run()
        res = c.check_against_trace()
        tot['traces'] += 1
        tot['values'] += res['values']; tot['bad'] += res['n_bad_values']
        tot['branches'] += res['branches']; tot['bad_branches'] += len(res['bad_branches'])
        tot['pins'] += res['pins']; tot['bad_pins'] += len(res['bad_pins'])
        tot['heals'] += c.heals
        if res['n_bad_values'] or res['bad_branches'] or res['bad_pins'] or c.heals:
            print(name, d.name, r.stem, 'heals', c.heals, res, c.heal_log[:3], flush=True)
print(json.dumps(tot))
