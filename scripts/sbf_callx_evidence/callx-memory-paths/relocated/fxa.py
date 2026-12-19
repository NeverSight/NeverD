"""Whole-program value analysis with call-site frame views (SBF v0).

Purpose: decide CALLX reachability more precisely than the relocated closure,
in particular inside core::fmt, where the options of a Formatter and the spec
table of an Arguments decide which branches can run.

Values. A value is (atoms, top, ca):
  atoms  constants (64-bit), ('L', off) a pointer into the current activation's
         frame, ('V', F, c, off) a pointer into the frame of function F as it is
         at F's call site c (c = '*': any of F's call sites); off None = unknown;
  top    an unknown value that is not a frame pointer (premise P3, P3');
  ca     code addresses (slots) the value may hold beyond its constant atoms,
         or ALL. Code addresses are never computed (P1), so ca survives
         widening of the constants.
Memory.
  Own frame: flow-sensitive cells (offset, width) in the analysis of a function.
  Other frames: VIEW[(F, c)], the cells of F's frame as F holds them at call c
  (joined over reanalyses), plus VIEWW[(F, c)], everything written through a
  pointer tagged (F, c) during that call. After call c returns, F joins
  VIEWW[(F, c)] into its own cells.
  Untracked memory (heap, input, unknown pointers): never holds a frame pointer
  (P3', checked on traces by frame_escape_check.py). A load from it yields top
  with ca = code addresses ever stored to untracked memory, code words in image
  data outside vtables, methods of data-referenced vtables, and the vtable slot
  matching the load offset (P2: a vtable pointer points at the vtable's first
  word, so a load at offset 8k from it reads slot k).
Calls. Context-insensitive entry values (joined over callers and resolved
CALLX sites). A CALLX calls exactly the code addresses its target value may
hold; a target with ca = ALL falls back to the closure's released set.
Branches with constant operands are decided; only feasible edges are followed.
Functions are entered only when a reached call or CALLX targets them.

Usage: fxa.py <out-dir> <program> [<program>...]   (writes <out>/fxa-<program>.json)"""
import collections, json, os, struct, sys, time
from pathlib import Path

E = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(E))
cwd = os.getcwd()
os.chdir(E)
import entry  # noqa: E402
os.chdir(cwd)
MASK = (1 << 64) - 1
FRAME = 4096
HEAP, INPUT, STACK = 0x300000000, 0x400000000, 0x200000000
K = int(os.environ.get('FXA_K', '16'))
WIDEN = int(os.environ.get('FXA_WIDEN', '12'))
OFFS = int(os.environ.get('FXA_OFFS', '16'))
ALL = 'ALL'
LOGS = {b'sol_log_', b'sol_log_64_', b'sol_log_compute_units_', b'sol_log_pubkey', b'sol_log_data'}
NORET = {b'abort', b'sol_panic_'}


def sx32(v):
    v &= 0xffffffff
    return (v - (1 << 32) if v >> 31 else v) & MASK


def s64(v):
    return v - (1 << 64) if v >> 63 else v


def alu1(kind, w, x, y):
    m = (1 << w) - 1
    x &= m
    y = (y & m) if y is not None else 0
    if kind == 'Add': r = (x + y) & m
    elif kind == 'Sub': r = (x - y) & m
    elif kind == 'Mul': r = (x * y) & m
    elif kind == 'UDiv':
        if not y:
            return None
        r = x // y
    elif kind == 'URem':
        if not y:
            return None
        r = x % y
    elif kind == 'Or': r = x | y
    elif kind == 'And': r = x & y
    elif kind == 'Xor': r = x ^ y
    elif kind == 'LSh': r = (x << (y & (w - 1))) & m
    elif kind == 'RSh': r = x >> (y & (w - 1))
    elif kind == 'ARSh':
        sx = x - (1 << w) if x >> (w - 1) else x
        r = (sx >> (y & (w - 1))) & m
    elif kind == 'Neg': r = (-x) & m
    else:
        return None
    return r


def cond1(kind, w, a, b):
    m = (1 << w) - 1
    x, y = a & m, b & m
    sx = x - (1 << w) if x >> (w - 1) else x
    sy = y - (1 << w) if y >> (w - 1) else y
    return {'Eq': x == y, 'Ne': x != y, 'UGt': x > y, 'UGe': x >= y, 'ULt': x < y, 'ULe': x <= y,
            'SGt': sx > sy, 'SGe': sx >= sy, 'SLt': sx < sy, 'SLe': sx <= sy, 'Set': (x & y) != 0}[kind]


EMPTY = frozenset()
_INTERN = {}
_JOIN = {}
SMEAR, IRR = 's', 'i'               # cell-map keys: writes at unknown offsets; has irregular cells


def I(v):
    r = _INTERN.get(v)
    if r is None:
        _INTERN[v] = r = v
    return r


