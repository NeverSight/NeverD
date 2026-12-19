"""io::Error drop functions without their Custom arm (premises: type safety, frame discipline,
premise T, premise U).

drop_in_place::<io::Error> tests the repr tag (repr & 3) and only for Custom (1) drops the boxed
payload through its vtable (the CALLX of these sites). iokind.py settles drops whose error was
built a few instructions before them; here the drop is its own function, entered by direct calls
whose callers hand it a pointer to the error.

Per program, for every function holding a bound-only io::Error drop site (the repr loaded from
[r1 + 0], masked with 3, the payload read at [repr + 7] / [repr - 1]):
  - the function must not be released (named by a vtable or a code word: then the callers are not
    bounded) and every direct call of it must hand in r1 a pointer whose io::Error word resolves
    (iocustom.io_word: own-frame cells, image words) to constants whose tag is not 1;
  - then the edges of the function only tag 1 can take are dead (iocustom.custom_edges).
As rangedead.py: no trace takes a dead edge, every executed slot stays reachable after
reclose_up.py drops the dead edges (with the rangedead/fmtguard/builderalt/utf8dead ones and the
iocustom ones), no excluded site has a known target.
Usage: iodrop.py <program>...  (writes out7/iodrop/<program>.json)"""
import collections, json, os, struct, sys, threading
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import specdead  # noqa: E402
import reclose_up  # noqa: E402
import iocustom  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402
from rangedead import known_targets  # noqa: E402

rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
ledger = collections.defaultdict(dict)
for r in rows:
    ledger[r['sample']][r['slot']] = r


def is_io_drop(im, s):
    ops = [(im.op[im.ins[p][0]][0], im.ins[p][3], im.ins[p][4]) for p in range(s - 12, s) if p in im.starts]
    return any(n == 'and64' and i == 3 for n, o, i in ops) and any(n == 'ldxdw' and o == 7 for n, o, i in ops) \
        and any(n == 'ldxdw' and o == -1 for n, o, i in ops)


def analyse(name):
    p = specdead.Prover(name)
    im = p.im
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'io_drop_unreachable'))
    fns = sorted({p.owner(s) for s in bound if is_io_drop(im, s)})
    if not fns:
        return dict(skipped='no io::Error drop site')
    callers = collections.defaultdict(set)
    for c, t in im.calls.items():
        callers[t].add(c)
    dead, proven, refused = set(), {}, {}
    for f in fns:
        if f in p.released:
            refused[f] = 'released (named by a vtable or code word)'
            continue
        cs = [c for c in callers.get(f, ()) if p.reachable(c)]
        if not cs:
            refused[f] = 'no reachable direct caller'
            continue
        bad, vals_all = None, []
        for c in cs:
            g = p.owner(c)
            vals = iocustom.io_word(p, g, c, p.reg_value(g, c, 1), 0)
            if vals is None or any((v & 3) == 1 for v in vals):
                bad = 'call %d: io::Error word %s' % (c, sorted(hex(v) for v in vals) if vals else vals)
                break
            vals_all.append((c, sorted(hex(v) for v in vals)))
        if bad:
            refused[f] = bad
            continue
        e = iocustom.custom_edges(p, f)
        if not e:
            refused[f] = 'no Custom-only edge'
            continue
        dead |= e
        proven[f] = vals_all
    if not dead:
        return dict(skipped='no drop function proven', refused={str(k): v for k, v in refused.items()})
    executed_edges, executed_slots = set(), set()
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(88, len(data) - 7, 96):
            pc = struct.unpack_from('<Q', data, o)[0]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
            prev = pc
    badedges = sorted(x for x in dead if x in executed_edges)
    if badedges:
        return dict(skipped='a trace takes an edge judged dead', edges=badedges)
    other = set()
    for d_ in ('rangedead', 'fmtguard', 'builderalt', 'utf8dead', 'iocustom'):
        fp = M / 'relocated/out7' / d_ / (name + '.json')
        if fp.exists():
            j = json.loads(fp.read_text())
            if not j.get('skipped'):
                other |= set(map(tuple, j.get('dead_edges', [])))
    R0 = reclose_up.closure(name, frozenset(other))
    R1 = reclose_up.closure(name, frozenset(other | dead))
    exec_missing = sorted(q for q in executed_slots if q in im.starts and q not in R1)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(proven={str(k): v for k, v in proven.items()}, refused={str(k): v for k, v in refused.items()},
                dead_edges=sorted(dead), other_dead_edges=len(other), excluded=excluded, bound=len(bound))


def main():
    outd = M / 'relocated/out7/iodrop'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = analyse(n)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d dead edges; %d drop fns proven, %d refused' % (
            len(r['excluded']), r['bound'], len(r['dead_edges']), len(r['proven']), len(r['refused'])), flush=True)


if __name__ == '__main__':
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
