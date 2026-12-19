"""Certify concolic-round projection hits natively, as the projected-origin class.

A projection hit forks a realizable concolic trace at a branch near an open
site: it projects observed registers and scratch words at that row and follows
the other successor to the site. It is accepted only when the merged worker's
callx-route with the full projection gives the checker's target, the observed
words are exactly the projected ones, and every omission (no origin at all,
each register, each word) no longer gives it. Frozen hits need no trace; they
are written as a route group for the ordinary route certification instead.
"""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import hashlib, json, os, struct, subprocess, sys, tempfile
from pathlib import Path
E = Path(sys.argv[1]).resolve()          # callx-memory-paths
X = Path(sys.argv[2]).resolve()          # callx-synthetic-exec
names = sys.argv[3:]
os.chdir(E)
sys.path.insert(0, str(E))
import entry                             # noqa: E402
import search                            # noqa: E402  (independent checker and observe)
WORKER = E / 'final-worker'
assert hashlib.sha256(WORKER.read_bytes()).hexdigest() == 'cdc297fe28aacf32721922b7e15e7ceafa24b0ea91df08a0b2b89f158db28161'
sys.path.insert(0, (_SBF_NEVERD + '/scripts'))
from sbf_corpus_common import DEFAULT_MANIFEST, LIMITS, load_manifest  # noqa: E402
manifest = {r['name']: r for r in load_manifest(DEFAULT_MANIFEST)['artifacts']}
programs = {l.split('\t')[0]: l.rstrip('\n').split('\t') for l in open(X / 'programs.tsv')}
A = Path(_SBF_ASSETS)
fh = lambda p: hashlib.sha256(Path(p).read_bytes()).hexdigest()


def invoke(n, c, regs, cells, label, folder):
    row = manifest[n]
    args = [str(WORKER), str(A / row['file']), '--loader=' + row['loader'], '--cluster=mainnet-beta',
            '--kind=callx-route', '--path-slots=' + ','.join(map(str, c['path'])),
            '--max-input-bytes=' + str(LIMITS.max_file_bytes), '--max-output-bytes=' + str(LIMITS.max_output_bytes)]
    if regs:
        args += ['--trace-registers=' + c['trace'], '--trace-program-id=' + programs[n][2],
                 '--origin-step=' + str(c['step']), '--origin-register=' + ','.join(map(str, regs))]
        if cells:
            args.append('--origin-words=' + ','.join(str(a) for a, v in cells))
    with tempfile.TemporaryDirectory(dir=folder) as d:
        dest = Path(d) / 'output.json'
        p = subprocess.run([*args, '--output=' + str(dest)], capture_output=True, timeout=120)
        out = dict(label=label, exit=p.returncode, command=args[1:])
        if p.returncode:
            out['error'] = p.stderr.decode()[-300:]
            return out
        j = json.loads(dest.read_text())
        assert j['path_slots'] == c['path'] and j['callx_slot'] == c['site'] and 'assumed_callback' not in j
        if regs:
            assert j['scope'] == 'conditional_on_projected_trace_origin_and_call_route'
            assert j['origin']['step'] == c['step'] and j['origin']['registers_sha256'] == c['trace_sha256']
            out['observed'] = j['origin'].get('observed_word_addresses', [])
        out.update(sha256=fh(dest), target=j.get('target_slot'))
        return out


folder = X / 'projection-c1' / 'work'
folder.mkdir(exist_ok=True)
accepted, routes, stats = [], {}, {}
for n in names or sorted(p.stem for p in (X / 'projection-c1' / 'search').glob('*.json')):
    obj = json.loads((X / 'projection-c1' / 'search' / (n + '.json')).read_text())
    im = entry.Image(n)
    routes[n] = []
    for c in obj['hits']:
        if c['mode'] == 'frozen':
            routes[n].append(dict(root=c['path'][0], path=c['path'], site=c['site'], target=c['target']))
            continue
        data = Path(c['trace']).read_bytes()
        assert hashlib.sha256(data).hexdigest() == c['trace_sha256']
        assert Path(c['trace']).with_suffix('.exec.sha256').read_text() == programs[n][4] == manifest[n]['sha256']
        step, pc = c['step'], c['path'][0]
        assert struct.unpack_from('<Q', data, 96 * step + 88)[0] == pc
        actual = struct.unpack_from('<Q', data, 96 * (step + 1) + 88)[0]
        assert c['path'][1] == c['alternate'] != actual and set([actual, c['alternate']]) == set(im.after[pc])
        pf = search.check(im, c, data)
        assert pf and im.slot(pf['expression_result']) == c['target'] and not search.check(im, c)
        cells, regs = [tuple(x) for x in c['prior_cells']], c['registers']
        assert all(o and o['value'] == v for o, (a, v) in zip([search.observe(im, data, step, a) for a, v in cells], cells))
        full = invoke(n, c, regs, cells, 'full', folder)
        reps = [full]
        ok = full.get('target') == c['target'] and set(full.get('observed', [])) == {a for a, v in cells}
        if ok:
            reps.append(invoke(n, c, [], [], 'no_origin', folder))
            for r in regs:
                if len(regs) > 1:
                    reps.append(invoke(n, c, [x for x in regs if x != r], cells, 'no_r%d' % r, folder))
            for a, v in cells:
                reps.append(invoke(n, c, regs, [x for x in cells if x[0] != a], 'no_word%d' % a, folder))
            ok = all(x.get('target') != c['target'] for x in reps[1:])
        accepted.append(dict(sample=n, slot=c['site'], target=c['target'], accepted=ok, trace=c['trace'],
                             trace_sha256=c['trace_sha256'], step=step, results=reps))
    stats[n] = dict(projection=sum(1 for c in obj['hits'] if c['mode'] == 'projection'),
                    frozen=len(routes[n]), accepted=sum(1 for x in accepted if x['sample'] == n and x['accepted']))
    print(n, stats[n], flush=True)
(X / 'projection-c1' / 'certified.json').write_text(json.dumps(dict(worker=fh(WORKER), stats=stats, checks=accepted), indent=1) + '\n')
(X / 'projection-c1' / 'frozen-routes.json').write_text(json.dumps(routes, indent=1) + '\n')
print('accepted projections', sum(1 for x in accepted if x['accepted']), 'frozen routes', sum(map(len, routes.values())))
