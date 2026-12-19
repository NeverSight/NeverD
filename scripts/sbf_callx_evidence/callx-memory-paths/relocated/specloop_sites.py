"""Which open sites are the explicit-spec argument CALLX of core::fmt::write (the loop over
Arguments.fmt specs), per program, and which format-spec tables reach write (specdead-g / specdead
table_sites). Usage: specloop_sites.py"""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import collections, json, os, sys
from pathlib import Path
M = Path((_SBF_EVIDENCE + '/callx-memory-paths'))
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry
rows = [json.loads(l) for l in open('final/confirmed.jsonl')]
bound = collections.defaultdict(set)
for r in rows:
    if r['disposition'] == 'relocated_closure_target_bound':
        bound[r['sample']].add(r['slot'])
out = {}
for name in sorted(bound):
    sd = None
    for d in ('specdead-g', 'specdead'):
        fp = M / 'relocated/out7' / d / (name + '.json')
        if fp.exists():
            j = json.loads(fp.read_text())
            if isinstance(j, list) and j:
                sd = j[0]; break
    if not sd or 'write' not in sd:
        continue
    W = sd['write']
    im = entry.Image(name)
    # sites inside write's body (until the next function start)
    starts = sorted(set(im.calls.values()) | set(im.functions.values()))
    import bisect
    i = bisect.bisect_right(starts, W)
    end = starts[i] if i < len(starts) else W + 400
    inw = sorted(s for s in bound[name] if W <= s < end)
    tabs = sd.get('table_sites', [])
    out[name] = dict(write=W, open_in_write=inw, table_sites=len(tabs))
    if inw:
        print(name, 'write', W, 'open sites in write', inw, 'spec table sites', len(tabs), [t[0] for t in tabs][:6])
json.dump(out, open('/tmp/wt/specloop.json', 'w'), indent=1)
