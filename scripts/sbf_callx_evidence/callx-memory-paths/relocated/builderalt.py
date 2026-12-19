"""Alternate (pretty) branches of Debug builders are dead where only integer hex specs set the flag.

fmtguard.py computes, per program, the spec extent: the functions that can see a Formatter whose
flags carry a non-default bit (the argument functions of format specs with such flags, pointer
formatting, and the direct-call closure they hand that Formatter to); its taint check fails when
such a Formatter could escape that closure (stored outside a frame, kept in a frame cell while a
call gets a frame pointer, given to an unresolved dispatch). Every other function therefore only
ever sees Formatters with default flags.

Debug builders (DebugStruct/DebugTuple/DebugInner/DebugMap methods) are outside the extent in these
programs, so their `fmt.alternate()` tests are always false, and the pretty-printing code behind
them (PadAdapter and the ",\\n" / " {\\n" writes) never runs.

Checked per program, for every function outside the spec extent:
  - F = [self + 0] with self the entry r1 (or a copy of it), or F = the entry r1 itself (a Formatter
    passed directly, as to debug_tuple_field1_finish);
  - F is used as a Formatter: a CALLX through [[F + bufvt] + 24 or 32] with r1 = [F + buf] (the
    buffer layout fmtguard derived);
  - a load of F's flags word at fmtguard's flags offset, masked with bits inside fmtguard's extra
    bits, tested against 0 by the next branch: the edge taken when the bits are set is dead.
Then reclose.py drops these edges together with fmtguard's and rangedead.py's dead edges, and the
checks of rangedead.py apply (no trace takes a dead edge, executed slots stay reachable, no
excluded site has a known target). Premises: those of the Formatter-option class.

Usage: builderalt.py <program>...  (writes out7/builderalt/<program>.json)"""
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


DIRECT = os.environ.get('BUILDERALT_DIRECT', '1') == '1'