def V(atoms=EMPTY, top=False, ca=EMPTY):
    return I((frozenset(atoms), top, ca))


BOT = I((EMPTY, False, EMPTY))
TOP = I((EMPTY, True, EMPTY))       # unknown, not a code address
ANY = I((EMPTY, True, ALL))         # unknown, possibly any code address


def ca_union(a, b):
    if a == ALL or b == ALL:
        return ALL
    return a | b if b else a


def join(x, y):
    if x is None or x is y:
        return y
    if y is None:
        return x
    k = (id(x), id(y))
    r = _JOIN.get(k)
    if r is not None:
        return r
    x, y = I(x), I(y)
    k = (id(x), id(y))
    r = _JOIN.get(k)
    if r is not None:
        return r
    a0, a1, a2 = x
    b0, b1, b2 = y
    r = I((a0 | b0, a1 or b1, ca_union(a2, b2)))
    _JOIN[k] = r
    return r


def ints(v):
    return [a for a in v[0] if isinstance(a, int)]


def is_const(v):
    return not v[1] and v[0] and all(isinstance(a, int) for a in v[0])


def frames_of(v):
    return [a for a in v[0] if not isinstance(a, int)]


class FXA:
    def __init__(self, name, released, static_ca):
        self.name = name
        self.im = im = entry.Image(name)
        assert im.v != 3, 'sbpf v3 frames are not gapped'
        self.released = set(released)
        self.static_ca = frozenset(static_ca)
        self.code_lo, self.code_hi = im.base, im.base + 8 * len(im.ins)
        self.func_starts = set(im.calls.values()) | set(released) | {im.entry} | set(im.functions.values())
        self.entry_args = {}                  # f -> [value]*11 (r0..r10)
        self.view = {}                        # (F, c) -> {(off, n): value}
        self.vieww = collections.defaultdict(dict)   # (F, c) -> {(off|None, n): value}
        self.untracked_ca = frozenset()
        self.returns = {}                     # f -> value
        self.noreturn = {}                    # f -> bool (no exit reached)
        self.readers = collections.defaultdict(set)  # key -> functions that read it
        self.dirty = set()
        self.reached = set()
        self.edges = set()
        self.decided = {}
        self.callx_targets = collections.defaultdict(set)
        self.callx_fallback = set()
        self.violations = collections.Counter()
        self.violation_pcs = collections.defaultdict(set)
        self.leaky = set()
        self.recursive = set()
        self.cg = collections.defaultdict(set)      # discovered call edges (callers -> callees)
        self.reach_memo = {}
        self.store_pairs = set()                    # (X, T): a pointer into X's frame stored into T's frame
        self.vcache = {}
        self.pool_cache = {}
        self.diag = collections.Counter()
        self.analyses = collections.Counter()
        self.state_at = {}
        self.vtables = self.find_vtables()

    # ------------------------------------------------------------------ image
    def word(self, a, n=8):
        for lo, hi, immutable, data in self.im.regions:
            if lo <= a and a + n <= hi:
                return int.from_bytes(data[a - lo:a - lo + n], 'little')
        return None

    def is_code(self, v):
        return self.im.slot(v) is not None

    def find_vtables(self):
        """Word groups shaped like Rust vtables (as in slot_bounds.py)."""
        im = self.im
        words = []
        for lo, hi, immutable, data in im.regions:
            for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
                a = lo + o
                if not (self.code_lo <= a < self.code_hi):
                    words.append((a, struct.unpack_from('<Q', data, o)[0]))
        words.sort()
        tables = {}
        for i in range(len(words) - 3):
            b = words[i][0]
            if words[i + 3][0] != b + 24:
                continue
            drop, size, align = words[i][1], words[i + 1][1], words[i + 2][1]
            if (drop and im.slot(drop) is None) or not align or align & (align - 1) or align > 4096 \
                    or size > (1 << 32) or size % align or im.slot(words[i + 3][1]) is None:
                continue
            j, ms = i + 3, [im.slot(drop) if drop else None, None, None]
            while j < len(words) and words[j][0] == b + 8 * (j - i) and im.slot(words[j][1]) is not None:
                ms.append(im.slot(words[j][1]))
                j += 1
            tables[b] = ms
        return tables

    def slot_methods(self, k):
        out = set()
        for b, ms in self.vtables.items():
            if 0 <= k < len(ms) and ms[k] is not None and ms[k] in self.released:
                out.add(ms[k])
        return frozenset(out)

    def pool(self, off):
        """What a load from untracked memory may yield as code addresses and vtable
        bases: anything the program stored there, static code words, and (P2: a
        vtable pointer points at the vtable's first word) the slot read at this
        offset from a vtable whose base reached untracked memory or static data."""
        key = (off, self.untracked_ca)
        r = self.pool_cache.get(key)
        if r is not None:
            return r
        ca = self.untracked_ca | self.static_ca
        if off is not None and off >= 0 and off % 8 == 0:
            k = off // 8
            out = set()
            for e in ca:
                if isinstance(e, tuple):
                    ms = self.vtables.get(e[1])
                    if ms and k < len(ms) and ms[k] is not None:
                        out.add(ms[k])
            ca = ca | frozenset(out)
        self.pool_cache[key] = ca
        return ca

    # ---------------------------------------------------------------- values
    def ca_of(self, v):
        if v[2] == ALL:
            return ALL
        out = set(v[2])
        for a in v[0]:
            if isinstance(a, int):
                s = self.im.slot(a)
                if s is not None:
                    out.add(s)
                elif a in self.vtables:
                    out.add(('vt', a))
        return frozenset(out)

    def norm(self, v):
        """Bound the constants: beyond K, keep frame atoms and code addresses only."""
        atoms, top, ca = v
        if len(atoms) <= K:
            return I(v)
        ca2 = self.ca_of(v)
        by = collections.defaultdict(set)
        for a in atoms:
            if not isinstance(a, int):
                by[a[:-1]].add(a[-1])
        fr2 = set()
        for key, offs in by.items():
            if len(offs) > OFFS or None in offs:
                fr2.add(key + (None,))
            else:
                fr2 |= {key + (o,) for o in offs}
        has_int = any(isinstance(a, int) for a in atoms)
        return I((frozenset(fr2), top or has_int, ca2))

    def widen(self, v):
        if v is None:
            return None
        atoms, top, ca = v
        if not atoms:
            return v
        fr = {a[:-1] + (None,) for a in atoms if not isinstance(a, int)}
        if any(isinstance(a, int) for a in atoms):
            return I((frozenset(fr), True, self.ca_of(v)))
        return I((frozenset(fr), top, ca))

    def shift(self, v, delta):
        """v + delta for a known delta (None: unknown)."""
        atoms, top, ca = v
        out = set()
        newtop = top
        for a in atoms:
            if isinstance(a, int):
                if delta is None:
                    newtop = True
                else:
                    out.add((a + delta) & MASK)
            else:
                off = a[-1]
                out.add(a[:-1] + ((None if off is None or delta is None else off + delta),))
        keep_ca = ca if delta == 0 else EMPTY
        return self.norm((frozenset(out), newtop, keep_ca))

    # ------------------------------------------------------------- memory ops
    @staticmethod
    def overl(k, a, n):
        return k[0] is None or a is None or (k[0] < a + n and a < k[0] + k[1])

    def read_cells(self, cells, off, n):
        """Read (off, n) from a cell map (key '*' holds writes at unknown offsets).
        None if nothing is known about it (premise U: never-written stack is
        never read, so an unknown cell only joins what was written)."""
        smear = cells.get(SMEAR)
        if off is None:
            r = TOP
            for k, v in cells.items():
                if not isinstance(k, str) and n == 8 and k[1] == 8:
                    r = join(r, v)
            return join(r, smear) if smear is not None else r
        r = cells.get((off, n))
        if n == 8 and not off % 8 and IRR not in cells:
            return join(r, smear) if smear is not None else r
        for o in range(off - 7, off + n):
            for m in (1, 2, 4, 8):
                if (o, m) == (off, n) or o + m <= off:
                    continue
                w = cells.get((o, m))
                if w is None:
                    continue
                if o <= off and off + n <= o + m and is_const(w):
                    sh = (off - o) * 8
                    mk = (1 << (8 * n)) - 1
                    r = join(r, V([(x >> sh) & mk for x in ints(w)]))
                else:
                    r = join(r, TOP)
        if smear is not None:
            r = join(r, smear if n == 8 else TOP)
        return r

    @staticmethod
    def partial(v, n):
        if v is None or n == 8:
            return v
        if is_const(v):
            m = (1 << (8 * n)) - 1
            return V([x & m for x in ints(v)])
        return TOP

    @staticmethod
    def write_local(slots, off, n, val, strong):
        """Write (off, n); returns whether the map changed."""
        if off is None:
            old = slots.get(SMEAR)
            new = join(old, val if n == 8 else TOP)
            if new is not old:
                slots[SMEAR] = new
                return True
            return False
        changed = False
        if (n != 8 or off % 8) and IRR not in slots:
            slots[IRR] = TOP
            changed = True
        for o in range(off - 7, off + n):
            for m in (1, 2, 4, 8):
                if (o, m) == (off, n) or o + m <= off:
                    continue
                k = (o, m)
                if k in slots:
                    if strong:
                        del slots[k]
                        changed = True
                    else:
                        nv = join(slots[k], TOP)
                        if nv != slots[k]:
                            slots[k] = nv
                            changed = True
        old = slots.get((off, n))
        new = val if strong else join(old, val)
        if new is not old:
            slots[(off, n)] = new
            changed = True
        return changed

    def view_cells(self, key):
        c = self.vcache.get(key)
        if c is not None:
            return c
        F, cs = key
        out = {}
        srcs = []
        if cs == '*':
            srcs = [cells for (F2, c2), cells in self.view.items() if F2 == F] + \
                   [cells for (F2, c2), cells in self.vieww.items() if F2 == F]
        else:
            srcs = [self.view.get(key, {}), self.vieww.get(key, {}), self.vieww.get((F, '*'), {})]
        for cells in srcs:
            for k, v in cells.items():
                out[k] = join(out.get(k), v)
        self.vcache[key] = out
        return out

    def view_changed(self, key):
        self.vcache.pop(key, None)
        self.vcache.pop((key[0], '*'), None)
        self.changed(('view', key))
        self.changed(('view', (key[0], '*')))

    # ------------------------------------------------------------ the engine
    def analyze(self, f):
        """One flow-sensitive pass over function f with its current entry values."""
        im = self.im
        self.analyses[f] += 1
        me = f
        args = self.entry_args[f]
        regs0 = list(args[:10]) + [V([('L', 0)])]
        state_in = {f: (regs0, {})}
        work = [f]
        visits = collections.Counter()
        exits = None
        reads = set()
        starred = f in self.leaky          # pointers into this frame were stored into other frames
        recursive = f in self.recursive    # another activation of f may be live

        def conv_out(v, c):
            """An own-frame pointer leaving this activation at call c ('*': stored elsewhere)."""
            if not v[0]:
                return v
            out = set()
            for a in v[0]:
                if not isinstance(a, int) and a[0] == 'L':
                    out.add(('V', me, c, a[1]))
                else:
                    out.add(a)
            return I((frozenset(out), v[1], v[2]))

        def conv_in(v):
            """A pointer to this function's own frame seen again by it: without
            recursion it can only point into the current activation."""
            if not v[0] or recursive:
                return v
            out = set()
            for a in v[0]:
                if not isinstance(a, int) and a[0] == 'V' and a[1] == me:
                    out.add(('L', a[3]))
                else:
                    out.add(a)
            return I((frozenset(out), v[1], v[2]))

        def load(base, off, n, slots, pc):
            out = None
            atoms, top, ca = base
            for a in atoms:
                if isinstance(a, int):
                    addr = (a + off) & MASK
                    if addr == HEAP:
                        out = join(out, TOP)     # the allocator's cursor: a heap address
                    elif addr >> 32 == 1:
                        w = self.word(addr, n)
                        out = join(out, V([w]) if w is not None else TOP)
                    elif addr >> 32 == 2:
                        self.violations['constant_stack_address'] += 1
                        self.violation_pcs['constant_stack_address'].add(pc)
                        out = join(out, ANY)
                    else:
                        out = join(out, I((EMPTY, True, self.pool(off) if n == 8 else EMPTY)))
                elif a[0] == 'L':
                    o = None if a[1] is None else a[1] + off
                    v = self.read_cells(slots, o, n)
                    out = join(out, v if v is not None else TOP)
                else:
                    key = (a[1], a[2])
                    reads.add(('view', key))
                    self.readers[('view', key)].add(me)
                    o = None if a[3] is None else a[3] + off
                    v = self.read_cells(self.view_cells(key), o, n)
                    out = join(out, conv_in(v) if v is not None else TOP)
            if top:
                reads.add(('pool',))
                self.readers[('pool',)].add(me)
                out = join(out, I((EMPTY, True, self.pool(off) if n == 8 else EMPTY)))
                if ca and ca != ALL:
                    # a vtable pointer whose constant was widened away: read its slot
                    for e in ca:
                        if isinstance(e, tuple) and off is not None:
                            w = self.word((e[1] + off) & MASK, n)
                            if w is not None:
                                out = join(out, V([w]))
            if out is None:
                out = TOP
            return self.partial(out, n) if n < 8 else self.norm(out)

        def store(base, off, n, val, slots, pc):
            atoms, top, ca = base
            single = len(atoms) == 1 and not top
            for a in atoms:
                if isinstance(a, int):
                    addr = (a + off) & MASK
                    if addr >> 32 == 2:
                        self.violations['constant_stack_address'] += 1
                        self.violation_pcs['constant_stack_address'].add(pc)
                    elif addr == HEAP:
                        pass                     # the allocator's private cursor word
                    elif addr >> 32 == 1:
                        self.violations['store_to_image'] += 1
                        self.violation_pcs['store_to_image'].add(pc)
                    else:
                        untracked(val, pc)
                elif a[0] == 'L':
                    o = None if a[1] is None else a[1] + off
                    self.write_local(slots, o, n, val, single and o is not None)
                    if recursive:
                        # an outer or inner activation may hold a pointer into this frame
                        w = val if n == 8 else self.partial(val, n)
                        if self.write_local(self.vieww[(me, '*')], o, n, conv_out(w, '*'), False):
                            self.view_changed((me, '*'))
                else:
                    key = (a[1], a[2])
                    o = None if a[3] is None else a[3] + off
                    if frames_of(val):
                        # A pointer into frame X stored into a different frame may be used
                        # during any later call of X: the stored copy loses its call-site
                        # tag ('*': reads see every snapshot of X, writes are merged into X
                        # after every call it makes).
                        out = set()
                        for b in val[0]:
                            if isinstance(b, int):
                                out.add(b)
                            elif b[0] == 'L':
                                leak(me)
                                out.add(('V', me, '*', b[1]))
                            elif b[1] != a[1]:
                                leak(b[1])
                                out.add(('V', b[1], '*', b[3]))
                            else:
                                out.add(b)
                        val = I((frozenset(out), val[1], val[2]))
                    w = val if n == 8 else self.partial(val, n)
                    if self.write_local(self.vieww[key], o, n, w, False):
                        self.view_changed(key)
            if top:
                untracked(val, pc)

        def leak(F):
            self.mark_leaky(F)

        def untracked(val, pc):
            # P3' (checked on traces): a value stored into untracked memory is not a
            # frame pointer, so only its non-frame part can be there.
            if frames_of(val):
                self.diag['frame_atoms_dropped_at_untracked_store'] += 1
            ca2 = self.ca_of(val)
            if ca2 == ALL:
                self.violations['all_code_to_untracked'] += 1
                self.violation_pcs['all_code_to_untracked'].add(pc)
                return
            if not ca2 <= self.untracked_ca:
                self.untracked_ca = self.untracked_ca | ca2
                self.changed(('pool',))

        def call_into(g, regs, pc, slots):
            """Enter g with the caller's r1-r5 (own pointers tagged by this call); r0 and
            r6-r9 hold no value of g (premise R)."""
            if g not in self.cg[me]:
                self.cg[me].add(g)
                self.reach_memo.clear()
                if g == me or self.reaches(g, me):
                    for h in self.cycle_nodes(g, me):
                        if h not in self.recursive:
                            self.recursive.add(h)
                            self.mark_leaky(h)
            vals = [BOT] + [conv_out(regs[k], pc) if regs[k] is not None else BOT for k in range(1, 6)] + [BOT] * 4
            old = self.entry_args.get(g)
            new = vals if old is None else [self.norm(join(x, y)) for x, y in zip(old, vals)]
            if old is None or new != old:
                self.entry_args[g] = new
                self.dirty.add(g)
            # the frame as this call exposes it
            exposed = any(not isinstance(a, int) and a[0] == 'L' for k in range(1, 6) for a in regs[k][0])
            if exposed:
                key = (me, pc)
                snap = {k: conv_out(v, pc) for k, v in slots.items()}
                old = self.view.get(key)
                if old is None:
                    nv = snap
                else:
                    nv = {k: join(old.get(k), snap.get(k)) for k in set(old) | set(snap)}
                if nv != old:
                    self.view[key] = nv
                    self.view_changed(key)
            self.readers[('ret', g)].add(me)
            return exposed

        def after_call(gs, pc, slots, exposed):
            ret = None
            returns = False
            for g in gs:
                if not self.noreturn.get(g, True):
                    returns = True
                    ret = join(ret, self.returns.get(g))
            if exposed or starred or recursive:
                keys = [(me, pc)] + ([(me, '*')] if (starred or recursive) else [])
                for key in keys:
                    self.readers[('view', key)].add(me)
                    for k, v in self.vieww.get(key, {}).items():
                        if k == SMEAR:
                            self.write_local(slots, None, 8, conv_in(v), False)
                        elif not isinstance(k, str):
                            self.write_local(slots, k[0], k[1], conv_in(v), False)
            return returns, (conv_in(ret) if ret is not None else TOP)

        while work:
            pc = work.pop()
            regs, slots = state_in[pc]
            regs, slots = list(regs), dict(slots)
            while True:
                if pc not in im.starts:
                    break
                self.reached.add(pc)
                op, d, s, off, imm = im.ins[pc]
                mn, kind, form, w, eff = im.op[op]
                nxt = pc + (2 if op == 0x18 else 1)
                succs, refine = None, {}
                rec = self.state_at.get(pc)
                snap = [x if x is not None and is_const(x) else None for x in regs[:10]]
                self.state_at[pc] = snap if rec is None else [a if a == b else None for a, b in zip(rec, snap)]
                if op == 0x18:
                    v = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)
                    regs[d] = V([v])
                elif kind == 'Load':
                    regs[d] = load(regs[s], off, w // 8, slots, pc)
                elif kind == 'Store':
                    n = w // 8
                    if form == 'StoreImm':
                        val = V([sx32(imm) & ((1 << w) - 1)])
                    else:
                        val = regs[s] if n == 8 else self.partial(regs[s], n)
                    store(regs[d], off, n, val, slots, pc)
                elif form in ('BranchImm', 'BranchReg'):
                    a = regs[d]
                    b = regs[s] if form == 'BranchReg' else V([sx32(imm)])
                    taken, fall = pc + 1 + off, pc + 1
                    if taken == fall:
                        succs = [fall]
                    elif is_const(a) and is_const(b) and len(a[0]) * len(b[0]) <= 256:
                        outs = {cond1(kind, w, x, y) for x in ints(a) for y in ints(b)}
                        succs = [taken] if outs == {True} else [fall] if outs == {False} else [taken, fall]
                        if len(succs) == 1:
                            self.decided.setdefault(pc, set()).add(succs[0])
                        if len(b[0]) == 1 and len(succs) == 2:
                            (y,) = tuple(b[0])
                            refine[taken] = (d, V([x for x in ints(a) if cond1(kind, w, x, y)]))
                            refine[fall] = (d, V([x for x in ints(a) if not cond1(kind, w, x, y)]))
                    else:
                        succs = [taken, fall]
                        if w == 64 and kind in ('Eq', 'Ne') and is_const(b) and len(b[0]) == 1 and not frames_of(a):
                            refine[taken if kind == 'Eq' else fall] = (d, b)
                elif kind == 'Jump':
                    succs = [pc + 1 + off]
                elif kind == 'Exit':
                    r0 = regs[0] if regs[0] is not None else ANY
                    if any(not isinstance(a, int) and a[0] == 'L' for a in r0[0]):
                        # a returned pointer never points into the returning frame (it would dangle)
                        self.diag['own_frame_atoms_dropped_at_exit'] += 1
                        r0 = I((frozenset(a for a in r0[0] if isinstance(a, int) or a[0] != 'L'), r0[1], r0[2]))
                    exits = join(exits, r0)
                    succs = []
                elif kind == 'Call' and pc in im.calls:
                    g = im.calls[pc]
                    exposed = call_into(g, regs, pc, slots)
                    returns, ret = after_call([g], pc, slots, exposed)
                    for k in range(1, 6):
                        regs[k] = BOT
                    regs[0] = ret
                    if not returns:
                        succs = []
                elif kind == 'Call':
                    nm = entry.image.hosts.get(imm & 0xffffffff)
                    if nm in NORET:
                        succs = []
                    elif nm in LOGS:
                        pass
                    elif nm in (b'sol_memcpy_', b'sol_memmove_'):
                        self.copy(regs[1], regs[2], regs[3], slots, store, load, pc)
                    elif nm == b'sol_memset_':
                        ln = regs[3]
                        if is_const(ln) and max(ints(ln)) <= FRAME:
                            for o in range(0, max(ints(ln))):
                                store(regs[1], o, 1, V([x & 0xff for x in ints(regs[2])]) if is_const(regs[2]) else TOP, slots, pc)
                        else:
                            store(self.shift(regs[1], None), 0, 8, TOP, slots, pc)
                    else:
                        for k in range(1, 6):
                            if frames_of(regs[k]):
                                store(self.shift(regs[k], None), 0, 8, TOP, slots, pc)
                    for k in range(1, 6):
                        regs[k] = BOT
                    regs[0] = TOP
                elif kind == 'Call' or kind == 'CallX':
                    if kind == 'Call':
                        gs = set(self.released)          # an unresolved immediate call
                    else:
                        reg = imm & 0xf
                        t = regs[reg]
                        ca = self.ca_of(t) if t is not None else ALL
                        if ca == ALL:
                            gs = set(self.released)
                            self.callx_fallback.add(pc)
                        else:
                            gs = {x for x in ca if isinstance(x, int)}
                        self.callx_targets[pc] |= gs
                    exposed = False
                    for g in sorted(gs):
                        exposed = call_into(g, regs, pc, slots) or exposed
                    returns, ret = after_call(gs, pc, slots, exposed)
                    for k in range(1, 6):
                        regs[k] = BOT
                    regs[0] = ret
                    if not returns:
                        succs = []
                else:
                    a = regs[d]
                    if kind == 'Mov':
                        b = regs[s] if form == 'DstSrc' else V([sx32(imm)])
                        if w == 64:
                            regs[d] = b
                        elif is_const(b):
                            regs[d] = V([x & 0xffffffff for x in ints(b)])
                        else:
                            regs[d] = TOP
                    elif kind in ('Add', 'Sub') and w == 64 and form == 'DstImm':
                        delta = s64(sx32(imm))
                        regs[d] = self.shift(a, delta if kind == 'Add' else -delta)
                    elif kind in ('Add', 'Sub') and w == 64 and form == 'DstSrc':
                        b = regs[s]
                        if is_const(b) and len(b[0]) <= 4 and not (kind == 'Sub' and frames_of(b)):
                            out = None
                            for y in ints(b):
                                out = join(out, self.shift(a, s64(y) if kind == 'Add' else -s64(y)))
                            regs[d] = out if is_const(a) or frames_of(a) else self.arith(kind, w, a, b)
                        elif kind == 'Add' and is_const(a) and frames_of(b) and len(a[0]) <= 4:
                            out = None
                            for y in ints(a):
                                out = join(out, self.shift(b, s64(y)))
                            regs[d] = out
                        else:
                            regs[d] = self.arith(kind, w, a, b)
                    elif kind in ('EndianLE', 'EndianBE'):
                        if is_const(a):
                            m = (1 << imm) - 1
                            regs[d] = V([(x & m) if kind == 'EndianLE' else
                                         int.from_bytes((x & m).to_bytes(imm // 8, 'little'), 'big') for x in ints(a)])
                        else:
                            regs[d] = TOP
                    elif form in ('DstSrc', 'DstImm', 'Dst'):
                        b = regs[s] if form == 'DstSrc' else (V([sx32(imm)]) if form == 'DstImm' else None)
                        regs[d] = self.arith(kind, w, a, b)
                    else:
                        regs[d] = TOP
                regs[10] = V([('L', 0)])
                if succs is None:
                    succs = [nxt]
                if len(succs) == 1 and succs[0] in im.starts and succs[0] not in im.blocks and not refine:
                    self.edges.add((pc, succs[0]))
                    pc = succs[0]
                    continue
                for v in succs:
                    r2 = regs
                    if v in refine:
                        reg, val = refine[v]
                        if not val[0]:
                            continue
                        r2 = list(regs)
                        r2[reg] = val
                    self.edges.add((pc, v))
                    old = state_in.get(v)
                    if old is None:
                        state_in[v] = (list(r2), dict(slots))
                        work.append(v)
                    else:
                        visits[v] += 1
                        wide = visits[v] > WIDEN
                        orr, osl = old
                        changed = False
                        nr = list(orr)
                        for i in range(10):
                            x = orr[i]
                            j = join(x, r2[i])
                            if j is not x:
                                j = self.norm(j)
                                if wide:
                                    j = self.widen(j)
                                if j is not x:
                                    nr[i] = j
                                    changed = True
                        ns = osl
                        for k, y in slots.items():
                            x = osl.get(k)
                            if x is y:
                                continue
                            if x is None:
                                # written on this path only. Premise U (stack memory is never read
                                # before the activation writes it): a later read on the other path
                                # cannot happen, so the value stands.
                                j = y
                            else:
                                j = join(x, y)
                                if wide and j is not x:
                                    j = self.widen(j)
                            if j is not x:
                                if ns is osl:
                                    ns = dict(osl)
                                ns[k] = j
                        if ns is not osl:
                            changed = True
                        if changed:
                            state_in[v] = (nr, ns)
                            work.append(v)
                break
        noret = exits is None and self.noreturn.get(f, True)
        ret = join(self.returns.get(f), exits) if exits is not None else self.returns.get(f, BOT)
        if self.noreturn.get(f) != noret or self.returns.get(f) is not ret:
            self.noreturn[f] = noret
            self.returns[f] = ret
            self.changed(('ret', f))

    def arith(self, kind, w, a, b):
        if is_const(a) and (b is None or is_const(b)) and len(a[0]) * (len(b[0]) if b else 1) <= 64:
            out = set()
            for x in ints(a):
                for y in (ints(b) if b else [None]):
                    r = alu1(kind, w, x, y)
                    if r is None:
                        return TOP
                    out.add(r)
            return self.norm(V(out))
        fr = set()
        for v in (a, b):
            if v is not None:
                for x in frames_of(v):
                    fr.add(x[:-1] + (None,))     # stays inside its frame (P3)
        return I((frozenset(fr), True, EMPTY))

    def copy(self, dst, src, ln, slots, store, load, pc):
        if is_const(ln) and max(ints(ln)) <= 4 * FRAME:
            n = max(ints(ln))
            if len(ints(ln)) == 1:
                for o in range(0, n - n % 8, 8):
                    store(dst, o, 8, load(src, o, 8, slots, pc), slots, pc)
                for o in range(n - n % 8, n):
                    store(dst, o, 1, load(src, o, 1, slots, pc), slots, pc)
                return
        v = load(self.shift(src, None), 0, 8, slots, pc)
        store(self.shift(dst, None), 0, 8, I((v[0], True, self.ca_of(v))), slots, pc)

    def mark_leaky(self, F):
        if F not in self.leaky:
            self.leaky.add(F)
            self.dirty.add(F)
            for k in list(self.readers):
                if k[0] == 'view' and k[1][0] == F:
                    self.vcache.pop(k[1], None)
                    self.changed(k)

    def reaches(self, a, b):
        """b is reachable from a over discovered call edges (a == b counts)."""
        key = (a, b)
        r = self.reach_memo.get(key)
        if r is None:
            seen, todo = {a}, [a]
            while todo:
                u = todo.pop()
                for v in self.cg.get(u, ()):
                    if v not in seen:
                        seen.add(v)
                        todo.append(v)
            for v in seen:
                self.reach_memo[(a, v)] = True
            r = self.reach_memo.setdefault(key, b in seen)
        return r

    def cycle_nodes(self, g, me):
        nodes = {g, me}
        for u in list(self.cg):
            if self.reaches(g, u) and self.reaches(u, me):
                nodes.add(u)
        return nodes

    def changed(self, key):
        for f in self.readers.get(key, ()):
            self.dirty.add(f)

    def run(self, seconds=3600):
        im = self.im
        t0 = time.time()
        # Premise R: a register that holds no value of the current function (r0 and
        # r6-r9 at entry, r1-r5 after a call) never decides a branch, an address or a
        # call target (LLVM: branching on or calling undef is undefined behaviour), so
        # it is bottom: it adds nothing where paths join.
        self.entry_args[im.entry] = [BOT, V([INPUT])] + [BOT] * 8 + [V([('L', 0)])]
        self.dirty = {im.entry}
        self.order = {im.entry: 0}
        rounds = 0
        while self.dirty:
            rounds += 1
            if time.time() - t0 > seconds:
                raise RuntimeError('fxa: no fixpoint within %d s' % seconds)
            for g in self.dirty:
                if g not in self.order:
                    self.order[g] = len(self.order)
            f = max(self.dirty, key=self.order.get)
            self.dirty.discard(f)
            if rounds % 100 == 0:
                print('  [%s] %d analyses, %d functions, %d reached, %d dirty, %.0f s' % (
                    self.name, rounds, len(self.entry_args), len(self.reached), len(self.dirty), time.time() - t0),
                    file=sys.stderr, flush=True)
            if f not in self.entry_args:
                continue
            self.analyze(f)
            if self.analyses[f] > 2000:
                raise RuntimeError('fxa: function %d analysed %d times' % (f, self.analyses[f]))
        self.rounds = rounds
        return self.reached


def static_code_words(im, vtables_referenced_by_data):
    """Code addresses that untracked loads may yield without a program store: code
    words in image data outside vtables, and the methods of vtables a data word
    points at (released to every CALLX by the relocated closure)."""
    return set()


if __name__ == '__main__':
    out = Path(sys.argv[1]).resolve()
    for name in sys.argv[2:]:
        cert = json.loads((E / 'relocated/out7' / (name + '.json')).read_text())
        released = set(cert['released_slots'])
        t0 = time.time()
        # Code words in data outside vtables and methods of data-referenced vtables are
        # exactly the closure's unconditional releases; approximate them by every
        # released slot that no LDDW or mov materializes (computed below).
        a = FXA(name, released, ())
        lddw = set()
        for pc in a.im.starts:
            if a.im.ins[pc][0] == 0x18:
                v = ((a.im.ins[pc + 1][4] & 0xffffffff) << 32) | (a.im.ins[pc][4] & 0xffffffff)
                s = a.im.slot(v)
                if s is not None:
                    lddw.add(s)
        vt_methods = set()
        for b, ms in a.vtables.items():
            vt_methods |= {m for m in ms if m is not None}
        a.static_ca = frozenset(s for s in released if s not in lddw and s not in vt_methods)
        reached = a.run(float(os.environ.get('FXA_SECONDS', '3600')))
        res = dict(program=name, seconds=round(time.time() - t0, 1), rounds=a.rounds,
                   functions=len(a.entry_args), reached=len(reached), violations=dict(a.violations),
                   violation_pcs={k: sorted(v)[:20] for k, v in a.violation_pcs.items()},
                   leaky=sorted(a.leaky), callx_fallback=sorted(a.callx_fallback),
                   callx_targets={str(k): sorted(v) for k, v in a.callx_targets.items()},
                   untracked_ca=sorted(a.untracked_ca), static_ca=sorted(a.static_ca))
        (out / ('fxa-%s.json' % name)).write_text(json.dumps(res) + '\n')
        import pickle
        with open(out / ('fxa-%s.reached.pkl' % name), 'wb') as fh:
            pickle.dump(dict(reached=reached, edges=a.edges, decided=a.decided, state_at=a.state_at), fh)
        print(name, res['seconds'], 's', 'functions', res['functions'], 'reached', res['reached'],
              'violations', res['violations'], 'fallback', len(a.callx_fallback), 'leaky', len(a.leaky), flush=True)
