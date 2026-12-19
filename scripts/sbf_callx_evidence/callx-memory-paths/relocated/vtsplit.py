"""Sites unreachable once adjacent vtables are told apart (premise V), with the Formatter-option dead edges.

reclose.py recognizes a vtable by shape ([drop, size, align] followed by code addresses) and lets a
shape run on while code addresses continue, so two vtables placed next to each other in rodata
become one table: materializing the first releases the second's methods too (e.g. aldrin-v1's
Debug vtable at 0x797d8 runs into PadAdapter's). reclose_split.py cuts a shape where another
referenced shape (its base taken by an LDDW or a data word) begins inside it.

Premise V: a method load through a referenced vtable base b reads below the next referenced base
after b. Checked on every trace: for each executed CALLX whose target register was loaded as
[rV + off] with rV holding a referenced base b, b + off must lie in b's cut table.

The site exclusions: reclose.py and reclose_split.py with the same dead edges (rangedead.py's,
fmtguard.py's and builderalt.py's); a bound-only site reached by the first and not the second is
excluded, with the rangedead.py checks (no executed slot lost, no excluded site with a known target).

Usage: vtsplit.py <program>...  (writes out7/vtsplit/<program>.json)"""
import bisect, collections, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M))
sys.path.insert(0, str(M / 'relocated'))
_cwd = os.getcwd()
os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)


def edges(kind, name):
    p = M / 'relocated/out7' / kind / (name + '.json')
    if not p.exists():
        return set()
    j = json.loads(p.read_text())
    return set() if j.get('skipped') else set(map(tuple, j.get('dead_edges', [])))


def analyse(name, ledger):
    import reclose, reclose_split
    from ipcp_ms import traces_for
    from rangedead import known_targets
    im = entry.Image(name)
    dead = edges('rangedead', name) | edges('fmtguard', name) | edges('builderalt', name)
    R0 = reclose.closure(name, frozenset(dead))
    R1 = reclose_split.closure(name, frozenset(dead))
    tables = reclose_split.closure.split_tables
    cut = {b: e for b, e in tables}
    # premise V on the traces
    checked, violations = 0, []
    executed = set()
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        n = len(data) // 96
        rows = [struct.unpack_from('<12Q', data, 96 * i) for i in range(n)]
        for i, row in enumerate(rows):
            pc = row[11]
            executed.add(pc)
            if pc in im.starts and im.ins[pc][0] == 0x8d:
                treg = im.ins[pc][4] & 0xf
                depth = row[10]
                for j in range(i - 1, max(-1, i - 40), -1):
                    rj = rows[j]
                    if rj[10] != depth:
                        continue
                    pj = rj[11]
                    if pj not in im.starts:
                        continue
                    op, d, s, off, imm = im.ins[pj]
                    if d == treg and im.op[op][1] not in ('Store',) and im.op[op][2] not in ('BranchImm', 'BranchReg', 'Branch'):
                        if op == 0x79:
                            vt = rj[s]
                            if vt in cut:
                                checked += 1
                                a = vt + off
                                if not (vt <= a < cut[vt]):
                                    violations.append((tr[-40:], pc, hex(vt), off, hex(cut[vt])))
                        break
    if violations:
        return dict(skipped='premise V violated on a trace', violations=violations[:10], checked=checked)
    lost = sorted(p for p in executed if p in im.starts and p in R0 and p not in R1)
    if lost:
        return dict(skipped='executed slots unreached with split tables', slots=lost[:10])
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'vtable_split_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(premise='V: a method load through a referenced vtable base reads below the next referenced base '
                        '(plus the Formatter-option premises of the dead edges used)',
                callx_loads_checked=checked, dead_edges=len(dead), excluded=excluded, bound=len(bound),
                reached_before=len(R0), reached_after=len(R1))


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/vtsplit'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = analyse(n, ledger)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d CALLX loads checked' % (
            len(r['excluded']), r['bound'], r['callx_loads_checked']), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
