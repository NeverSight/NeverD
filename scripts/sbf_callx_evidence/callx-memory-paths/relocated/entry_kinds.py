"""How each bound-only site's owner function can be entered.

For every materialization of the owner's code address (or a vtable holding it)
classify where the materialized value goes within its basic block: stored to
the stack (format_args! Argument, &dyn on the stack), stored through another
pointer (heap object, out-pointer), passed in an argument register to a call,
or other. Also records whether a direct call reaches the owner."""
import bisect, collections, json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
os.chdir(M); sys.path.insert(0, str(M))
import entry, guided4  # noqa: E402
census = json.load(open('relocated/out7/census-open-now.json'))['sites']
tot = collections.Counter(); per_site = {}
for name, ss in sorted(census.items()):
    im = entry.Image(name)
    rel = guided4.releases(im)
    by = collections.defaultdict(set)
    for pc, ts in rel.items():
        for t in ts: by[t].add(pc)
    callers = collections.defaultdict(set)
    for c, f in im.calls.items(): callers[f].add(c)
    def fate(pc):
        reg = im.ins[pc][1]; p = pc + 2; kinds = set()
        for _ in range(40):
            if p not in im.starts: break
            op, d, s, off, imm = im.ins[p]; kind = im.op[op][1]; form = im.op[op][2]
            if kind == 'Store' and form != 'StoreImm' and s == reg:
                kinds.add('stack' if d == 10 else 'pointer')
            if op == 0x85:
                if reg in (1, 2, 3, 4, 5): kinds.add('call_arg')
                break
            if kind in ('Exit',): kinds.add('returned' if reg == 0 else 'exit'); break
            if im.op[op][1] == 'CallX': kinds.add('callx_arg' if reg in (1,2,3,4,5) else 'callx'); break
            if kind not in ('Store',) and d == reg and op != 0x18 and kind not in ('Branch', 'Jump') and form not in ('BranchImm', 'BranchReg'):
                if kind in ('Mov',) or (form == 'DstSrc' and op in (0xbf,)):
                    pass
                break
            if form in ('BranchImm', 'BranchReg') or kind in ('Jump',): break
            p += 2 if op == 0x18 else 1
        return kinds or {'other'}
    for s, v in ss.items():
        f = v['owner']; ks = set()
        for m in by.get(f, ()):
            ks |= fate(m)
        if callers.get(f): ks.add('direct_call')
        key = '+'.join(sorted(ks)) if ks else 'none'
        tot[key] += 1; per_site.setdefault(name, {})[s] = sorted(ks)
for k, c in tot.most_common(): print(c, k)
json.dump(per_site, open('relocated/out7/entry-kinds.json', 'w'))
