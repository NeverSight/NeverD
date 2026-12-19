"""<str as Debug>::fmt: the Display branch for a single-character escape is dead.

`<str as Debug>::fmt` walks the string; for each char it calls `char::escape_debug_ext`, which
returns an `EscapeDebug`: either a byte sequence (`\\n`, `\\u{..}`, ...) held with its live range
alive = start..end (end <= 10), or the Char variant (the char itself) whose range bytes are the
niche start = 128, end = 129. The loop treats `(end - start) & 255 == 1` as printable and only for
other lengths writes the pending prefix and displays the escape; in the display it tests `end < 129`
for the byte form and otherwise writes the char (the CALLX of these sites). The Char variant has
length 1, so on the escape path end < 129 always holds: the char branch never runs.

Premise E2 (shapes read once, escchar-shapes.json): in the listed `<str as Debug>` shape the escape
struct lives at fp-16, its start/end bytes are read from +12/+13 after the call of escape_debug_ext
at the recorded offset, the escape path is entered only when the length is not 1, and nothing
writes those bytes before the `jlt end, 129` at the recorded offset.
Checked mechanically per program:
  - the recorded call reaches a function of the listed escape_debug_ext shape, whose recorded block
    stores r3 at [r1 + 13] and r2 at [r1 + 12] and returns;
  - on every edge into that block (nichedead.py's analysis of the function, per predecessor), r3 is
    below 129, or r3 = 129 and r2 = 128;
  - the recorded instruction is `jlt rX, 129` and the dead edge is its fallthrough.
Older std (escape built inline in <str as Debug>, displayed by a separate <EscapeDebug as Display>):
the Display function tests the struct's first byte for the Char niche (128) and then writes the char.
Mechanically: the Display function is entered only by direct calls; every direct call inside the
closure (with the other classes' dead edges) is the listed call of the listed <str as Debug> shape,
reached only through the fallthrough of its `jeq rX, 128` test on that byte (the call is unreachable
from the entry without that edge), with no store to the byte and no call given a frame pointer at or
below it in between, and r1 = the struct at the call; the dead edge is the Char test's taken edge.
Validation as rangedead.py: no trace takes the dead edge, every executed slot stays reachable after
reclose_up.py drops the dead edges (with the other classes'), no excluded site has a known target.

Usage: escchar.py <program>...  (writes out7/escchar/<program>.json)"""
import collections, hashlib, json, os, struct, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import nichedead as nd  # noqa: E402

M = nd.M
X = nd.X
SHAPES_FILE = Path(os.environ.get('EC_SHAPES', str(HERE / 'escchar-shapes.json')))
SHAPES = json.loads(SHAPES_FILE.read_text())


def escape_ok(p, g, e):
    """Every edge into g's store block carries (r3 < 129) or (r3, r2) = (129, 128)."""
    im = p.im
    blk = g + e['store_block']
    o1, o2, o3 = im.ins[blk], im.ins[blk + 1], im.ins[blk + 2]
    if not (o1[0] == 0x73 and o1[1] == 1 and o1[2] == 3 and o1[3] == 13 and
            o2[0] == 0x73 and o2[1] == 1 and o2[2] == 2 and o2[3] == 12 and o3[0] == 0x95):
        return 'store block is not stxb [r1+13],r3; stxb [r1+12],r2; exit'
    wk = nd.Walker(p, g, 'guard').run()
    if wk.unknown:
        return 'analysis of the escape function incomplete'
    edges = 0
    for q in im.pred.get(blk, []):
        st = wk.before.get(q)
        if st is None:
            continue                                   # an unreachable predecessor
        for n, s2 in wk.step(q, st.copy()):
            if n != blk:
                continue
            edges += 1
            r3, r2 = s2.regs[3], s2.regs[2]
            small = r3 is not None and r3[0] in ('k', 'i') and nd.as_int(r3)[1] <= 128
            char = r3 == ('k', 129) and r2 == ('k', 128)
            if not (small or char):
                return 'edge %d -> %d: r3 %s r2 %s' % (q, blk, r3, r2)
    return None if edges else 'no edge into the store block'


