"""Static check of premise G: a register among r3-r5 that every path to a call writes, and that
nothing reads between that write and the call, is an argument of the call. LLVM removes register
writes no instruction uses, and a call uses only its argument registers; so at a direct call such
a register should be read by the callee before the callee writes it. Counts, over every direct
call in each program, the calls passing such a register to a callee that never reads it first
(an unused parameter of an address-taken function, or a counterexample).
Usage: argreg_check.py <program>...  (prints per program; writes out7/argreg-check.json)"""
import collections, json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry, repair  # noqa: E402
import specdead  # noqa: E402


def light(name):
    import bisect
    p = specdead.Prover.__new__(specdead.Prover)
    im = entry.Image(name)
    p.im, p.memo, p.name = im, {}, name
    cert = json.loads((M / 'relocated/out7' / (name + '.json')).read_text())
    own0 = repair.owner_index(im)
    ents = sorted(set(im.calls.values()) | set(cert['released_slots']) | {im.entry} | {own0(pc) for pc in im.starts})
    p.entries = set(ents)

    def owner(pc, _e=ents):
        i = bisect.bisect_right(_e, pc) - 1
        return _e[i] if i >= 0 else 0
    p.owner = owner
    p.sinks = p.never_returning()
    p.reach = cert['reachable_ranges']
    return p


def only_this_call_uses(p, g, q, j, pc):
    """Is the call at pc the only possible user of the write of r_j at q? Every forward path from
    q reaches pc, or a redefinition of r_j, or the end, without passing another call or an
    instruction that reads r_j. LLVM keeps a register write only if something uses it, and a call
    uses only its argument registers, so r_j is then an argument of the call at pc (premise G)."""
    body = p.function_pcs(g)
    seen, todo = set(), list(p.succs(q))
    while todo:
        x = todo.pop()
        if x in seen or x not in body:
            continue
        seen.add(x)
        if x == pc:
            continue
        op = p.im.ins[x][0]
        kind = p.im.op[op][1]
        if kind in ('Call', 'CallX'):
            return False                        # another call may be the user
        if j in p.reads_regs(x):
            return False
        if j in p.writes_reg(x):
            continue
        todo.extend(p.succs(x))
    return True


def pure_args(p, g, pc, skip=()):
    """Registers r3-r5 written on every path to the call at pc by writes that only calls use."""
    out = []
    for j in (3, 4, 5):
        if j in skip:
            continue
        ds = p.defs_of(g, pc, j)
        if not ds or any(d[0] != 'def' for d in ds):
            continue
        if all(only_this_call_uses(p, g, d[1], j, pc) for d in ds):
            out.append(j)
    return out


def reads_first(p, f):
    """Registers r1-r5 some path from f's entry reads before writing."""
    key = ('rf', f)
    if key in p.memo:
        return p.memo[key]
    body = p.function_pcs(f)
    out = set()
    seen, todo = set(), [(f, frozenset())]
    while todo:
        pc, written = todo.pop()
        if (pc, written) in seen or pc not in body:
            continue
        seen.add((pc, written))
        for r in p.reads_regs(pc):
            if 1 <= r <= 5 and r not in written:
                out.add(r)
        w = written | {r for r in p.writes_reg(pc) if 1 <= r <= 5}
        if len(seen) > 200000:
            break
        for q in p.succs(pc):
            todo.append((q, frozenset(w)))
    p.memo[key] = out
    return out


def check(name):
    p = light(name)
    im = p.im
    stats = collections.Counter()
    examples = []
    for c, g in sorted(im.calls.items()):
        if not any(lo <= c < hi for lo, hi in p.reach):
            continue
        f = p.owner(c)
        args = pure_args(p, f, c)
        if not args:
            continue
        rf = reads_first(p, g)
        stats['calls_with_pure_args'] += 1
        unread = [j for j in args if j not in rf]
        if unread:
            stats['callee_never_reads'] += 1
            if len(examples) < 10:
                examples.append((c, g, unread))
    return dict(stats=dict(stats), examples=examples)


def main():
    out = {}
    for n in sys.argv[1:]:
        out[n] = check(n)
        print(n, out[n]['stats'], out[n]['examples'][:3], flush=True)
    path = M / 'relocated/out7/argreg-check.json'
    old = json.loads(path.read_text()) if path.exists() else {}
    old.update(out)
    path.write_text(json.dumps(old, indent=1) + '\n')


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
