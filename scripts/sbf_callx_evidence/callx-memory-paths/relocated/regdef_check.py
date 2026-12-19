"""Dynamic check of register definedness (premise R of fxa.py) on traces.

Compiled SBF code never reads a register that holds no value of the current
function: r1-r5 after a call returns (the callee clobbered them), r0 after a
call to a function that returned nothing meaningful is only read when the
callee set it, and at function entry r0 and r6-r9 (the caller's values) are
not read before being written. This replays every register trace with a
definedness mask and counts reads of undefined registers.
Usage: regdef_check.py <out-dir> [programs...]   (writes <out>/regdef-check.json)"""
import collections, json, os, struct, sys
from pathlib import Path

E = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(E))
cwd = os.getcwd()
os.chdir(E)
import entry  # noqa: E402
os.chdir(cwd)
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ipcp_ms import traces_for  # noqa: E402


def reads_of(im, pc):
    op, d, s, off, imm = im.ins[pc]
    mn, kind, form, w, eff = im.op[op]
    if op == 0x18:
        return []
    if kind == 'Load':
        return [s]
    if kind == 'Store':
        return [d] if form == 'StoreImm' else [d, s]
    if form in ('BranchImm',):
        return [d]
    if form in ('BranchReg',):
        return [d, s]
    if kind == 'Jump':
        return []
    if kind == 'CallX':
        return [imm & 0xf]
    if kind in ('Call', 'Exit'):
        return []
    if kind == 'Mov':
        return [s] if form == 'DstSrc' else []
    if kind in ('EndianLE', 'EndianBE'):
        return [d]
    if form == 'DstSrc':
        return [d, s]
    if form in ('DstImm', 'Dst'):
        return [d]
    return []


def check(name, X):
    im = entry.Image(name)
    viol, sample, rows_checked, traces = collections.Counter(), [], 0, 0
    for tr in sorted(traces_for(name, X, E)):
        traces += 1
        data = Path(tr).read_bytes()
        rows = [struct.unpack_from('<12Q', data, o) for o in range(0, len(data) - 95, 96)]
        defined = [True] * 11
        saved = []
        for i, row in enumerate(rows):
            pc = row[11]
            if pc not in im.starts:
                break
            rows_checked += 1
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            for r in reads_of(im, pc):
                if not defined[r]:
                    key = 'r%d' % r
                    viol[key] += 1
                    if len(sample) < 20:
                        sample.append(dict(trace=Path(tr).name, row=i, pc=pc, reg=r))
            if kind == 'Call' and pc in im.calls or kind == 'CallX':
                saved.append(list(defined))
                # the callee sees r1-r5 as arguments; r0 and r6-r9 are not its values
                defined = [False] + defined[1:6] + [False] * 4 + [True]
            elif kind == 'Call':
                # a host call: r0 is its result, r1-r5 are clobbered
                defined = [True] + [False] * 5 + defined[6:]
            elif kind == 'Exit':
                r0 = defined[0]
                if saved:
                    defined = saved.pop()
                    defined = [r0] + [False] * 5 + defined[6:]
            elif kind in ('Load',) or (kind not in ('Store', 'Jump') and form not in ('BranchImm', 'BranchReg')
                                       and op != 0x18):
                defined[d] = True
            elif op == 0x18:
                defined[d] = True
    return dict(traces=traces, rows=rows_checked, violations=dict(viol), samples=sample)


if __name__ == '__main__':
    out = Path(sys.argv[1]).resolve()
    X = E.parent / 'callx-synthetic-exec'
    names = sys.argv[2:] or sorted(l.split('\t')[0] for l in open(X / 'programs.tsv'))
    res, total = {}, collections.Counter()
    for n in names:
        if entry.Image(n).v == 3:
            res[n] = dict(not_applicable='sbpf v3')
            continue
        r = check(n, X)
        res[n] = r
        total['rows'] += r['rows']
        total['traces'] += r['traces']
        total['violations'] += sum(r['violations'].values())
        total['programs_with_violation'] += bool(r['violations'])
        print(n, r['traces'], r['rows'], r['violations'], r['samples'][:2], flush=True)
    p = out / 'regdef-check.json'
    old = json.loads(p.read_text()) if p.exists() and len(names) < 60 else {}
    old.update(res)
    p.write_text(json.dumps(dict(totals=dict(total), programs=res) if len(names) >= 60 else old, indent=1) + '\n')
    print(json.dumps(dict(total)))
