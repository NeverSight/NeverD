"""The one-field, empty-name comma of DebugTuple.

Premises: frame discipline (P3), premise O, premise U, and premise A (aliasing): a pointer argument
the callee writes through designates an object no other pointer argument of the same call overlaps,
as Rust's aliasing rules require of a mutable reference.

core::fmt::builders::DebugTuple::finish writes "," before ")" only when the tuple has exactly one
field, its name is empty and the formatter is not in alternate mode:

    if self.fields == 1 && self.empty_name && !self.is_pretty() { self.fmt.write_str(",")?; }

`empty_name` is `name.is_empty()` of the name the builder was created with; `fields` counts the
field() calls. Named tuples (`Some(..)`, `Custom(..)`, derived tuple structs and variants) never
take the branch, nor do empty-name tuples of two or more elements; only a one-element tuple `(A,)`
does. The open "," write sites (a CALLX of write_str with a one-byte string starting with ',') are
found, and the guarding test located by walking up single-predecessor blocks from the site to the
first conditional branch comparing a loaded value with 0. Three forms:

- frame: the builder is inlined into the site's function, so `empty_name` is a byte of its frame.
  Every store reaching the load writes a constant to that byte (a wider constant store covering it
  counts, the byte extracted; a store's register is evaluated per path, so that edges excluded by
  argument constants drop the values only they bring), and no call in between may write it.
- param: the specialised `debug_tuple_field1_finish` tests its spilled length parameter; the path
  to the site needs length 0, and every caller passes a non-zero constant. The spill slot must hold
  the entry r3 at the test; where the plain proof fails, it is taken along the paths the dead edges
  of the other classes leave (rangedead, fmtguard, builderalt, utf8dead and their guarded readings
  fmtguard-g, builderalt-g: typically the pretty-printing path of the function).
- self: the out-of-line `finish(&self)` reads the flag from `[self + 17]` (and `fields` from the
  word its `fields == 1` test loads). At every direct call of `finish` (which is never
  address-taken), with the builder at the caller's frame offset o, either the flag byte is
  constant 0 (as for `frame`; a constructor call's effect on it is read from the constructor:
  its stores of that byte, evaluated with the constants the call passes, or for an unchanged
  parameter of the caller the constants every caller of the caller passes), or every path from
  the construction (a call that stores 0 to `fields`) to `finish` makes a number of field() calls
  other than 1. A field function adds 1 to `fields` and writes it nowhere else: its only stores
  to the word are `stxdw [arg1 + fo], rX` with rX a reaching load of the same word (through
  copies and spills, or the constant 0 on paths that just found the word to be 0) plus 1, outside
  any loop, the word is always written (summary), and no call inside receives arg1; wrappers that
  only forward to such a function count as one. The builder chain `f.field(..).finish()` is
  followed through field functions that return their first argument.

Argument constants: a function that is never address-taken (no code-address materialization, no
vtable method word, no loose data word) has, in a parameter r_k, the union of the constants every
reachable direct call passes there; branches on the unchanged parameter that no such constant
takes are dead edges for the reasoning above. Writes by calls are judged byte-precisely from the
callee summaries (ipcp_ms may/ranges); a frame pointer the callee lets escape is harmless when it
reaches only the first method of a constant vtable the call passes (whose summary then decides),
or (premise A) when it starts below another argument the callee writes through and the bytes lie
at or above that argument.

Then, as rangedead.py / iocustom.py: no trace takes a dead edge, every executed slot stays
reachable after reclose_up.py drops the dead edges (with the rangedead/fmtguard/builderalt/utf8dead
dead edges and the guarded fmtguard-g/builderalt-g ones), and no excluded site has a known target.
Usage: tuplecomma.py <program>...  (writes out7/tuplecomma/<program>.json)"""
import collections, json, os, struct, sys, threading
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import specdead  # noqa: E402
import specdead_g  # noqa: E402
import reclose_up  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402
from rangedead import known_targets  # noqa: E402

rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
ledger = collections.defaultdict(dict)
for r in rows:
    ledger[r['sample']][r['slot']] = r


