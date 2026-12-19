"""Run callx-points-to on programs and evaluate the bounds (estimate only)."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import collections, json, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
Q = Path(_SBF_NEVERD)
sys.path.insert(0, str(Q / 'scripts'))
from sbf_corpus_common import DEFAULT_MANIFEST, LIMITS, load_manifest  # noqa: E402
M = Path(__file__).resolve().parents[1]
CACHE = Path(_SBF_ASSETS)
WORKER = Q / 'build-callx/bin/neverd-sbf-corpus'
out = Path(sys.argv[1]).resolve()
timeout = int(sys.argv[2])
names = sys.argv[3:]
out.mkdir(parents=True, exist_ok=True)
manifest = load_manifest(DEFAULT_MANIFEST)
rows = {r['name']: r for r in manifest['artifacts']}
ledger = collections.defaultdict(dict)
for l in open(M / 'final/confirmed.jsonl'):
    r = json.loads(l)
    ledger[r['sample']][r['slot']] = r
names = names or sorted(rows)


def run(name):
    row = rows[name]
    dest = out / (name + '.json')
    cmd = [str(WORKER), str(CACHE / row['file']), '--kind=callx-points-to', '--loader=' + row['loader'],
           '--cluster=' + manifest['profile']['cluster'], '--max-input-bytes=' + str(LIMITS.max_file_bytes),
           '--max-output-bytes=' + str(LIMITS.max_output_bytes), '--output=' + str(dest)]
    t0 = time.monotonic()
    try:
        done = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        code = done.returncode
    except subprocess.TimeoutExpired:
        code = 'timeout'
    seconds = round(time.monotonic() - t0, 1)
    if code != 0 or not dest.exists():
        return name, {'exit': code, 'seconds': seconds}
    b = json.loads(dest.read_text())
    targets = {int(k): set(v) for k, v in b['targets'].items()}
    lost = set(b['lost'])
    sizes = collections.Counter()
    missed = 0
    for slot, r in ledger[name].items():
        for t in (r.get('observed_targets') or []) + (r.get('synthetic_targets') or []) + (r.get('route_targets') or []):
            if slot in lost or t not in targets.get(slot, ()):
                missed += 1
        if r['disposition'] != 'no_target_or_unreachable_evidence':
            continue
        if slot in lost:
            sizes['lost'] += 1
        elif slot not in targets:
            sizes['unreached'] += 1
        else:
            n = len(targets[slot])
            sizes['1' if n == 1 else '2-4' if n <= 4 else '5-16' if n <= 16 else '17-64' if n <= 64 else '>64'] += 1
    return name, {'exit': 0, 'seconds': seconds, 'complete': b['complete'], 'untracked': [b['untracked_loads'], b['untracked_stores']],
                  'lost': len(lost), 'reached_callx': len(targets), 'functions': b['functions'], 'runs': b['function_runs'],
                  'transfers': b['transfers'], 'open': dict(sizes), 'evidence_targets_missed': missed}


with ThreadPoolExecutor(int(__import__('os').environ.get('JOBS', '2'))) as pool:
    results = dict(pool.map(run, names))
(out / 'eval.json').write_text(json.dumps(results, indent=1) + '\n')
for n, v in results.items():
    print(n, v, flush=True)
tot = collections.Counter()
for v in results.values():
    for k, c in v.get('open', {}).items():
        tot[k] += c
print('open-site bounds', dict(tot), 'missed', sum(v.get('evidence_targets_missed', 0) for v in results.values()))
