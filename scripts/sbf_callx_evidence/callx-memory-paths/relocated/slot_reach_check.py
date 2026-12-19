"""Trace check of premise S'' used by specdead.py.

A code address that appears only inside vtables (never as an LDDW immediate or
a data word outside a vtable) is called by a CALLX only with a target that the
calling activation loaded itself, by an 8-byte load at offset 8k from the base
of a vtable holding that address at slot k, possibly through moves and spills
to its own frame. This replays every register trace, tracking for each
register and each stack word the 8-byte load that produced it (base address
and offset), and checks every executed CALLX to a vtable-only address.
Usage: slot_reach_check.py <out-dir> [programs...]   (writes <out>/slot-reach-check.json)"""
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
from specdead import Prover  # noqa: E402

MASK = (1 << 64) - 1


def check(name, X):
    p = Prover.__new__(Prover)
    p.name = name
    p.im = im = entry.Image(name)
    p.memo = {}
    vt = p.vtable_slots()                  # code slot -> slots in vtables (also fills p.in_vtable)
    loose = p.loose_code()
    only_vt = {s: ks for s, ks in vt.items() if s not in loose}
    bases = set()
    import struct as st
    for lo, hi, immutable, data in im.regions:
        pass
    checked, viol, samples, traces = 0, collections.Counter(), [], 0
    for tr in sorted(traces_for(name, X, E)):
        traces += 1
        data = Path(tr).read_bytes()
        rows = [struct.unpack_from('<12Q', data, o) for o in range(0, len(data) - 95, 96)]
        prov = [None] * 11                 # register -> (load pc, base address, offset)
        mem = {}                           # stack word -> provenance
        saved = []
        for i, row in enumerate(rows):
            pc = row[11]
            if pc not in im.starts:
                break
            regs = row[:11]
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'CallX':
                tgt = regs[imm & 0xf]
                sl = im.slot(tgt)
                if sl is not None and sl in only_vt:
                    checked += 1
                    pv = prov[imm & 0xf]
                    ok = False
                    if pv is not None:
                        lpc, base, loff = pv
                        k = loff // 8 if loff % 8 == 0 else None
                        ok = k in only_vt[sl] and im.ro((base + loff) & MASK, 8) == tgt
                    if not ok:
                        viol['callx'] += 1
                        if len(samples) < 20:
                            samples.append(dict(trace=Path(tr).name, row=i, pc=pc, target=sl, provenance=pv))
                saved.append((list(prov[6:11])))
                prov = [None] * 11
            elif kind == 'Call' and pc in im.calls:
                saved.append((list(prov[6:11])))
                prov = [None] * 11
            elif kind == 'Call':
                for k in range(0, 6):
                    prov[k] = None
            elif kind == 'Exit':
                if saved:
                    sv = saved.pop()
                    prov = [None] * 6 + sv
                else:
                    prov = [None] * 11
            elif kind == 'Load':
                a = (regs[s] + off) & MASK
                if w == 64:
                    if a >> 32 == 2:
                        prov[d] = mem.get(a)
                    else:
                        prov[d] = (pc, regs[s] & MASK, off)
                else:
                    prov[d] = None
            elif kind == 'Store':
                a = (regs[d] + off) & MASK
                n = w // 8
                for b in range(a - 7, a + n):
                    mem.pop(b, None)
                if form != 'StoreImm' and n == 8 and a >> 32 == 2 and prov[s] is not None:
                    mem[a] = prov[s]
            elif kind == 'Mov' and form == 'DstSrc' and w == 64:
                prov[d] = prov[s]
            elif form in ('BranchImm', 'BranchReg') or kind == 'Jump':
                pass
            elif op == 0x18 or kind not in ('Store',):
                prov[d] = None
    return dict(traces=traces, checked=checked, violations=dict(viol), samples=samples,
                vtable_only=len(only_vt))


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
        total['checked'] += r['checked']
        total['traces'] += r['traces']
        total['violations'] += sum(r['violations'].values())
        total['programs_with_violation'] += bool(r['violations'])
        print(n, r['traces'], r['checked'], r['violations'], r['samples'][:2], flush=True)
    (out / 'slot-reach-check.json').write_text(json.dumps(dict(totals=dict(total), programs=res), indent=1) + '\n')
    print(json.dumps(dict(total)))