class Prover(specdead_g.Prover):
    def reg_value(self, f, pc, r, depth=0):
        """specdead_g's value, or, when that is unknown, the values of the own-frame cells r was
        reloaded from: every definition of r reaching pc must be an 8-byte load of [r10 + off]
        (followed through register copies), and the stores reaching it must be resolved."""
        v = super().reg_value(f, pc, r, depth)
        if v is not None or r == 10 or depth > 4:
            return v
        key = ('rv-spill2', f, pc, r)
        if key in self.memo:
            r_ = self.memo[key]
            return None if r_ is self.INPROGRESS else r_
        self.memo[key] = self.INPROGRESS
        im = self.im
        res = None
        ds = self.defs_of(f, pc, r)
        if ds:
            out = set()
            for d_ in ds:
                if d_[0] != 'def':
                    out = None
                    break
                op, d, s_, off, imm = im.ins[d_[1]]
                if op == 0x79 and s_ == 10:
                    sv = self.spill_values(f, d_[1], off, 0)
                    if not sv or any(x[0] not in ('fp', 'const', 'arg') for x in sv):
                        out = None
                        break
                    out |= set(sv)
                elif op == 0xbf:
                    v2 = self.reg_value(f, d_[1], s_, depth + 1)
                    if not v2:
                        out = None
                        break
                    out |= set(v2)
                else:
                    out = None
                    break
            res = out or None
        self.memo[key] = res
        return res

    def reg_on_paths(self, f, pc, r, dead):
        """Constants r holds at pc along the predecessor paths that avoid `dead` edges (and stay
        in the part of f reachable from its entry without them): the first definition of r on each
        path must be a mov immediate (copies are followed); None otherwise."""
        im = self.im
        live = self.function_pcs_avoiding(f, dead) if dead else None
        ok_ = (lambda q: True) if live is None else (lambda q: q in live)
        out, seen, todo = set(), set(), [(q, r) for q in self.preds(pc) if (q, pc) not in dead and ok_(q)]
        while todo:
            q, rr = todo.pop()
            if (q, rr) in seen:
                continue
            seen.add((q, rr))
            if q not in im.starts or len(seen) > 5000:
                return None
            op, d, s_, off, imm = im.ins[q]
            mn, kind, form, w, eff = im.op[op]
            if kind in ('Call', 'CallX') and rr <= 5:
                return None
            if d == rr and kind != 'Store' and form not in ('BranchImm', 'BranchReg'):
                if op == 0xb7:
                    out.add(imm % (1 << 64))
                    continue
                if op == 0xb4:
                    out.add(imm & 0xffffffff)
                    continue
                if op == 0xbf:
                    rr = s_
                else:
                    return None
            if q == f:
                return None
            todo.extend((x, rr) for x in self.preds(q) if (x, q) not in dead and ok_(x))
        return out or None

    def call_may_write_bytes(self, f, pc, lo, n):
        """call_may_write for the frame bytes [lo, lo + n) instead of an 8-byte cell."""
        if self.frame_pointer_leaked(f):
            return True
        op, d, s, off, imm = self.im.ins[pc]
        kind = self.im.op[op][1]
        g = self.im.calls.get(pc) if kind == 'Call' else None
        sm = self.summ.get(g) if g is not None else None
        logs = (b'sol_log_', b'sol_log_64_', b'sol_log_compute_units_', b'sol_log_pubkey', b'sol_log_data')
        if kind == 'Call' and g is None and specdead.entry.image.hosts.get(imm & 0xffffffff) in logs:
            return False
        regs = {}
        for k in range(1, 6):
            if kind == 'CallX' and k == (imm & 0xf):
                continue
            regs[k] = self.reg_value(f, pc, k)
        # premise A (aliasing): an argument the callee writes through (a precise summary entry, so a
        # mutable reference) designates an object no other argument's object overlaps; an object
        # starting below it therefore ends at or before it
        mut_starts = sorted(next(iter(v))[1] for k, v in regs.items()
                            if v and len(v) == 1 and next(iter(v))[0] == 'fp' and sm is not None and not sm.abs
                            and k not in sm.argx and any(kk == k for (kk, o, m) in sm.may))
        for k in range(1, 6):
            if k not in regs:
                continue
            v = regs[k]
            if v is None:
                if self.maybe_frame(f, pc, k):
                    return True
                continue
            for x in v:
                if x[0] != 'fp':
                    continue
                below = (lo + n <= x[1]) if x[1] != 0 else (lo + n <= -64)
                if not below and any(x[1] < y <= lo for y in mut_starts):
                    continue
                if sm is not None and not sm.abs and k in sm.argx and not below and \
                        self.vtable_call_spares(f, pc, g, k, x, lo, n):
                    continue
                if sm is None or sm.abs or k in sm.argx:
                    if not below:
                        return True
                    continue
                rel = lo - x[1]
                for (kk, o, m) in sm.may:
                    if kk == k and o < rel + n and rel < o + m:
                        return True
                for (kk, a, b) in sm.ranges:
                    if kk == k and a < rel + n and rel < b:
                        return True
        return False

    def escapes_only_to_vtable_call(self, g, k):
        """The argument j of g whose vtable names the only callee r_k reaches: inside g, r_k
        (unchanged) is never stored and is passed only as r1 of CALLXs whose target is the method
        word [r_j + 24] (first trait method) of g's unchanged argument j; None otherwise."""
        key = ('esc-vt', g, k)
        if key in self.memo:
            return self.memo[key]
        im = self.im
        res, js = None, set()
        ok = True
        body = sorted(self.function_pcs(g))
        # lowest frame pointer g hands to any callee: own-frame cells entirely below it are private
        fps = []
        for pc in body:
            op, d, s_, off, imm = im.ins[pc]
            if im.op[op][1] in ('Call', 'CallX'):
                for r in range(1, 6):
                    v = self.reg_value(g, pc, r)
                    if v is None and self.maybe_frame(g, pc, r):
                        fps.append(None)
                    for x in v or ():
                        if x[0] == 'fp':
                            fps.append(x[1])
        floor = None if None in fps else (min(fps) if fps else 0)
        for pc in body:
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store' and form != 'StoreImm' and w == 64:
                v = self.reg_value(g, pc, s_)
                if v is not None and ('arg', k, 0) in v:
                    base = self.reg_value(g, pc, d)
                    if base and len(base) == 1 and next(iter(base))[0] == 'fp' and floor is not None and \
                            next(iter(base))[1] + off + 8 <= floor:
                        continue                     # a private spill of g's own frame
                    ok = False
                    break
            elif kind in ('Call', 'CallX'):
                for r in range(1, 6):
                    if kind == 'CallX' and r == (imm & 0xf):
                        continue
                    v = self.reg_value(g, pc, r)
                    if v is not None and ('arg', k, 0) in v:
                        if kind == 'Call' and len(v) == 1 and pc in im.calls and im.calls[pc] != g:
                            # forwarded to a direct callee: its own vtable argument must be one of
                            # g's arguments passed through unchanged
                            self.memo[key] = None          # recursion guard
                            j2 = self.escapes_only_to_vtable_call(im.calls[pc], r)
                            vj = self.reg_value(g, pc, j2) if j2 is not None else None
                            if not vj or len(vj) != 1 or next(iter(vj))[0] != 'arg' or next(iter(vj))[2] != 0:
                                ok = False
                                break
                            js.add(next(iter(vj))[1])
                            continue
                        if kind != 'CallX' or r != 1 or len(v) != 1:
                            ok = False
                            break
                        t = self.reg_value(g, pc, imm & 0xf)
                        if not t or len(t) != 1:
                            ok = False
                            break
                        tv = next(iter(t))
                        if tv[0] != 'ld' or tv[2] != 24 or tv[1] == k:
                            ok = False
                            break
                        js.add(tv[1])
                if not ok:
                    break
        if ok and len(js) == 1:
            res = js.pop()
        self.memo[key] = res
        return res

    def vtable_call_spares(self, f, pc, g, k, x, lo, n):
        """At the call pc of f to g, the frame pointer x passed as r_k, which g only hands to the
        first method of the vtable it receives as argument j, cannot be used to write [lo, lo + n):
        the caller passes a constant vtable there, and its first method's summary writes nothing
        there through its r1 and does not let r1 escape."""
        j = self.escapes_only_to_vtable_call(g, k)
        if j is None:
            return False
        vt = self.reg_value(f, pc, j)
        if not vt or len(vt) != 1 or next(iter(vt))[0] != 'const':
            return False
        w = self.im.ro(next(iter(vt))[1] + 24, 8)
        h = self.im.slot(w) if w is not None else None
        hs = self.summ.get(h) if h is not None else None
        if hs is None or hs.abs or 1 in hs.argx:
            return False
        rel = lo - x[1]
        for (kk, o, m) in hs.may:
            if kk == 1 and o < rel + n and rel < o + m:
                return False
        for (kk, a, b) in hs.ranges:
            if kk == 1 and a < rel + n and rel < b:
                return False
        return True

    def call_dead_edges(self, f, pc, n):
        """Edges of callee n no execution from the call at pc of f can take: conditional branches
        of n on an unchanged argument against an immediate, given the constants the call passes."""
        im = self.im
        consts = {}
        pconsts = None
        for k in range(1, 6):
            v = self.reg_value(f, pc, k)
            if v and all(x[0] == 'const' for x in v):
                consts[k] = {x[1] for x in v}
            elif v and len(v) == 1 and next(iter(v))[0] == 'arg' and next(iter(v))[2] == 0:
                # f's own unchanged parameter: the constants every caller of f passes (f not named)
                if pconsts is None:
                    key = ('pconsts', f)
                    if key not in self.memo:
                        self.memo[key] = {kk: set(vv) for kk, vv in self.param_dead_edges(f)[1].items()}
                    pconsts = self.memo[key]
                j = next(iter(v))[1]
                if j in pconsts:
                    consts[k] = set(pconsts[j])
        dead = set()
        for q in self.function_pcs(n):
            op, d, s_, off, imm = im.ins[q]
            mn, kind, form, w, eff = im.op[op]
            if form != 'BranchImm':
                continue
            v = self.reg_value(n, q, d)
            if not v or len(v) != 1:
                continue
            x = next(iter(v))
            if x[0] != 'arg' or x[2] != 0 or x[1] not in consts:
                continue
            b = imm % (1 << 64)
            taken = {specdead_cond(kind, a, b) for a in consts[x[1]]}
            if True not in taken:
                dead.add((q, q + 1 + off))
            if False not in taken:
                dead.add((q, q + 1))
        return dead

    def call_byte_values(self, f, pc, cell, w):
        """(values, always) the direct call at pc of f leaves in f's frame bytes [cell, cell + w),
        read from the callee n: the bytes are reached through exactly one frame-pointer argument
        r_k = fp + o, n writes [arg_k + (cell - o)] only with stores of that width whose value is a
        constant on every path that the call's constant arguments allow, no call inside n may write
        them, and `always` tells whether every exit of n is preceded by such a store; None when
        unknown."""
        im = self.im
        n = im.calls.get(pc)
        if n is None:
            return None
        hits = []
        for k in range(1, 6):
            v = self.reg_value(f, pc, k)
            if v is None:
                if self.maybe_frame(f, pc, k):
                    return None
                continue
            for x in v:
                if x[0] == 'fp' and x[1] <= cell:
                    hits.append((k, cell - x[1]))
        if len(hits) != 1:
            return None
        k, rel = hits[0]
        dead = self.call_dead_edges(f, pc, n)
        vals, stores = set(), []
        for q in self.function_pcs(n):
            op, d, s_, off, imm = im.ins[q]
            mn, kind, form, ww, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(n, q, d)
                if base is None:
                    if self.maybe_frame(n, q, d) or True:
                        # an unknown base could alias the object: refuse
                        return None
                if any(x[0] == 'arg' and x[1] == k and x[2] + off < rel + w and rel < x[2] + off + ww // 8
                       for x in base):
                    if base != {('arg', k, 0)} or off != rel or ww // 8 != w:
                        return None
                    stores.append(q)
            elif kind in ('Call', 'CallX'):
                for r in range(1, 6):
                    if kind == 'CallX' and r == (imm & 0xf):
                        continue
                    v = self.reg_value(n, q, r)
                    if v is None:
                        if self.maybe_frame(n, q, r):
                            return None
                        continue
                    if any(x[0] == 'arg' and x[1] == k for x in v):
                        return None
        if not stores:
            return None
        live = self.function_pcs_avoiding(n, dead)
        for q in stores:
            if q not in live:
                continue
            op, d, s_, off, imm = im.ins[q]
            if im.op[op][2] == 'StoreImm':
                vals.add(imm & ((1 << (8 * w)) - 1))
                continue
            rv = self.reg_on_paths(n, q, s_, dead)
            if rv is None:
                return None
            vals |= {x & ((1 << (8 * w)) - 1) for x in rv}
        if not vals:
            return None
        sm = self.summ.get(n)
        always = sm is not None and any(kk == k and o <= rel and rel + w <= o + m for (kk, o, m) in sm.must)
        return vals, always

    def forwarder(self, h):
        """The callee of h when h only forwards to one direct call: no stores, exactly one call,
        which receives h's unchanged arg1, and every exit of h comes right after it."""
        im = self.im
        body = sorted(self.function_pcs(h))
        calls = [q for q in body if im.op[im.ins[q][0]][1] in ('Call', 'CallX')]
        if len(calls) != 1 or im.op[im.ins[calls[0]][0]][1] != 'Call' or calls[0] not in im.calls:
            return None
        if any(im.op[im.ins[q][0]][1] == 'Store' for q in body):
            return None
        if self.reg_value(h, calls[0], 1) != {('arg', 1, 0)}:
            return None
        exits = [q for q in body if im.op[im.ins[q][0]][1] == 'Exit']
        if not exits or any(self.defs_of(h, q, 0) != {('call', calls[0])} and
                            self.reg_value(h, q, 0) != {('arg', 1, 0)} for q in exits):
            return None
        return im.calls[calls[0]]

    def is_field_fn(self, h, fo=0):
        """h adds exactly 1 to the word [arg1 + 0] and writes it nowhere else: its only stores to
        that word are `stxdw [arg1], rX` with rX = (8-byte load of [arg1]) + 1 in the same block,
        it must write the word (summary), and no call inside h receives arg1 (or h only forwards
        to such a function)."""
        key = ('fieldfn', h, fo)
        if key in self.memo:
            return self.memo[key]
        fw = self.forwarder(h)
        if fw is not None and fw != h:
            self.memo[key] = False
            r = self.is_field_fn(fw, fo)
            self.memo[key] = r
            return r
        im = self.im
        ok, stores = True, []
        for q in self.function_pcs(h):
            op, d, s_, off, imm = im.ins[q]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(h, q, d)
                if base is None:
                    ok = False
                    break
                if any(x[0] == 'arg' and x[1] == 1 and x[2] + off < fo + 8 and fo < x[2] + off + w // 8 for x in base):
                    if base != {('arg', 1, 0)} or off != fo or w != 64 or form == 'StoreImm':
                        ok = False
                        break
                    stores.append(q)
            elif kind in ('Call', 'CallX'):
                for r in range(1, 6):
                    if kind == 'CallX' and r == (imm & 0xf):
                        continue
                    v = self.reg_value(h, q, r)
                    if v is not None and any(x[0] == 'arg' and x[1] == 1 for x in v):
                        ok = False
                    if v is None and self.maybe_frame(h, q, r):
                        pass
                if not ok:
                    break
        if ok and stores:
            for q in stores:
                # the stored register is (a reaching 8-byte load of [arg1 + 0]) + 1
                vr = im.ins[q][2]
                b = im.block(q)
                k = q - 1
                add = None
                while k >= b:
                    o = im.ins[k]
                    if o[1] == vr and im.op[o[0]][1] != 'Store':
                        add = k if (o[0] == 0x07 and o[4] == 1) else None
                        break
                    k -= 1
                if add is None or not self.loads_word(h, add, vr, 0, fo) or self.on_loop(h, q):
                    ok = False
                    break
        sm = self.summ.get(h)
        ok = ok and bool(stores) and sm is not None and any(kk == 1 and o_ <= fo and fo + 8 <= o_ + m for (kk, o_, m) in sm.must)
        self.memo[key] = ok
        return ok

    def loads_word(self, h, at, reg, depth, fo=0):
        """Every definition of reg reaching `at` in h is an 8-byte load of [arg1 + 0], through
        register copies and own-frame spills."""
        if depth > 6:
            return False
        im = self.im
        ds = self.defs_of(h, at, reg)
        if not ds:
            return False
        for d_ in ds:
            if d_[0] != 'def':
                return False
            op, d, s_, off, imm = im.ins[d_[1]]
            if op == 0x79 and s_ != 10 and off == fo and self.reg_value(h, d_[1], s_) == {('arg', 1, 0)}:
                continue
            if op == 0xbf and self.loads_word(h, d_[1], s_, depth + 1, fo):
                continue
            if op == 0xb7 and imm == 0 and self.word_zero_on_all_paths(h, d_[1], fo):
                continue                     # [arg1 + 0] was just found to be 0: the same value
            if op == 0x79 and s_ == 10:
                st = self._cell_stores(h, d_[1], off)
                if st and all(x[0] != 'vals' and self.loads_word(h, x[0], x[1], depth + 1, fo) for x in st):
                    continue
            return False
        return True

    def word_zero_on_all_paths(self, h, at, fo=0):
        """Every path from h's entry to `at` takes an edge on which a value loaded from
        [arg1 + 0] compared equal to 0 (and h writes [arg1 + 0] only at the increment, after)."""
        im = self.im
        e0 = set()
        for q in self.function_pcs(h):
            op, d, s_, off, imm = im.ins[q]
            mn, kind, form, w, eff = im.op[op]
            if form == 'BranchImm' and imm == 0 and kind in ('Eq', 'Ne'):
                v = self.reg_value(h, q, d)
                if v and all(x[0] == 'ld' and x[1] == 1 and x[2] == fo for x in v):
                    e0.add((q, q + 1 + off) if kind == 'Eq' else (q, q + 1))
        return bool(e0) and at not in self.function_pcs_avoiding(h, e0)

    def on_loop(self, h, q):
        """Can the instruction q of h run again after it ran (a cycle through q)?"""
        seen, todo = set(), list(self.succs(q))
        body = self.function_pcs(h)
        while todo:
            x = todo.pop()
            if x == q:
                return True
            if x in seen or x not in body:
                continue
            seen.add(x)
            todo.extend(self.succs(x))
        return False

    def returns_arg1(self, h):
        """Every exit of h returns its unchanged first argument in r0."""
        key = ('ret1', h)
        if key in self.memo:
            return self.memo[key]
        im = self.im
        fw = self.forwarder(h)
        if fw is not None and fw != h:
            exits_ = [q for q in self.function_pcs(h) if im.op[im.ins[q][0]][1] == 'Exit']
            if all(self.reg_value(h, q, 0) == {('arg', 1, 0)} for q in exits_):
                self.memo[key] = True
                return True
            self.memo[key] = False
            r = self.returns_arg1(fw)
            self.memo[key] = r
            return r
        exits = [q for q in self.function_pcs(h) if im.op[im.ins[q][0]][1] == 'Exit']
        ok = bool(exits) and all(self.reg_value(h, q, 0) == {('arg', 1, 0)} for q in exits)
        self.memo[key] = ok
        return ok

    def obj_arg(self, g, pc, r=1):
        """Value of r_r at the call pc of g, also when it is r0 of an earlier call (copied) to a
        field function that returns its first argument (the builder chain f.field(..).finish())."""
        v = self.reg_value(g, pc, r)
        if v is not None:
            return v
        ds = self.defs_of(g, pc, r)
        if not ds or len(ds) != 1:
            return None
        d_ = next(iter(ds))
        if d_[0] != 'def' or self.im.ins[d_[1]][0] != 0xbf:
            return None
        src = self.im.ins[d_[1]][2]
        if src != 0:
            return self.obj_arg(g, d_[1], src)
        ds0 = self.defs_of(g, d_[1], 0)
        if not ds0 or len(ds0) != 1:
            return None
        c0 = next(iter(ds0))
        if c0[0] != 'call':
            return None
        h = self.im.calls.get(c0[1])
        if h is None or not self.returns_arg1(h) or not any(self.is_field_fn(h, fo_) for fo_ in (0, 8)):
            return None
        return self.obj_arg(g, c0[1], 1)

    def fields_counts(self, g, c, o, limit=8, fo=0):
        """Possible numbers of field calls on the builder at g's frame offset o between its
        construction (a call that must store 0 to the word [o, o + 8)) and the call at c; None when
        some path is not understood."""
        im = self.im
        out, seen = set(), set()
        todo = [(q, 0) for q in self.preds(c)]
        while todo:
            pc, n = todo.pop()
            if (pc, n) in seen:
                continue
            seen.add((pc, n))
            if n > limit or len(seen) > 20000 or pc not in im.starts:
                return None
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(g, pc, d)
                if base is None:
                    if self.maybe_frame(g, pc, d):
                        return None
                elif any(x[0] == 'fp' and x[1] + off < o + fo + 8 and o + fo < x[1] + off + w // 8 for x in base):
                    return None
            elif kind in ('Call', 'CallX'):
                r1 = self.obj_arg(g, pc, 1) if kind == 'Call' else self.reg_value(g, pc, 1)
                if kind == 'Call' and r1 == {('fp', o)}:
                    h = im.calls.get(pc)
                    cv = self.call_byte_values(g, pc, o + fo, 8)
                    if cv is not None and cv[0] == {0} and cv[1]:
                        out.add(n)
                        continue
                    if h is not None and self.is_field_fn(h, fo) and not any(
                            (self.reg_value(g, pc, r) or {None}) & {('fp', o)} for r in range(2, 6)):
                        todo.extend((x, n + 1) for x in self.preds(pc))
                        continue
                    return None
                if r1 != {('fp', o)} and self.call_may_write_bytes(g, pc, o + fo, 8):
                    return None
            if pc == g or pc in self.entries:
                return None
            ps = self.preds(pc)
            if not ps:
                return None
            todo.extend((x, n) for x in ps)
        return out or None

    def spill_avoiding(self, f, at, cell, dead):
        """Values the 8-byte stores reaching `at` put into f's frame cell `cell`, along the paths
        that avoid `dead` edges and stay reachable from f's entry without them; a call on those
        paths must not write the cell (byte-precise); None when unknown."""
        im = self.im
        live = self.function_pcs_avoiding(f, dead)
        out, seen = set(), set()
        todo = [q for q in self.preds(at) if (q, at) not in dead and q in live]
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc not in im.starts or len(seen) > 20000:
                return None
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(f, pc, d)
                if base is None:
                    if self.maybe_frame(f, pc, d):
                        return None
                elif any(x[0] == 'fp' and x[1] + off < cell + 8 and cell < x[1] + off + w // 8 for x in base):
                    if len(base) != 1 or w != 64 or form == 'StoreImm' or next(iter(base))[1] + off != cell:
                        return None
                    v = self.reg_value(f, pc, s_)
                    if not v:
                        return None
                    out |= set(v)
                    continue
            elif kind in ('Call', 'CallX'):
                if pc in self.memsys or im.calls.get(pc) in self.memcpy_fns:
                    return None
                if self.call_may_write_bytes(f, pc, cell, 8):
                    return None
            if pc == f:
                continue
            if pc in self.entries:
                return None
            ps = [q for q in self.preds(pc) if (q, pc) not in dead and q in live]
            if not ps and not self.preds(pc):
                return None
            todo.extend(ps)
        return out or None

    def function_pcs_avoiding(self, n, dead):
        im = self.im
        seen, todo = set(), [n]
        body = self.function_pcs(n)
        while todo:
            q = todo.pop()
            if q in seen or q not in body:
                continue
            seen.add(q)
            for x in self.succs(q):
                if (q, x) not in dead:
                    todo.append(x)
        return seen

    def const_bytes(self, f, at, cell, w, dead=frozenset()):
        """Constants the stores reaching `at` put into f's frame bytes [cell, cell + w): every store
        overlapping them must cover them with a constant (the covered bytes are extracted); no call
        in between may write them (byte-precise); paths that never write them contribute nothing
        (premise U). None when unknown."""
        im = self.im
        out, seen, todo = set(), set(), list(self.preds(at))
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc not in im.starts:
                return None
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, ww, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(f, pc, d)
                if base is None:
                    if self.maybe_frame(f, pc, d):
                        return None
                else:
                    nb = ww // 8
                    hit = [x for x in base if x[0] == 'fp' and x[1] + off < cell + w and cell < x[1] + off + nb]
                    if hit:
                        if len(base) != 1:
                            return None
                        st = next(iter(base))[1] + off
                        if not (st <= cell and cell + w <= st + nb):
                            return None
                        if form == 'StoreImm':
                            vals = {imm % (1 << 64)}
                        else:
                            v = self.reg_value(f, pc, s_)
                            if dead or not v or any(x[0] != 'const' for x in v):
                                vals = self.reg_on_paths(f, pc, s_, dead)
                                if vals is None:
                                    if not v or any(x[0] != 'const' for x in v):
                                        return None
                                    vals = {x[1] for x in v}
                            else:
                                vals = {x[1] for x in v}
                        sh = 8 * (cell - st)
                        out |= {(x >> sh) & ((1 << (8 * w)) - 1) for x in vals}
                        continue
            elif kind in ('Call', 'CallX'):
                if pc in self.memsys or self.im.calls.get(pc) in self.memcpy_fns:
                    return None
                if self.call_may_write_bytes(f, pc, cell, w):
                    cv = self.call_byte_values(f, pc, cell, w) if kind == 'Call' else None
                    if cv is None:
                        return None
                    vals_, always = cv
                    out |= vals_
                    if always:
                        continue
            if pc == f:
                continue
            if pc in self.entries:
                return None
            ps = [q for q in self.preds(pc) if (q, pc) not in dead]
            if not ps and not self.preds(pc):
                return None
            todo.extend(ps)
            if len(seen) > 20000:
                return None
        return out if out else None

    def named(self, f):
        """Is f's address taken anywhere (code-address LDDW/mov, vtable method word, loose data word)?"""
        im = self.im
        if f in self.loose_data:
            return True
        if not hasattr(self, '_mats'):
            self._mats = set()
            for pc in im.starts:
                if im.ins[pc][0] == 0x18:
                    v = (im.ins[pc][4] & 0xffffffff) | ((im.ins[pc + 1][4] & 0xffffffff) << 32)
                    sl = im.slot(v)
                    if sl is not None:
                        self._mats.add(sl)
            self._vt = set()
            for b in self.vt_base_list:
                for k in range(3, 64):
                    w_ = im.ro(b + 8 * k, 8)
                    if w_ is None or im.slot(w_) is None:
                        break
                    self._vt.add(im.slot(w_))
        return f in self._mats or f in self._vt

    def param_dead_edges(self, f):
        """Edges of f no call can take: f is never address-taken, and at every reachable direct call
        the argument register r_k is a set of constants; a conditional branch of f on the unchanged
        r_k against an immediate can then only take the successors some constant selects."""
        im = self.im
        if self.named(f):
            return set(), {}
        callers = [c for c, t in im.calls.items() if t == f and self.reachable(c)]
        if not callers:
            return set(), {}
        consts = {}
        for k in range(1, 6):
            vals = set()
            for c in callers:
                v = self.reg_value(self.owner(c), c, k)
                if not v or any(x[0] != 'const' for x in v):
                    vals = None
                    break
                vals |= {x[1] for x in v}
            if vals:
                consts[k] = vals
        dead = set()
        for pc in self.function_pcs(f):
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if form != 'BranchImm':
                continue
            v = self.reg_value(f, pc, d)
            if not v or len(v) != 1:
                continue
            x = next(iter(v))
            if x[0] != 'arg' or x[2] != 0 or x[1] not in consts:
                continue
            b = imm % (1 << 64)
            taken = {specdead_cond(kind, a, b) for a in consts[x[1]]}
            if True not in taken:
                dead.add((pc, pc + 1 + off))
            if False not in taken:
                dead.add((pc, pc + 1))
        return dead, {k: sorted(v) for k, v in consts.items()}


def specdead_cond(kind, a, b):
    sa = a - (1 << 64) if a >> 63 else a
    sb = b - (1 << 64) if b >> 63 else b
    return {'Eq': a == b, 'Ne': a != b, 'UGt': a > b, 'UGe': a >= b, 'ULt': a < b, 'ULe': a <= b,
            'SGt': sa > sb, 'SGe': sa >= sb, 'SLt': sa < sb, 'SLe': sa <= sb, 'Set': (a & b) != 0}[kind]


def comma_sites(p, bound):
    im = p.im
    out = []
    for s in sorted(bound):
        if im.op.get(im.ins[s][0], ('',))[1] != 'CallX':
            continue
        r2 = r3 = None
        for q in range(s - 1, s - 8, -1):
            o = im.ins[q]
            if o[0] == 0x18 and o[1] == 2 and r2 is None:
                v = (o[4] & 0xffffffff) | ((im.ins[q + 1][4] & 0xffffffff) << 32)
                b = None
                for lo, hi, imm_, data in im.regions:
                    if lo <= v and v + 1 <= lo + len(data):
                        b = data[v - lo:v - lo + 1]
                r2 = b or b''
            if o[0] == 0xb7 and o[1] == 3 and r3 is None:
                r3 = o[4]
        if r2 == b',' and r3 == 1:
            out.append(s)
    return out


def guard(p, f, s):
    """(branch pc, successor on the path to s, load pc, base reg, offset, width, need_zero) of the
    first conditional branch, walking up single-predecessor blocks from s, that compares a loaded
    value with 0; need_zero tells whether the path to s is the value == 0 successor."""
    im = p.im
    cur = im.block(s)
    for _ in range(8):
        preds = im.pred.get(cur, [])
        if len(preds) != 1:
            return None
        q = preds[0]
        op, d, sr, off, imm = im.ins[q]
        mn, kind, form, w, eff = im.op[op]
        if form == 'BranchImm' and imm == 0 and kind in ('Eq', 'Ne'):
            for k in range(q - 1, max(f, q - 6) - 1, -1):
                o = im.ins[k]
                if o[1] == d and im.op[o[0]][1] == 'Load':
                    taken = q + 1 + off
                    zero_succ = taken if kind == 'Eq' else q + 1
                    return q, cur, k, o[2], o[3], im.op[o[0]][3] // 8, cur == zero_succ
                if o[1] == d:
                    break
        cur = im.block(q)
    return None


def analyse(name):
    p = Prover(name)
    im = p.im
    # this class's earlier rows stay candidates, so a rerun on a rebuilt ledger keeps them
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'tuple_comma_unreachable'))
    sites = comma_sites(p, bound)
    if not sites:
        return dict(skipped='no open comma site')
    other = set()
    for d_ in ('rangedead', 'fmtguard', 'builderalt', 'utf8dead', 'fmtguard-g', 'builderalt-g'):
        fp = M / 'relocated/out7' / d_ / (name + '.json')
        if fp.exists():
            j = json.loads(fp.read_text())
            if not j.get('skipped'):
                other |= set(map(tuple, j.get('dead_edges', [])))
    dead, checks, refused = set(), [], []
    mats = set()
    for pc in im.starts:
        if im.ins[pc][0] == 0x18:
            v = (im.ins[pc][4] & 0xffffffff) | ((im.ins[pc + 1][4] & 0xffffffff) << 32)
            sl = im.slot(v)
            if sl is not None:
                mats.add(sl)
    for s in sites:
        f = p.owner(s)
        g = guard(p, f, s)
        if g is None:
            refused.append((s, 'no empty-name guard found'))
            continue
        q, succ, ld, base, off, w, need_zero = g
        pdead, consts = p.param_dead_edges(f)
        if base == 10 and not need_zero:
            # the empty-name flag is a byte of f's own frame (inlined builder)
            vals = p.const_bytes(f, ld, off, w, frozenset(pdead))
            if vals == {0}:
                dead.add((q, succ))
                checks.append(dict(site=s, kind='frame', fn=f, branch=q, load=ld, cell=off, values=[0],
                                   param_dead_edges=sorted(pdead), param_constants=consts))
                continue
            refused.append((s, 'frame byte %d not constant 0 (%s)' % (off, vals)))
            continue
        if base == 10 and need_zero and w == 8 and off % 8 == 0:
            # the spilled name length of field1_finish: the path to s needs length 0
            sv = p.spill_values(f, ld, off, 0)
            if not sv:
                # along the paths the other classes' dead edges leave (e.g. the pretty-printing path
                # of debug_tuple_field1_finish, dead by builderalt.py)
                sv = p.spill_avoiding(f, ld, off, frozenset(other))
            if sv and len(sv) == 1:
                x = next(iter(sv))
                if x[0] == 'arg' and x[2] == 0 and x[1] in consts and 0 not in consts[x[1]]:
                    dead.add((q, succ))
                    checks.append(dict(site=s, kind='param', fn=f, branch=q, load=ld, cell=off, arg=x[1],
                                       param_constants=consts))
                    continue
            refused.append((s, 'param spill %s, constants %s' % (sv, consts)))
            continue
        if base != 10 and not need_zero and p.reg_value(f, ld, base) == {('arg', 1, 0)}:
            # out-of-line finish(&self): the flag byte [self + off] at every direct call
            if p.named(f):
                refused.append((s, 'self: finish is address-taken'))
                continue
            fos = set()
            for q2 in p.function_pcs(f):
                o2 = im.ins[q2]
                if im.op[o2[0]][2] == 'BranchImm' and o2[4] == 1 and im.op[o2[0]][1] in ('Eq', 'Ne'):
                    v2 = p.reg_value(f, q2, o2[1])
                    if v2 and len(v2) == 1 and next(iter(v2))[0] == 'ld' and next(iter(v2))[1] == 1:
                        fos.add(next(iter(v2))[2])
            fo = fos.pop() if len(fos) == 1 else None
            callers = [c for c, t in im.calls.items() if t == f and p.reachable(c)]
            per, ok = [], bool(callers)
            for c in callers:
                g_ = p.owner(c)
                xv = p.obj_arg(g_, c, 1)
                if not xv or len(xv) != 1 or next(iter(xv))[0] != 'fp':
                    ok = False
                    per.append((c, 'object %s' % (xv,)))
                    break
                o = next(iter(xv))[1]
                vals = p.const_bytes(g_, c, o + off, w, frozenset(p.param_dead_edges(g_)[0]))
                if vals == {0}:
                    per.append((c, 'empty_name 0'))
                    continue
                counts = p.fields_counts(g_, c, o, fo=fo) if fo is not None else None
                if counts and 1 not in counts:
                    per.append((c, 'fields %s' % sorted(counts)))
                    continue
                per.append((c, 'empty_name %s fields %s' % (sorted(vals) if vals else None, sorted(counts) if counts else None)))
                ok = False
                break
            if ok:
                dead.add((q, succ))
                checks.append(dict(site=s, kind='self', fn=f, branch=q, load=ld, offset=off, callers=per))
                continue
            refused.append((s, 'self: %s' % per[-1:]))
            continue
        refused.append((s, 'guard form %s' % (g,)))
    if not dead:
        return dict(skipped='nothing decided', refused=refused)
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
    bad = sorted(e for e in dead if e in executed_edges)
    if bad:
        return dict(skipped='a trace takes an edge judged dead', edges=bad)
    R0 = reclose_up.closure(name, frozenset(other))
    R1 = reclose_up.closure(name, frozenset(other | dead))
    missing = sorted(q for q in executed_slots if q in im.starts and q not in R1)
    if missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=missing[:10])
    allb = sorted(s for s, r in ledger[name].items()
                  if r['disposition'] in ('relocated_closure_target_bound', 'tuple_comma_unreachable'))
    excluded = [s for s in allb if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(sites=sites, checks=checks, refused=refused, dead_edges=sorted(dead), other_dead_edges=len(other),
                excluded=excluded, bound=len(allb))


def main():
    outd = M / 'relocated/out7/tuplecomma'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        try:
            r = analyse(n)
        except Exception as e:  # noqa: BLE001 - record and continue with the next program
            r = dict(skipped='error: %r' % (e,))
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d dead edges; refused %d' % (
            len(r['excluded']), r['bound'], len(r['dead_edges']), len(r['refused'])), flush=True)


if __name__ == '__main__':
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
