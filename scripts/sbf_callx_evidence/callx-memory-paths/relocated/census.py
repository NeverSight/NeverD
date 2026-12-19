"""Census of open sites: containing function, how it is entered and released."""
import bisect, collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]).resolve()
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
open_by = collections.defaultdict(list)
for r in rows:
    if r['disposition'] == 'no_target_or_unreachable_evidence':
        open_by[r['sample']].append(r)
tot = collections.Counter()
funcs_total = 0
per = {}
for name in sorted(open_by):
    cert = json.loads((out / (name + '.json')).read_text())
    im = entry.Image(name)
    released = set(cert['released_slots'])
    direct_targets = set(im.calls.values())
    starts = sorted({im.entry} | direct_targets | released | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    # How each released slot is materialized: LDDW of its own address, or vtable words.
    lddw_direct = collections.Counter()
    for pc in im.starts:
        if im.ins[pc][0] == 0x18:
            v = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (im.ins[pc][4] & 0xffffffff)
            s = im.slot(v)
            if s is not None:
                lddw_direct[s] += 1
    funcs = collections.defaultdict(list)
    for r in open_by[name]:
        funcs[owner(r['slot'])].append(r)
    c = collections.Counter()
    for f, rs in funcs.items():
        entered = ('direct+callx' if f in direct_targets and f in released else
                   'direct' if f in direct_targets else 'callx_only' if f in released else
                   'entry' if f == im.entry else 'other')
        how = 'lddw_fnptr' if lddw_direct.get(f) else ('vtable_or_data' if f in released else '-')
        c[(entered, how)] += len(rs)
        tot[(entered, how)] += len(rs)
    funcs_total += len(funcs)
    per[name] = {'functions': len(funcs), 'sites': len(open_by[name]), 'by_kind': {str(k): v for k, v in c.items()}}
print('open sites', sum(len(v) for v in open_by.values()), 'in functions', funcs_total)
for k, v in tot.most_common():
    print(v, k)
json.dump(per, open(out / 'census.json', 'w'), indent=1)