def guarded_call_ok(p, g, e, c):
    """The older <str as Debug> (escape built inline): the call c of the Display function is reached only
    through the fallthrough of `jeq rX, 128` on the struct's first byte, nothing writes that byte in
    between, and r1 is the struct (fp + struct_fp) at the call."""
    im = p.im
    gl, gd = g + e['guard_load'], g + e['guard']
    o1, o2 = im.ins[gl], im.ins[gd]
    if not (o1[0] == 0x71 and o1[2] == 10 and o1[3] == e['struct_fp'] and o2[0] == 0x15 and o2[1] == o1[1] and o2[4] == 128):
        return 'guard is not ldxb rX,[r10%+d]; jeq rX,128' % e['struct_fp']
    end = p.end_of(g)
    # every path from the entry to the call passes the guard's fallthrough edge
    seen, todo = {g}, [g]
    while todo:
        q = todo.pop()
        for n in im.after.get(q, []):
            if q == gd and n == gd + 1:
                continue
            if g <= n < end and n not in seen and n in im.starts:
                seen.add(n)
                todo.append(n)
    if c in seen:
        return 'the call is reachable without the guard'
    # pcs on paths from the guard's fallthrough to the call that do not pass the guard again
    fwd, todo = {gd + 1}, [gd + 1]
    while todo:
        q = todo.pop()
        if q == c:
            continue
        for n in im.after.get(q, []):
            if g <= n < end and n not in fwd and n in im.starts and n != gd:
                fwd.add(n)
                todo.append(n)
    bwd, todo = {c}, [c]
    while todo:
        q = todo.pop()
        for n in im.pred.get(q, []):
            if g <= n < end and n not in bwd and n in im.starts and n != gd:
                bwd.add(n)
                todo.append(n)
    fwd &= bwd
    wk = nd.Walker(p, g, 'guard').run()
    if wk.unknown:
        return 'caller analysis incomplete'
    lo = e['struct_fp']
    for q in sorted(fwd):
        if q == c:
            continue
        op, d, s_, off, imm = im.ins[q]
        kind = im.op[op][1]
        if kind == 'Store':
            st = wk.before.get(q)
            base = ('fp', 0) if d == 10 else (st.regs[d] if st is not None else None)
            w = {8: 1, 16: 2, 32: 4, 64: 8}[im.op[op][3]]
            if base is None or base[0] != 'fp' or not (base[1] + off + w <= lo or base[1] + off > lo):
                return 'a store at %d may write the struct byte' % q
        if kind in ('Call', 'CallX'):
            st = wk.before.get(q)
            for r in range(1, 6):
                v = st.regs[r] if st is not None else None
                if v is not None and v[0] in ('fp', 'fpx') and v[1] <= lo:
                    return 'call %d gets a frame pointer at or below the struct' % q
    st = wk.before.get(c)
    if st is None or st.regs[1] != ('fp', lo):
        return 'r1 at the call is not the struct'
    return None


