"""Tag-guarded vtable origins through result out-parameters.

specdead.vtables_at resolves the vtable a dispatch loads from every value that can reach the load.
When the vtable comes out of a call that returns an enum such as Result<Box<dyn T>, E> through an
out-pointer, the callee writes the payload words on its Ok and its Err exits alike. The Err payload
is not a vtable, so the merged values are unknown and the resolution fails, although the caller
only reads the vtable on paths where it has tested the tag.

This module reads the same values path by path:

- callee side (`pairs`): the (tag, payload) values the callee leaves in two words of the
  out-struct at its exits, one pair per path: a backward walk from every exit with the two words
  as pending questions (stores through the out-pointer, moves, constants, its own frame cells; a
  direct call handed the out-pointer that always writes both words answers with its own pairs).
  Anything else on a path makes that word unknown on that path; a word still pending at the
  entry is unknown (the caller's earlier contents).
- caller side (`guard`): a forward walk from the call's return point to the dispatch, tracking
  which registers and own-frame cells hold which word of this call's out-struct as the call left
  it (out-struct bytes stored to or possibly written by a later call stop counting). A branch of
  a register holding a word other than the payload against a constant restricts that word's
  value on each edge (the values the callee can leave there); an edge no value takes is not
  followed. Every method load feeding the dispatch must read through the payload word on every
  path, and at the dispatch the admitted tag values select the pairs whose payloads are the
  vtables.
- every path from the function entry to the dispatch passes such a call.

Premises: those of vtables_at (type safety, frame discipline P3 with the ipcp_ms write summaries,
undefined registers); no new one: a path-sensitive reading of the same values."""
import collections, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
import specdead  # noqa: E402

MASK = (1 << 64) - 1
UNK = 'unk'                      # an unknown value in a pair
QUNK = ('unk',)                  # an unknown answer to a pending question
MAXSTATES = 300000


def sx32(imm):
    imm &= 0xffffffff
    return (imm - (1 << 32)) & MASK if imm & 0x80000000 else imm


def cond_holds(kind, a, b):
    """64-bit branch condition `kind` on unsigned 64-bit values a, b."""
    sa = a - (1 << 64) if a >> 63 else a
    sb = b - (1 << 64) if b >> 63 else b
    return {'Eq': a == b, 'Ne': a != b, 'UGt': a > b, 'UGe': a >= b, 'ULt': a < b, 'ULe': a <= b,
            'SGt': sa > sb, 'SGe': sa >= sb, 'SLt': sa < sb, 'SLe': sa <= sb, 'Set': (a & b) != 0}[kind]


