"""specdead.Prover whose vtables_at falls back to the tag-guarded reading of result out-parameters
(vtguard.py) when the plain resolution leaves a dispatch unknown, and whose zero_at also accepts a
caller value that is a word loaded through a parameter (a stack argument read through r5), by the
rule value_ok already applies to such words; r10 always reads as the frame pointer; its slot test (whether a dispatch target can come
from a slot-k method load) follows a parameter of a function reached only by direct calls to the
values its callers pass; and its frame-cell proof accepts an Option<fmt::Arguments> that is None:
when the plain proof fails for the spec word of an Arguments whose base the call receives (a frame
pointer argument), and one of its slice-pointer words (pieces or args: slice pointers are never
null, even for empty slices, while the spec is an Option and may be) holds the constant 0 on every
path to the call, the value is not an Arguments but None, and is never formatted (type safety).
The slice-pointer offsets are the Arguments words other than the spec word that core::fmt::write
loads, checked on the traces to be non-zero in every execution.

Everything that asks vtables_at (callers_of when bounding the dispatch callers of a released
method, fmtguard's spec extent through resolvable dispatches, vtflow predictions) then sees the
vtables the guarded reading admits. Same premises as vtguard.py (those of vtables_at); its
predictions are trace-checked by vtguard_run.py for every dispatch it resolves."""
import sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
import specdead  # noqa: E402
import vtguard  # noqa: E402
from specdead import MAXDEPTH  # noqa: E402
import collections, struct  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402
X = M.parent / 'callx-synthetic-exec'

_Base = specdead.Prover


