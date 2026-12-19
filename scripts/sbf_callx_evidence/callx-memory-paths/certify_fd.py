"""Certify frame-discipline route candidates with the native worker.

For each candidate (fd_collect.py output) the frozen worker replays the
listed route three times with --kind=callx-route:

- positive: with --assume-frame-discipline; the result must have scope
  conditional_on_frame_discipline_and_call_route and the candidate's target;
- control: the same slots without the premise; it must not give that target
  (it may also fail to replay, when a later call edge is proven only by a
  preserved word), so the target rests on the premise;
- repeat: the positive request again; its output must be byte-identical.

Writes <label>-positive/, <label>-control/ and <label>-repeat/ per program and
<label>-scope.json. Usage: certify_fd.py <candidates-dir> <label> <worker> <sha256>"""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import hashlib, json, subprocess, sys, tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
X = HERE.parent / 'callx-synthetic-exec'
ASSETS = Path(_SBF_ASSETS)


def fh(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


PROFILES = {r['name']: r['profile'] for r in json.loads(
    (HERE.parent / 'callx-coverage/run-9a8fee83a1a9/static-final/default-all72/report.json').read_text())['artifacts']}


def request(worker, elf, profile, slots, premise, out):
    args = [str(worker), str(elf), '--loader=' + profile['loader'], '--cluster=' + profile['cluster'], '--kind=callx-route',
            '--path-slots=' + ','.join(map(str, slots)), '--max-input-bytes=67108864',
            '--max-output-bytes=536870912', '--output=' + str(out)]
    if premise:
        args.append('--assume-frame-discipline')
    p = subprocess.run(args, capture_output=True, timeout=600)
    if p.returncode != 0:
        # The worker reports a failed stage as an event on stdout.
        return None, (p.stderr + p.stdout).decode(errors='replace')[-600:]
    return json.loads(out.read_bytes()), None


def main():
    cand_dir, label, worker, expected = HERE / sys.argv[1], sys.argv[2], Path(sys.argv[3]).resolve(), sys.argv[4]
    assert fh(worker) == expected, 'worker digest'
    programs = {l.split('\t')[0]: l.rstrip('\n').split('\t') for l in open(X / 'programs.tsv')}
    dirs = {k: HERE / ('%s-%s' % (label, k)) for k in ('positive', 'control', 'repeat')}
    for d in dirs.values():
        d.mkdir(exist_ok=True)
    total = dict(candidates=0, certified=0, failed={})
    for f in sorted(cand_dir.glob('*.json')):
        doc = json.loads(f.read_text())
        n = doc['sample']
        _, fname, pid, loader, sha = programs[n]
        elf = ASSETS / fname
        assert fh(elf) == sha
        items = {k: [] for k in dirs}
        for c in doc['candidates']:
            total['candidates'] += 1
            res = {}
            with tempfile.TemporaryDirectory() as t:
                for k, premise in (('positive', True), ('control', False), ('repeat', True)):
                    out = Path(t) / (k + '.json')
                    data, err = request(worker, elf, PROFILES[n], c['path'], premise, out)
                    res[k] = dict(output=data, error=err, sha256=fh(out) if data is not None else None)
            pos, ctl, rep = res['positive'], res['control'], res['repeat']
            ok = (pos['output'] is not None and pos['output'].get('scope') == 'conditional_on_frame_discipline_and_call_route'
                  and pos['output'].get('target_slot') == c['target']
                  and (ctl['output'] is None or ctl['output'].get('target_slot') != c['target'])
                  and rep['sha256'] == pos['sha256'])
            for k in dirs:
                items[k].append(dict(site=c['site'], target=c['target'], root=c['root'], steps=len(c['path']),
                                     result=res[k]['output'], error=res[k]['error'], output_sha256=res[k]['sha256'],
                                     certified=ok))
            if ok:
                total['certified'] += 1
            else:
                total['failed']['%s:%d' % (n, c['site'])] = dict(
                    positive=(pos['output'] or {}).get('target_slot', pos['error']),
                    control=(ctl['output'] or {}).get('target_slot', ctl['error']),
                    repeat_identical=rep['sha256'] == pos['sha256'])
            print(n, c['site'], 'certified' if ok else 'rejected', flush=True)
        for k, d in dirs.items():
            (d / (n + '.json')).write_text(json.dumps(dict(sample=n, worker=expected, elf_sha256=sha, items=items[k]),
                                                      indent=1) + '\n')
    (HERE / (label + '-scope.json')).write_text(json.dumps(dict(label=label, worker=expected,
                                                                scope='conditional_on_frame_discipline_and_call_route',
                                                                **total), indent=1) + '\n')
    print(json.dumps(total))


if __name__ == '__main__':
    main()