def analyse(name, ledger):
    p = nd.Prog(name)
    im = p.im
    dead, proven, refused = set(), [], []
    released = set(json.loads((M / 'relocated/out7' / (name + '.json')).read_text())['released_slots'])
    import reclose_up
    other0 = set()
    for d_ in ('rangedead', 'fmtguard', 'builderalt', 'utf8dead', 'iocustom', 'iokind', 'tuplecomma', 'vtup',
               'backiter', 'fmtguard-g', 'builderalt-g', 'nichedead', 'asciienc'):
        fp_ = M / 'relocated/out7' / d_ / (name + '.json')
        if fp_.exists():
            j = json.loads(fp_.read_text())
            if not j.get('skipped'):
                de = j.get('dead_edges', [])
                if isinstance(de, list):
                    other0 |= {tuple(x) for x in de if isinstance(x, (list, tuple)) and len(x) == 2}
    R_other = None
    for f in sorted(set(im.calls.values()) | set(p.starts)):
        e = SHAPES.get(p.shape(f))
        if e is None or e.get('kind') != 'escape-display':
            continue
        why = None
        if f in released:
            why = 'released by a code word or vtable'
        if R_other is None:
            R_other = reclose_up.closure(name, frozenset(other0))
        live = [c for c, t in im.calls.items() if t == f and c in R_other]
        for c in ([] if why else live):
            g = p.owner(c)
            ge = SHAPES.get(p.shape(g))
            if ge is None or ge.get('kind') != 'str-debug-b' or c != g + ge['call']:
                why = 'reachable call %d is not the listed <str as Debug> call' % c
                break
            why = guarded_call_ok(p, g, ge, c)
            if why:
                break
        b, t = f + e['char_edge'][0], f + e['char_edge'][1]
        ob = im.ins[b]
        if not why and not (ob[0] == 0x15 and ob[4] == 128 and b + 1 + ob[3] == t):
            why = 'the recorded branch is not jeq rX, 128 taken into the char arm'
        if why:
            refused.append(dict(function=f, why=why))
            continue
        dead.add((b, t))
        proven.append(dict(function=f, live_callers=live, dead_edge=(b, t)))
    for f in sorted(set(im.calls.values()) | set(p.starts)):
        e = SHAPES.get(p.shape(f))
        if e is None or e.get('kind') != 'str-debug':
            continue
        g = im.calls.get(f + e['escape_call'])
        ge = SHAPES.get(p.shape(g)) if g is not None else None
        why = None
        if ge is None or ge.get('kind') != 'escape':
            why = 'the recorded call does not reach a listed escape_debug_ext shape'
        else:
            why = escape_ok(p, g, ge)
        b, t = f + e['dead_edge'][0], f + e['dead_edge'][1]
        ob = im.ins[b]
        if not why and not (im.op[ob[0]][1] == 'ULt' and im.op[ob[0]][2] == 'BranchImm' and ob[4] == 129 and t == b + 1):
            why = 'the recorded branch is not jlt rX, 129 with the fallthrough as dead edge'
        if why:
            refused.append(dict(function=f, why=why))
            continue
        dead.add((b, t))
        proven.append(dict(function=f, escape_function=g, dead_edge=(b, t)))
    res = dict(proven=proven, refused=refused, dead_edges=sorted(dead))
    if not dead:
        res['skipped'] = 'no str Debug proven' if (proven or refused) else 'no listed shape'
        return res
    from ipcp_ms import traces_for
    import reclose_up
    from rangedead import known_targets
    executed_edges, executed_slots = set(), set()
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            pc = struct.unpack_from('<Q', data, o + 88)[0]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
            prev = pc
    bad = sorted(x for x in dead if x in executed_edges)
    if bad:
        res.update(skipped='a trace takes an edge judged dead', edges=bad)
        return res
    other = set()
    for d_ in ('rangedead', 'fmtguard', 'builderalt', 'utf8dead', 'iocustom', 'iokind', 'tuplecomma', 'vtup',
               'backiter', 'fmtguard-g', 'builderalt-g', 'nichedead', 'asciienc'):
        fp_ = M / 'relocated/out7' / d_ / (name + '.json')
        if fp_.exists():
            j = json.loads(fp_.read_text())
            if not j.get('skipped'):
                de = j.get('dead_edges', [])
                if isinstance(de, list):
                    other |= {tuple(x) for x in de if isinstance(x, (list, tuple)) and len(x) == 2}
    R0 = reclose_up.closure(name, frozenset(other))
    R1 = reclose_up.closure(name, frozenset(other | dead))
    missing = sorted(q for q in executed_slots if q in im.starts and q not in R1)
    if missing:
        res.update(skipped='executed slots unreached without the dead edges', slots=missing[:10])
        return res
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'escape_char_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        res.update(skipped='would exclude a site with a known target', sites=known)
        return res
    res.update(excluded=excluded, bound=len(bound), other_dead_edges=len(other),
               reached_before=len(R0), reached_after=len(R1), executed_slots=len(executed_slots))
    return res


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = Path(os.environ.get('EC_OUT', str(M / 'relocated/out7/escchar')))
    outd.mkdir(parents=True, exist_ok=True)
    for n in sys.argv[1:]:
        res = analyse(n, ledger)
        res['code_sha256'] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
        res['nichedead_sha256'] = hashlib.sha256((HERE / 'nichedead.py').read_bytes()).hexdigest()
        res['shapes_sha256'] = hashlib.sha256(SHAPES_FILE.read_bytes()).hexdigest()
        (outd / (n + '.json')).write_text(json.dumps(res, indent=1, default=str) + '\n')
        print(n, res.get('skipped') or 'excluded %d of %d bound-only' % (len(res['excluded']), res['bound']),
              'proven %d refused %d' % (len(res['proven']), len(res['refused'])), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