class Prover(_Base):
    def vtables_at(self, pc):
        r = _Base.vtables_at(self, pc)
        if r is not None:
            return r
        key = ('vtg', pc)
        if key in self.memo:
            return self.memo[key]
        self.memo[key] = None
        if not hasattr(self, '_guarded'):
            self._guarded = vtguard.Guarded(self)
        v = self._guarded.vtables(pc)
        if v is not None:
            v = set(v)
        self.memo[key] = v
        return v


    def reg_value(self, f, at, reg, depth=0):
        """r10 is read-only in SBF: always this activation's frame pointer (the plain walk gives up
        when it meets another function's entry inside f)."""
        if reg == 10:
            return {('fp', 0)}
        return _Base.reg_value(self, f, at, reg, depth)

    def zero_at(self, f, k, off, depth=0):
        """specdead.Prover.zero_at, also accepting a caller value that is a word loaded through one of
        the caller's parameters ('ld'), by value_ok's rule. The 8-byte word at [r_k + off] is 0 at
        every reachable entry of f."""
        if depth == 0:
            if not hasattr(self, '_niche_cache'):
                self._niche_cache, self.niche_none = {}, []
            if (f, k, off) not in self._niche_cache:
                self._niche_cache[(f, k, off)] = self.niche_offset(f, k, off)
            self.cur_K, self.niche_P = off, self._niche_cache[(f, k, off)]
        key = ('q', f, k, off)
        if key in self.memo:
            r = self.memo[key]
            # A query met again while it is being proven: assume it (induction on the depth of
            # nested calls; the callers outside the cycle establish the base case).
            return r if r is not None else True
        if depth > MAXDEPTH:
            self.fail_reason = 'depth'
            return False
        self.memo[key] = None
        cs, af = self.callers_of(f), []
        if cs is None:
            af = self.argfn_sites(f) if k == 1 else None
            if af is None:
                self.fail_reason = 'f%d has dispatch callers that cannot be bounded' % f
                self.memo[key] = False
                return False
            cs = [(c, self.owner(c)) for c in self.callers.get(f, [])]
        ok = True
        for h, c, E, via in af:
            vals = self.spill_values_via(h, c, E, via)
            if not vals:
                self.fail_reason = 'argument value cell %d of f%d unknown at %d' % (E, h, c)
                ok = False
                break
            for x in sorted(vals):
                good, why = self.value_ok(h, c, x, off, None, depth)
                if not good:
                    self.fail_reason = why
                    ok = False
                    break
            if not ok:
                break
            self.trail.append((c, h, 'argument entry %d' % E))
        for c, g in (cs if ok else []):
            if not self.reachable(c):
                continue
            if self.im.op[self.im.ins[c][0]][1] == 'CallX' and (self.im.ins[c][4] & 0xf) == k:
                # the register holding the CALLX target is not the callee's parameter r_k: the
                # callee would read its own code address as this argument (type safety)
                continue
            groups = self.value_groups(g, c, k)
            if any(v is None or not v for via, v in groups):
                self.fail_reason = 'r%d at %d (in f%d) unknown' % (k, c, g)
                ok = False
                break
            v = set().union(*[v for via, v in groups])
            for via, x in [(via, x) for via, vs in groups for x in sorted(vs)]:
                if x[0] == 'const':
                    w = self.im.ro((x[1] + off) & 0xffffffffffffffff, 8)
                    n_ = self.im.ro((x[1] + off + 8) & 0xffffffffffffffff, 8)
                    if w is None or not self.allowed(w, n_):
                        self.fail_reason = 'at %d: constant Arguments %#x has %s' % (c, x[1], w)
                        ok = False
                        break
                    continue
                if x[0] == 'fp':
                    good, why = self.frame_cell_zero(g, c, x[1] + off, via=via)
                    if not good:
                        self.fail_reason = 'at %d (f%d): %s' % (c, g, why)
                        ok = False
                        break
                elif x[0] == 'arg':
                    if not self.arg_unchanged(g, c, x[1], x[2] + off):
                        self.fail_reason = 'param r%d of f%d may be written before the call at %d' % (x[1], g, c)
                        ok = False
                        break
                    if not self.zero_at(g, x[1], x[2] + off, depth + 1):
                        if self.fail_reason is None:
                            self.fail_reason = 'via param r%d of f%d at call %d (depth limit or cycle)' % (x[1], g, c)
                        self.reasons.append('via param r%d of f%d at call %d' % (x[1], g, c))
                        ok = False
                        break
                    self.trail.append((c, g, 'param r%d' % x[1]))
                elif x[0] == 'ld':
                    # the word [r_k2 + o2] loaded by the caller (a stack argument read through r5,
                    # or a field of a parameter): value_ok's rule, the pointer word unchanged from
                    # the caller's entry to its load and the Arguments behind it never written while
                    # referenced (premise T)
                    good, why = self.value_ok(g, c, x, off, via, depth)
                    if not good:
                        self.fail_reason = why
                        ok = False
                        break
                    self.trail.append((c, g, 'loaded word [r%d%+d]' % (x[1], x[2])))
                else:
                    self.fail_reason = 'at %d: %s' % (c, x)
                    ok = False
                    break
            if not ok:
                break
            self.trail.append((c, g, sorted(v)))
        self.memo[key] = ok
        return ok


    def _may_slot(self, f, at, reg, ks, depth):
        """specdead.Prover._may_slot, following a parameter of a function that only direct calls
        reach to the values its callers pass."""
        if depth > 20:
            return True
        ds = self.defs_of(f, at, reg)
        if ds is None:
            return True
        for d in ds:
            if d[0] == 'entry' and 1 <= reg <= 5 and f not in self.released and f != self.im.entry:
                # a parameter of a function reached only by direct calls: it can hold a slot-k
                # method only if some caller passes one (the same test at each call site)
                cs = [c for c in self.callers.get(f, []) if self.reachable(c)]
                for c in cs:
                    if self._may_slot(self.owner(c), c, reg, ks, depth + 1):
                        return True
                continue
            if d[0] != 'def':
                return True
            p = d[1]
            op, dd, s, off, imm = self.im.ins[p]
            mn, kind, form, w, eff = self.im.op[op]
            if kind == 'Load' and w == 64:
                base = self.reg_value(f, p, s)
                if base is not None and all(x[0] == 'fp' for x in base) and len(base) == 1:
                    # a reload of an own-frame spill: follow the stores to that cell
                    cell = next(iter(base))[1] + off
                    if self._spill_may_slot(f, p, cell, ks, depth + 1):
                        return True
                    continue
                if off in {8 * k for k in ks}:
                    return True
                # premise S' (slot_reach_check.py): a code address found only inside vtables at
                # slot k reaches a CALLX only through an 8-byte load at offset 8k
                continue
            if kind == 'Mov' and form == 'DstSrc' and w == 64:
                if self._may_slot(f, p, s, ks, depth + 1):
                    return True
                continue
            if op == 0x18:
                continue                     # a constant: a loose address, not a vtable-only one
            if kind not in ('Mov',) and form in ('DstImm', 'DstSrc', 'Dst'):
                continue                     # P1: code addresses are never computed
            return True
        return False


    def niche_offset(self, w, k, K):
        """Offsets of the Arguments slice pointers (pieces, args): write's 8-byte loads through its
        Arguments parameter r_k at offsets 0/16/32 other than the spec word K whose traced values
        are all non-zero (observed at least once); None if there is none."""
        loads = {}
        for pc in self.function_pcs(w):
            op, d, s_, off, imm = self.im.ins[pc]
            mn, kind, form, ww, eff = self.im.op[op]
            if kind == 'Load' and ww == 64 and off in (0, 16, 32) and off != K:
                v = self.reg_value(w, pc, s_)
                if v == {('arg', k, 0)}:
                    loads[pc] = (off, d)
        if not loads:
            return None
        vals = collections.defaultdict(set)
        for tr in traces_for(self.name, X, M):
            data = Path(tr).read_bytes()
            n = len(data) // 96
            for i in range(n - 1):
                pc = struct.unpack_from('<Q', data, 96 * i + 88)[0]
                if pc in loads:
                    off, d = loads[pc]
                    vals[off].add(struct.unpack_from('<Q', data, 96 * (i + 1) + 8 * d)[0])
        cands = sorted(off for off, vs in vals.items() if vs and all(v != 0 for v in vs))
        return tuple(cands) or None

    def frame_cell_zero(self, f, at, cell, via=None):
        good, why = _Base.frame_cell_zero(self, f, at, cell, via=via)
        K, P = getattr(self, 'cur_K', None), getattr(self, 'niche_P', None)
        if good or K is None or P is None:
            return good, why
        base = cell - K
        op = self.im.ins[at][0]
        if self.im.op[op][1] not in ('Call', 'CallX'):
            return good, why
        if not any(self.reg_value(f, at, r) == {('fp', base)} for r in range(1, 6)):
            return good, why
        for q in P:
            if self.const_cell(f, at, base + q, 8) == {0}:
                self.niche_none.append((f, at, base, q))
                return True, None
        return good, why


def install():
    """Make specdead.Prover (as used by specdead.prove, fmtguard.analyse, vtflow) this class."""
    specdead.Prover = Prover