class Guarded:
    def __init__(self, p):
        self.p = p
        self.im = p.im
        self.memo = {}
        self.why = None

    def dec(self, pc):
        op, d, s, off, imm = self.im.ins[pc]
        mn, kind, form, w, eff = self.im.op[op]
        return op, d, s, off, imm, kind, form, w

    def single(self, f, pc, reg, tag):
        """The offset of reg at pc when its only value is (tag, offset) ('fp' own frame)."""
        v = self.p.reg_value(f, pc, reg)
        if v is not None and len(v) == 1:
            x = next(iter(v))
            if x[0] == tag:
                return x[1]
        return None

    # ------------------------------------------------------------------ callee side
    def pairs(self, g, k, T, wT, V, depth=0):
        """Set of (tag, payload) that function g leaves at [r_k + T] (wT bytes) and [r_k + V]
        (8 bytes) at its exits, one pair per path; a component is an int or UNK. None if the
        summary does not bound g's writes through r_k."""
        key = ('pairs', g, k, T, wT, V)
        if key in self.memo:
            r = self.memo[key]
            return None if r == 'busy' else r
        if depth > 6:
            return None
        self.memo[key] = 'busy'
        p = self.p
        sm = p.summ.get(g)
        if sm is None or sm.abs or k in sm.argx:
            self.memo[key] = None
            return None
        body = p.function_pcs(g)
        exits = [pc for pc in body if self.im.op[self.im.ins[pc][0]][1] == 'Exit']
        out, seen = set(), set()
        todo = [(e, ('cell', T, wT), ('cell', V, 8)) for e in exits]
        while todo:
            st = todo.pop()
            if st in seen:
                continue
            seen.add(st)
            if len(seen) > MAXSTATES:
                self.memo[key] = None
                return None
            pc, qT, qV = st
            r = self.step_back(g, k, pc, qT, qV, depth)
            if r[0] == 'done':
                out |= r[1]
                continue
            qT, qV = r[1], r[2]
            if (qT[0] in ('val', 'unk') and qV[0] in ('val', 'unk')) or pc == g:
                out.add((qT[1] if qT[0] == 'val' else UNK, qV[1] if qV[0] == 'val' else UNK))
                continue
            for q in p.preds(pc):
                if q in body:
                    todo.append((q, qT, qV))
        self.memo[key] = out
        return out

    def step_back(self, g, k, pc, qT, qV, depth):
        """Apply instruction pc backwards to both questions (from the values just after pc to
        those just before). ('q', qT, qV), or ('done', pairs) when a call answers both."""
        p = self.p
        op, d, s, off, imm, kind, form, w = self.dec(pc)
        if kind not in ('Call', 'CallX'):
            return ('q', self.back_one(g, k, pc, qT), self.back_one(g, k, pc, qV))
        handed = []                              # (register, offset from r_k, ambiguous)
        for j in range(1, 6):
            if kind == 'CallX' and j == (imm & 0xf):
                continue
            v = p.reg_value(g, pc, j)
            if v is None:
                continue                         # P3 + summary: r_k-derived pointers are tracked
            for x in v:
                if x[0] == 'arg' and x[1] == k:
                    handed.append((j, x[2], len(v) > 1))
        g2 = self.im.calls.get(pc) if kind == 'Call' else None
        sm2 = p.summ.get(g2) if g2 is not None else None

        def may_write(q):
            for (j, d0, amb) in handed:
                if sm2 is None or sm2.abs or j in sm2.argx:
                    return True
                rel = q[1] - d0
                for (kk, o, nb) in sm2.may:
                    if kk == j and o < rel + q[2] and rel < o + nb:
                        return True
                for (kk, lo, hi) in sm2.ranges:
                    if kk == j and lo < rel + q[2] and rel < hi:
                        return True
            return False
        wr = [q[0] == 'cell' and may_write(q) for q in (qT, qV)]
        if wr[0] and wr[1] and len(handed) == 1 and not handed[0][2] and sm2 is not None:
            j, d0, amb = handed[0]
            if (j, qT[1] - d0, qT[2]) in sm2.must and (j, qV[1] - d0, 8) in sm2.must:
                sub = self.pairs(g2, j, qT[1] - d0, qT[2], qV[1] - d0, depth + 1)
                if sub is not None:
                    return ('done', sub)
        nq = []
        for q, w_ in zip((qT, qV), wr):
            if w_:
                q = QUNK
            elif q[0] == 'reg' and q[1] <= 5:
                q = QUNK                         # clobbered (r0: the call's result)
            elif q[0] == 'fcell' and p.call_may_write(g, pc, q[1] - (q[1] % 8)):
                q = QUNK
            nq.append(q)
        return ('q', nq[0], nq[1])

    def back_one(self, g, k, pc, q):
        p = self.p
        op, d, s, off, imm, kind, form, w = self.dec(pc)
        if q[0] in ('val', 'unk'):
            return q
        if q[0] == 'reg':
            r = q[1]
            if kind in ('Store', 'Jump', 'Exit') or form in ('BranchImm', 'BranchReg', 'Branch') or d != r:
                return q
            if op == 0x18:
                return ('val', ((self.im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff))
            if kind == 'Mov' and form == 'DstImm':
                return ('val', sx32(imm) if w == 64 else imm & 0xffffffff)
            if kind == 'Mov' and form == 'DstSrc' and w == 64:
                return QUNK if s == 10 else ('reg', s)
            if kind == 'Load':
                v = p.reg_value(g, pc, s)
                if v is not None and len(v) == 1:
                    x = next(iter(v))
                    if x[0] == 'arg' and x[1] == k:
                        return ('cell', x[2] + off, w // 8)
                    if x[0] == 'fp':
                        return ('fcell', x[1] + off, w // 8)
                return QUNK
            return QUNK
        tagname = 'arg' if q[0] == 'cell' else 'fp'
        if kind != 'Store':
            return q
        base = p.reg_value(g, pc, d)
        if base is None:
            if q[0] == 'fcell' and p.maybe_frame(g, pc, d):
                return QUNK
            return q                             # P3: the out-pointer is only reached through r_k
        lo_q, hi_q = q[1], q[1] + q[2]

        def where(x):
            if tagname == 'arg':
                return x[2] + off if (x[0] == 'arg' and x[1] == k) else None
            return x[1] + off if x[0] == 'fp' else None
        hits = [a for a in map(where, base) if a is not None and a < hi_q and lo_q < a + w // 8]
        if not hits:
            return q
        if len(base) != 1 or hits[0] != lo_q or w // 8 != q[2]:
            return QUNK
        if form == 'StoreImm':
            return ('val', sx32(imm) if w == 64 else imm & ((1 << w) - 1))
        return ('reg', s)

    # ------------------------------------------------------------------ caller side
    def origins(self, f, at, reg, depth=0):
        """Calls whose out-struct word reaches reg at `at`, following moves and own-frame spills:
        {(call pc, out-pointer register, struct base (frame offset), word offset)}; None if some
        value has another origin."""
        if depth > 8:
            return None
        p = self.p
        ds = p.defs_of(f, at, reg)
        if ds is None:
            return None
        out = set()
        for dd in ds:
            if dd[0] != 'def':
                return None
            q = dd[1]
            op, d, s, off, imm, kind, form, w = self.dec(q)
            if kind == 'Mov' and form == 'DstSrc' and w == 64 and s != 10:
                sub = self.origins(f, q, s, depth + 1)
            elif kind == 'Load' and w == 64:
                x = self.single(f, q, s, 'fp')
                sub = None if x is None else self.cell_origins(f, q, x + off, depth)
            else:
                sub = None
            if sub is None:
                return None
            out |= sub
        return out

    def cell_origins(self, f, at, cell, depth):
        p = self.p
        im = self.im
        out, seen, todo = set(), set(), list(p.preds(at))
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc not in im.starts:
                return None
            op, d, s, off, imm, kind, form, w = self.dec(pc)
            if kind == 'Store':
                base = p.reg_value(f, pc, d)
                if base is None:
                    if p.maybe_frame(f, pc, d):
                        return None
                elif any(x[0] == 'fp' and x[1] + off < cell + 8 and cell < x[1] + off + w // 8 for x in base):
                    if len(base) != 1 or w != 64 or form == 'StoreImm' or next(iter(base))[1] + off != cell:
                        return None
                    sub = self.origins(f, pc, s, depth + 1)
                    if sub is None:
                        return None
                    out |= sub
                    continue
            elif kind in ('Call', 'CallX') and p.call_may_write(f, pc, cell):
                if kind != 'Call' or pc not in im.calls:
                    return None
                hit = None
                for j in range(1, 6):
                    x = self.single(f, pc, j, 'fp')
                    if x is not None and x <= cell and (hit is None or x > hit[1]):
                        hit = (j, x)
                if hit is None:
                    return None
                out.add((pc, hit[0], hit[1], cell - hit[1]))
                continue
            if pc == f or pc in p.entries:
                return None
            ps = p.preds(pc)
            if not ps:
                return None
            todo.extend(ps)
            if len(seen) > 20000:
                return None
        return out

    def extent(self, g, j):
        sm = self.p.summ.get(g)
        hi = 0
        for (kk, o, nb) in sm.may:
            if kk == j:
                hi = max(hi, o + nb)
        return hi

    def tag_universe(self, g, j, T, wT, V):
        pr = self.pairs(g, j, T, wT, V)
        if pr is None:
            return None
        return frozenset(UNK if t == UNK else t & ((1 << (8 * wT)) - 1) for t, v in pr)

    def guard(self, f, c, j, base, V, loads, S):
        """Forward walk from the return point of call c (out-pointer r_j = own frame + base,
        payload word at base + V) to the dispatch S. Returns the tag constraints S is reached
        under, [{(T, wT): allowed values}], or None if on some path a method load feeding S
        reads through anything but the payload word (or S is reached without passing one)."""
        p = self.p
        g = self.im.calls[c]
        body = p.function_pcs(f)
        toward = p.before(f, S) | {S}
        EXT = max(self.extent(g, j), V + 8)
        lpbr = {lp: br for (lp, br, off) in loads}
        # state: pc, regs {(reg, label)}, spill cells {(cell, label)}, dirty byte ranges of the
        # out-struct (absolute frame offsets), constraints {((T, wT), allowed)}, method loaded
        start = (c + 1, frozenset(), frozenset(), frozenset(), frozenset(), False)
        seen, todo, res = set(), [start], []
        while todo:
            st = todo.pop()
            if st in seen:
                continue
            seen.add(st)
            if len(seen) > MAXSTATES:
                self.why = 'guard: too many states'
                return None
            pc, regs, cells, dirty, cons, loaded = st
            if pc not in body or pc not in toward:
                continue
            if pc == S:
                if not loaded:
                    self.why = 'dispatch %d reached without the method load' % S
                    return None
                res.append(dict(cons))
                continue
            if pc == c:
                continue                         # another call: its own start
            R, C, D = dict(regs), dict(cells), set(dirty)
            op, d, s, off, imm, kind, form, w = self.dec(pc)
            if pc in lpbr:
                if R.get(lpbr[pc]) != ('w', V, 8):
                    self.why = 'method load %d: r%d is not the payload' % (pc, lpbr[pc])
                    return None
                loaded = True
            if kind == 'Exit':
                continue
            if kind in ('Call', 'CallX'):
                for r in range(0, 6):
                    R.pop(r, None)
                for cell in list(C):
                    if p.call_may_write(f, pc, cell):
                        del C[cell]
                for a in range(base, base + EXT, 8):
                    if p.call_may_write(f, pc, a):
                        D.add((a, a + 8))
            elif kind == 'Load':
                R.pop(d, None)
                x = self.single(f, pc, s, 'fp')
                if x is not None:
                    a, nb = x + off, w // 8
                    if a in C and C[a][2] == nb:
                        R[d] = C[a]
                    elif base <= a and a + nb <= base + EXT and not any(lo < a + nb and a < hi for lo, hi in D):
                        R[d] = ('w', a - base, nb)
            elif kind == 'Store':
                x = self.single(f, pc, d, 'fp')
                if x is None:
                    if p.maybe_frame(f, pc, d):
                        C.clear()
                        D.add((base, base + EXT))
                else:
                    lo, hi = x + off, x + off + w // 8
                    for cell in list(C):
                        if cell < hi and lo < cell + C[cell][2]:
                            del C[cell]
                    if lo < base + EXT and base < hi:
                        D.add((lo, hi))
                    if form == 'StoreReg' and s in R and R[s][2] == w // 8:
                        C[lo] = R[s]
            elif kind == 'Mov' and form == 'DstSrc' and w == 64:
                lab = R.get(s) if s != 10 else None
                R.pop(d, None)
                if lab is not None:
                    R[d] = lab
            elif form in ('BranchImm', 'BranchReg', 'Branch') or kind == 'Jump':
                pass
            else:
                R.pop(d, None)                   # any other definition of d
            nst = (frozenset(R.items()), frozenset(C.items()), frozenset(D))
            if form == 'BranchImm' and d in R and R[d][1] != V:
                T, wT = R[d][1], R[d][2]
                U = self.tag_universe(g, j, T, wT, V)
                if U is None:
                    self.why = 'no pairs for word %d' % T
                    return None
                cur = dict(cons).get((T, wT), U)
                b = sx32(imm)
                for nxt, want in ((pc + 1 + off, True), (pc + 1, False)):
                    allowed = frozenset(t for t in cur if t == UNK or cond_holds(kind, t, b) == want)
                    if not allowed:
                        continue                 # no value the callee leaves takes this edge
                    nc = dict(cons)
                    nc[(T, wT)] = allowed
                    todo.append((nxt,) + nst + (frozenset(nc.items()), loaded))
                continue
            for nxt in p.succs(pc):
                todo.append((nxt,) + nst + (cons, loaded))
        return res

    def entry_passes(self, f, calls, S):
        """Does every path from f's entry to S pass one of `calls`?"""
        p = self.p
        seen, todo = set(), list(p.preds(S))
        if S == f:
            return False
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc in calls:
                continue
            if pc == f or pc in p.entries:
                return False
            ps = p.preds(pc)
            if not ps:
                return False
            todo.extend(ps)
            if len(seen) > 50000:
                return False
        return True

    def vtables(self, S):
        """Vtables the CALLX at S can load its method from, by the tag-guarded reading of the
        out-structs they come from; None if not resolved this way (self.why says why)."""
        p = self.p
        im = self.im
        f = p.owner(S)
        treg = im.ins[S][1] if im.v == 3 else (im.ins[S][4] & 0xf)
        loads = p._method_loads(f, S, treg, 0)
        if not loads:
            self.why = 'no method load'
            return None
        orig = set()
        for (lp, br, off) in loads:
            o = self.origins(f, lp, br)
            if not o:
                self.why = 'origins of r%d at %d unknown' % (br, lp)
                return None
            orig |= o
        calls = {o[0] for o in orig}
        if not self.entry_passes(f, calls, S):
            self.why = 'a path from the entry avoids the calls'
            return None
        out = set()
        for (c, j, base, V) in sorted(orig):
            g = im.calls[c]
            cons_list = self.guard(f, c, j, base, V, loads, S)
            if cons_list is None:
                return None
            for cons in cons_list:
                if not cons:
                    self.why = 'dispatch reached with no tag test after call %d' % c
                    return None
                vals = None
                for (T, wT), allowed in cons.items():
                    pr = self.pairs(g, j, T, wT, V)
                    if pr is None:
                        self.why = 'pairs of %d' % g
                        return None
                    vs = {v for t, v in pr if (UNK if t == UNK else t & ((1 << (8 * wT)) - 1)) in allowed}
                    vals = vs if vals is None else (vals & vs)
                bad = [v for v in vals if v == UNK or v not in p.vt_bases]
                if bad:
                    self.why = 'payload not a vtable after call %d: %s' % (c, [hex(v) if v != UNK else v for v in bad][:3])
                    return None
                out |= vals
        return out