def analyse(name, ledger, fmtguard_dir='fmtguard', own=('formatter_builder_unreachable',)):
    fg = json.loads((M / 'relocated/out7' / fmtguard_dir / (name + '.json')).read_text())
    if fg.get('skipped') or fg.get('spec_extent') is None:
        return dict(skipped='no fmtguard spec extent: %s' % (fg.get('skipped') or fg.get('spec_extent_note')))
    fa, extra = fg['flags_at'], fg['extra_bits']
    buf, bufvt = fg['formatter']['buf'][0], fg['formatter']['bufvt']
    ext = set(fg['spec_extent'])
    im = entry.Image(name)
    starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()))
    end_of = lambda g: min((s for s in starts if s > g), default=len(im.ins))
    dead, builders = set(), {}
    for g in starts:
        if g in ext:
            continue
        e = end_of(g)
        if e - g > 400:
            continue
        sregs = {1}
        for p in range(g, min(e, g + 4)):
            if p in im.starts and im.ins[p][0] == 0xbf and im.ins[p][2] in sregs:
                sregs.add(im.ins[p][1])
        # F registers: loaded from [self + 0]; kept until redefined (straight-line scan). A Formatter
        # passed directly (the entry r1 or its copy, as in debug_tuple_field1_finish) counts too: a
        # function outside the spec extent sees only default-flag Formatters however it gets them.
        fregs_at = {}
        for p in range(g, e):
            if p not in im.starts:
                continue
            op, d, s, off, imm = im.ins[p]
            if op == 0x79 and s in sregs and off == 0:
                fregs_at[p] = d
        direct = []
        if DIRECT:
            # a Formatter passed directly: a copy of the entry r1 (or r1 itself) that no other
            # instruction of the function writes; r1-r5 only up to the first call
            for r_ in sorted(sregs):
                at_ = g if r_ == 1 else next((p for p in range(g, min(e, g + 4)) if p in im.starts and
                                              im.ins[p][0] == 0xbf and im.ins[p][1] == r_), None)
                if at_ is None:
                    continue
                writes = [p for p in range(g, e) if p in im.starts and p != at_ and im.ins[p][1] == r_ and
                          im.op[im.ins[p][0]][1] not in ('Store',) and im.op[im.ins[p][0]][2] not in ('BranchImm', 'BranchReg')
                          and im.ins[p][0] not in (0x05, 0x85, 0x8d, 0x95)]
                calls_ = [p for p in range(g, e) if p in im.starts and im.ins[p][0] in (0x85, 0x8d)]
                if writes:
                    continue
                stop = e if r_ >= 6 else min(calls_ + [e])
                direct.append((at_, r_, stop))
        if not fregs_at and not direct:
            continue
        # usage as a Formatter: r1 = [F + buf], r? = [F + bufvt], callx through [vt + 24/32]
        used = False
        for p, F in list(fregs_at.items()) + [(a_, r_) for a_, r_, st_ in direct]:
            q_end = min(e, p + 40)
            loads_buf = any(q in im.starts and im.ins[q][0] == 0x79 and im.ins[q][2] == F and im.ins[q][3] == buf
                            for q in range(p, q_end))
            loads_vt = [q for q in range(p, q_end) if q in im.starts and im.ins[q][0] == 0x79 and im.ins[q][2] == F
                        and im.ins[q][3] == bufvt]
            if loads_buf and loads_vt:
                vtr = im.ins[loads_vt[0]][1]
                if any(q in im.starts and im.ins[q][0] == 0x79 and im.ins[q][2] == vtr and im.ins[q][3] in (24, 32)
                       for q in range(loads_vt[0], q_end)) and any(q in im.starts and im.ins[q][0] == 0x8d
                                                                   for q in range(loads_vt[0], q_end)):
                    used = True
                    break
        if not used:
            continue
        found = []
        for p, F in fregs_at.items():
            for q in range(p + 1, min(e, p + 6)):
                if q not in im.starts:
                    continue
                op, d, s, off, imm = im.ins[q]
                if im.ins[q][1] == F and im.op[op][1] not in ('Store',) and op not in (0x15, 0x55):
                    break                                # F redefined
                if op in (0x61, 0x79) and s == F and off == fa:
                    X_ = d
                    # mask: `mov Y, X; and Y, m` or `and X, m`, then `jne/jeq Y, 0`
                    for r in range(q + 1, min(e, q + 5)):
                        if r not in im.starts:
                            continue
                        o2, d2, s2, off2, imm2 = im.ins[r]
                        if o2 == 0x57 and (imm2 & 0xffffffff) and not (imm2 & 0xffffffff & ~extra) and \
                                (d2 == X_ or any(im.ins[t][0] == 0xbf and im.ins[t][1] == d2 and im.ins[t][2] == X_
                                                 for t in range(q + 1, r) if t in im.starts)):
                            t = r + 1
                            while t in im.starts and t < r + 4 and im.ins[t][0] not in (0x15, 0x55):
                                if im.ins[t][1] == d2 and im.op[im.ins[t][0]][1] not in ('Store',):
                                    t = None
                                    break
                                t += 1
                            if t is None or t not in im.starts or im.ins[t][1] != d2 or im.ins[t][4] != 0:
                                break
                            jo, jd, js, joff, jimm = im.ins[t]
                            taken_t = t + 1 + joff
                            # bits set <=> `jne Y, 0` taken / `jeq Y, 0` not taken
                            edge = (t, taken_t) if jo == 0x55 else (t, t + 1)
                            dead.add(edge)
                            found.append((q, r, t, edge))
                            break
                    break
        for at_, F, stop in direct:
            for q in range(at_ + 1, stop):
                if q not in im.starts:
                    continue
                op, d, s, off, imm = im.ins[q]
                if op in (0x61, 0x79) and s == F and off == fa:
                    X_ = d
                    for r in range(q + 1, min(e, q + 5)):
                        if r not in im.starts:
                            continue
                        o2, d2, s2, off2, imm2 = im.ins[r]
                        if o2 == 0x57 and (imm2 & 0xffffffff) and not (imm2 & 0xffffffff & ~extra) and \
                                (d2 == X_ or any(im.ins[t][0] == 0xbf and im.ins[t][1] == d2 and im.ins[t][2] == X_
                                                 for t in range(q + 1, r) if t in im.starts)):
                            t = r + 1
                            while t in im.starts and t < r + 4 and im.ins[t][0] not in (0x15, 0x55):
                                if im.ins[t][1] == d2 and im.op[im.ins[t][0]][1] not in ('Store',):
                                    t = None
                                    break
                                t += 1
                            if t is None or t not in im.starts or im.ins[t][1] != d2 or im.ins[t][4] != 0:
                                break
                            jo, jd, js, joff, jimm = im.ins[t]
                            edge = (t, t + 1 + joff) if jo == 0x55 else (t, t + 1)
                            dead.add(edge)
                            found.append((q, r, t, edge))
                            break
        if found:
            builders[g] = found
    if not dead:
        return dict(skipped='no builder alternate test outside the spec extent')
    from ipcp_ms import traces_for
    import reclose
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
        return dict(skipped='a trace takes an edge judged dead', edges=bad[:10])
    rd = M / 'relocated/out7/rangedead' / (name + '.json')
    rdead = set()
    if rd.exists():
        rj = json.loads(rd.read_text())
        if not rj.get('skipped'):
            rdead = set(map(tuple, rj['dead_edges']))
    fdead = set(map(tuple, fg.get('dead_edges', [])))
    R0 = reclose.closure(name, frozenset(rdead | fdead))
    R1 = reclose.closure(name, frozenset(rdead | fdead | dead))
    exec_missing = sorted(p for p in executed_slots if p in im.starts and p not in R1)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound',) + tuple(own))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(premise='the Formatter-option premises (fmtguard spec extent)', spec_extent=sorted(ext),
                flags_at=fa, extra_bits=extra, builders={str(k): v for k, v in sorted(builders.items())},
                dead_edges=sorted(dead), fmtguard_dead_edges=len(fdead), range_dead_edges=len(rdead),
                excluded=excluded, bound=len(bound))


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/builderalt'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        try:
            r = analyse(n, ledger)
        except FileNotFoundError:
            r = dict(skipped='no fmtguard result')
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d builders, %d dead edges' % (
            len(r['excluded']), r['bound'], len(r['builders']), len(r['dead_edges'])), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
