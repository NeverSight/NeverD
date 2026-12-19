"""Result::unwrap Err arms whose niche value is never produced (premise V: RawVec invariant).

`Result<Vec<T>, E>` has no separate tag: the Err case is a value of the Vec's capacity that no
capacity can take (newer std: capacity > isize::MAX, the niche 0x8000000000000000) or a null buffer
pointer (older std). A function that builds the Vec in its own frame and unwraps the Result tests
that cell (`jeq rA, N` into the `unwrap_failed` arm). The arm is dead when no path writes N into
the cell before the test.

Per program, for every `Result::unwrap` arm (a block calling the routine the message
"called `Result::unwrap()` on an `Err` value" is passed to) and every edge into it that is the
"equal" side of a comparison with a constant N:
  - a forward analysis of the function holding the guard computes the compared register's value.
    Values: unsigned intervals with a few excluded constants, own-frame addresses (r10 + c),
    pointer arguments. Own-frame 8-byte cells are tracked exactly; an unwritten cell is unknown
    (the frame is not initialised). Conditional jumps refine the tested register (and the frame
    cell it was just loaded from) on each edge; edges whose condition contradicts the known
    values are not followed; calls of never-returning functions end the path;
  - a direct call applies the callee's write summary to the frame cells its pointer arguments
    point at: per argument, the 8-byte cells at fixed offsets it writes on every returning path
    (strong update with the joined value) or on some (joined with the old value), writes at
    unknown offsets (the cells at and above the pointer become unknown), arguments that escape
    into memory, writes through other pointers ("wild"), the joined return value. Summaries are
    computed the same way, transitively. Frame discipline (premise P3, as ipcp_ms.py): a callee
    reaches the caller's frame only through pointers into it, at or above them; a wild write
    reaches the caller's frame only through pointers that escaped or were reachable from memory
    the callee was given; CALLX and unknown syscalls may write anything reachable;
  - RawVec's grow routines, recognised by code shape (each shape read once, listed in
    nichedead-grow-shapes.json), write only a valid capacity (<= isize::MAX) at [r1 + 0] and a
    non-null pointer at [r1 + 8] and nothing else the caller can see: premise V, the invariant
    std's RawVec keeps (the reason the niche exists);
  - the edge is dead when N lies outside the compared value.
Premises: V (above); P3/O, frame discipline as in ipcp_ms.py and fmtguard.py; A, a callee's pointer
arguments that it writes through do not overlap (Rust's exclusive &mut, as tuplecomma.py); U, the
closure is reclose_up.py's (a materialized vtable address releases only the methods at or above
it); and the relocated closure's own premises.
Checks, as rangedead.py: no trace takes a dead edge; at every traced row of every analysed guard
function each register the analysis holds a value for holds a member of it; every executed slot
stays reachable after reclose_up.py drops the dead edges (with the other classes' dead edges); no
excluded site has a known target.

Usage: nichedead.py <program>...  (writes out7/nichedead/<program>.json)"""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import bisect, collections, hashlib, json, os, struct, sys
from pathlib import Path

M = Path(os.environ.get('ND_EVIDENCE', (_SBF_EVIDENCE + '/callx-memory-paths')))
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M))
sys.path.insert(0, str(M / 'relocated'))
_cwd = os.getcwd()
os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)

MASK = (1 << 64) - 1
TOP = ('top',)
FP_LO, FP_HI = 0x200000000, 0x2ffffffff
FRAME_LO = -4096                         # the lowest own-frame offset (4 KiB frames)
WIDTH = {8: 1, 16: 2, 32: 4, 64: 8}
UNWRAP_MSG = b'called `Result::unwrap()` on an `Err` value'
MAXEX = 6
WIDEN_AFTER = int(os.environ.get('ND_WIDEN', '6'))
SUMMARY_MAX = int(os.environ.get('ND_SUMMARY_MAX', '6000'))
DEPTH_MAX = int(os.environ.get('ND_DEPTH', '32'))
STEP_MAX = int(os.environ.get('ND_STEPS', '400000'))
_gs = Path(os.environ.get('ND_GROW', str(Path(__file__).resolve().parent / 'nichedead-grow-shapes.json')))
GROW = json.loads(_gs.read_text()) if _gs.exists() else {}
LOGS = {b'sol_log_', b'sol_log_64_', b'sol_log_compute_units_', b'sol_log_pubkey', b'sol_log_data'}


# ---------------------------------------------------------------- values
def K(c):
    return ('k', c & MASK)


def sx(imm):
    imm &= 0xffffffff
    return (imm - (1 << 32)) & MASK if imm >> 31 else imm


def signed(v):
    return v - (1 << 64) if v >> 63 else v


def as_int(v):
    if v[0] == 'k':
        return v[1], v[1], frozenset()
    if v[0] == 'i':
        return v[1], v[2], v[3]
    if v[0] in ('fp', 'fpx'):
        return FP_LO, FP_HI, frozenset()
    return 0, MASK, frozenset()


def mk_i(lo, hi, ex=frozenset()):
    if lo < 0 or hi > MASK or lo > hi:
        return None
    ex = frozenset(e for e in ex if lo <= e <= hi)
    while lo in ex and lo < hi:
        ex = ex - {lo}
        lo += 1
    while hi in ex and hi > lo:
        ex = ex - {hi}
        hi -= 1
    if lo == hi:
        return None if lo in ex else ('k', lo)
    if len(ex) > MAXEX:
        ex = frozenset(sorted(ex)[:MAXEX])
    return ('i', lo, hi, ex)


def is_top(v):
    return v is None or v[0] == 'top' or (v[0] == 'i' and v[1] == 0 and v[2] == MASK and not v[3])


def norm(v):
    return None if is_top(v) else v


def excludes(v, n):
    if v is None or v[0] in ('top', 'arg', 'argx'):
        return False
    lo, hi, ex = as_int(v)
    return n < lo or n > hi or n in ex


def join(a, b):
    if a == b:
        return a
    if a is None or b is None:
        return None
    if a[0] in ('fp', 'fpx') and b[0] in ('fp', 'fpx'):
        if a[0] == 'fp' and b[0] == 'fp' and a[1] == b[1]:
            return a
        return ('fpx', max(FRAME_LO, min(a[1], b[1])))
    if a[0] in ('arg', 'argx') and b[0] in ('arg', 'argx') and a[1] == b[1]:
        if a[0] == 'arg' and b[0] == 'arg' and a[2] == b[2]:
            return a
        return ('argx', a[1])
    if a[0] in ('arg', 'argx', 'top', 'fpx', 'fp') or b[0] in ('arg', 'argx', 'top', 'fpx', 'fp'):
        if a[0] in ('arg', 'argx', 'top') or b[0] in ('arg', 'argx', 'top'):
            return None
        # a frame address joined with an integer: keep only the exclusions both satisfy
    la, ha, ea = as_int(a)
    lb, hb, eb = as_int(b)
    lo, hi = min(la, lb), max(ha, hb)
    cand = set(ea | eb)
    for e in (la - 1, ha + 1, lb - 1, hb + 1, 0, 1 << 63):
        cand.add(e)
    ex = frozenset(e for e in cand if 0 <= e <= MASK and lo <= e <= hi and excludes(a, e) and excludes(b, e))
    return norm(mk_i(lo, hi, ex))


def widen(old, new):
    j = join(old, new)
    if j == old or j is None or old is None:
        return j
    if j[0] == 'i' and old[0] in ('i', 'k'):
        lo0, hi0, _ = as_int(old)
        lo = j[1] if j[1] >= lo0 else 0
        hi = j[2] if j[2] <= hi0 else MASK
        # keep the niche exclusions the joined value implies (explicit or by its bounds)
        return norm(mk_i(lo, hi, frozenset(e for e in (0, 1 << 63) if excludes(j, e))))
    return j


# ---------------------------------------------------------------- arithmetic
def alu(kind, w, x, y):
    lim = (1 << w) - 1
    if x[0] == 'k' and y[0] == 'k':
        a, b = x[1], y[1]
        if w == 32:
            a &= lim
            b &= lim
        sh = b & (w - 1)
        r = {'Add': lambda: a + b, 'Sub': lambda: a - b, 'Mul': lambda: a * b,
             'UDiv': lambda: a // b if b else None, 'URem': lambda: a % b if b else None,
             'Or': lambda: a | b, 'And': lambda: a & b, 'Xor': lambda: a ^ b,
             'LSh': lambda: a << sh, 'RSh': lambda: a >> sh,
             'ARSh': lambda: ((a - (1 << w)) if a >> (w - 1) else a) >> sh}[kind]()
        return None if r is None else K(r & lim)
    if w == 64 and kind in ('Add', 'Sub') and y[0] == 'k':
        d = signed(y[1]) * (1 if kind == 'Add' else -1)
        if x[0] == 'fp':
            return ('fp', x[1] + d)
        if x[0] == 'arg':
            return ('arg', x[1], x[2] + d)
        if x[0] == 'argx':
            return x
        if x[0] == 'fpx':
            return x if d >= 0 else ('fpx', FRAME_LO)
    if w == 64 and kind == 'Add' and x[0] == 'k' and y[0] in ('fp', 'arg'):
        return alu('Add', 64, y, x)
    if w == 64 and kind in ('Add', 'Sub') and x[0] in ('arg', 'argx'):
        return ('argx', x[1])
    if w == 64 and kind in ('Add', 'Sub') and x[0] in ('fp', 'fpx'):
        return ('fpx', FRAME_LO)            # unknown offset: anywhere in the own frame
    if x[0] in ('arg', 'argx', 'top', 'fp', 'fpx') or y[0] in ('arg', 'argx', 'top', 'fp', 'fpx'):
        return mk_i(0, lim) if w == 32 else None
    lx, hx, ex = as_int(x)
    ly, hy, ey = as_int(y)
    if w == 32:
        if hx > lim:
            lx, hx = 0, lim
        if hy > lim:
            ly, hy = 0, lim
    r = None
    if kind == 'Add' and hx + hy <= lim:
        r = mk_i(lx + ly, hx + hy)
    elif kind == 'Sub' and lx >= hy:
        r = mk_i(lx - hy, hx - ly)
    elif kind == 'Mul' and hx * hy <= lim:
        r = mk_i(lx * ly, hx * hy)
    elif kind == 'And':
        r = mk_i(0, min(hx, hy))
    elif kind in ('Or', 'Xor'):
        m = max(hx, hy)
        r = mk_i(0, (1 << m.bit_length()) - 1)
        if kind == 'Or' and r is not None:
            r = mk_i(max(lx, ly), r[2] if r[0] == 'i' else r[1])
    elif kind == 'RSh' and ly == hy:
        r = mk_i(lx >> (ly & (w - 1)), hx >> (ly & (w - 1)))
    elif kind == 'RSh':
        r = mk_i(0, hx)
    elif kind == 'LSh' and ly == hy and (hx << (ly & (w - 1))) <= lim:
        r = mk_i(lx << (ly & (w - 1)), hx << (ly & (w - 1)))
    elif kind == 'UDiv' and ly >= 1:
        r = mk_i(lx // hy, hx // ly)
    elif kind == 'URem' and hy >= 1:
        r = mk_i(0, min(hx, hy - 1))
    if r is None and w == 32:
        r = mk_i(0, lim)
    return r


H = 1 << 63


def signed_set(op, c):
    """Unsigned intervals of the 64-bit values v with `v op c` (signed op, c unsigned 64-bit)."""
    neg = signed(c) < 0
    out = []
    if op == 'SLt':
        if neg:
            if c - 1 >= H:
                out.append((H, c - 1))
        else:
            if c > 0:
                out.append((0, c - 1))
            out.append((H, MASK))
    elif op == 'SLe':
        if neg:
            out.append((H, c))
        else:
            out += [(0, c), (H, MASK)]
    elif op == 'SGt':
        if neg:
            if c < MASK:
                out.append((c + 1, MASK))
            out.append((0, H - 1))
        else:
            if c < H - 1:
                out.append((c + 1, H - 1))
    elif op == 'SGe':
        if neg:
            out += [(c, MASK), (0, H - 1)]
        else:
            out.append((c, H - 1))
    return out


def refine_signed(v, kind, c, taken):
    op = kind if taken else {'SGt': 'SLe', 'SLe': 'SGt', 'SGe': 'SLt', 'SLt': 'SGe'}[kind]
    if v is not None and v[0] in ('fp', 'fpx', 'arg', 'argx', 'top'):
        return True, v if v[0] != 'top' else None
    lo, hi, ex = as_int(v) if v is not None else (0, MASK, frozenset())
    pieces = []
    for a, b in signed_set(op, c):
        a2, b2 = max(a, lo), min(b, hi)
        if a2 <= b2:
            pieces.append((a2, b2))
    if not pieces:
        return False, None
    r = mk_i(min(a for a, b in pieces), max(b for a, b in pieces), ex)
    if r is None:
        return False, None
    # values between the pieces are excluded only when they are niche values
    if len(pieces) == 2 and r[0] == 'i':
        (a1, b1), (a2, b2) = sorted(pieces)
        gap = frozenset(e for e in (0, H) if b1 < e < a2)
        r = mk_i(r[1], r[2], r[3] | gap) or r
    return True, r


def refine(v, kind, c, taken):
    """v under `v kind c` being `taken` (unsigned kinds, Eq/Ne). Returns (feasible, new value)."""
    if kind in ('SGt', 'SGe', 'SLt', 'SLe'):
        return refine_signed(v, kind, c, taken)
    op = kind if taken else {'Eq': 'Ne', 'Ne': 'Eq', 'UGt': 'ULe', 'ULe': 'UGt', 'UGe': 'ULt',
                             'ULt': 'UGe'}[kind]
    if v is None or v[0] in ('top', 'arg', 'argx'):
        if op == 'Eq':
            return True, K(c)
        if op == 'Ne':
            return True, norm(mk_i(0, MASK, frozenset({c})))
        if op == 'UGt':
            return (c < MASK), norm(mk_i(c + 1, MASK)) if c < MASK else None
        if op == 'UGe':
            return True, norm(mk_i(c, MASK))
        if op == 'ULt':
            return (c > 0), norm(mk_i(0, c - 1)) if c > 0 else None
        if op == 'ULe':
            return True, norm(mk_i(0, c))
        return True, v
    lo, hi, ex = as_int(v)
    if v[0] in ('fp', 'fpx'):
        if op == 'Eq' and not (lo <= c <= hi):
            return False, None
        return True, v
    if op == 'Eq':
        return (lo <= c <= hi and c not in ex), K(c)
    if op == 'Ne':
        if v[0] == 'k':
            return v[1] != c, v
        r = mk_i(lo, hi, ex | {c})
        return r is not None, r
    if op == 'UGt':
        r = mk_i(max(lo, c + 1), hi, ex) if c < MASK else None
    elif op == 'UGe':
        r = mk_i(max(lo, c), hi, ex)
    elif op == 'ULt':
        r = mk_i(lo, min(hi, c - 1), ex) if c > 0 else None
    else:
        r = mk_i(lo, min(hi, c), ex)
    return r is not None, r


# ---------------------------------------------------------------- program model
class Prog:
    def __init__(self, name):
        self.name = name
        self.im = im = entry.Image(name)
        cert = json.loads((M / 'relocated/out7' / (name + '.json')).read_text())
        self.reach = set()
        for a, b in cert['reachable_ranges']:
            self.reach.update(range(a, b))
        self.starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()) |
                             set(cert['released_slots']))
        self.hosts = entry.image.hosts
        self.noret = self.never_returning()
        self.summ = {}
        self.inprog = set()
        self.shapes = {}
        self.grow_used = set()
        self.grow_refused = set()

    def owner(self, pc):
        return self.starts[bisect.bisect_right(self.starts, pc) - 1]

    def end_of(self, f):
        i = bisect.bisect_right(self.starts, f)
        return self.starts[i] if i < len(self.starts) else len(self.im.ins)

    def host(self, pc):
        im = self.im
        if im.ins[pc][0] == 0x85 and pc not in im.calls:
            return self.hosts.get(im.ins[pc][4] & 0xffffffff)
        return None

    def never_returning(self):
        im = self.im
        noret = set()

        def may_return(f):
            seen, todo = set(), [f]
            while todo:
                pc = todo.pop()
                if pc in seen or pc not in im.starts:
                    continue
                seen.add(pc)
                op, d, s, off, imm = im.ins[pc]
                mn, kind, form, w, eff = im.op[op]
                if kind == 'Exit':
                    return True
                if kind == 'Call':
                    if pc in im.calls:
                        if im.calls[pc] in noret:
                            continue
                    elif self.hosts.get(imm & 0xffffffff) in (b'abort', b'sol_panic_'):
                        continue
                    todo.append(pc + 1)
                elif kind == 'Jump':
                    todo.append(pc + 1 + off)
                elif form in ('BranchImm', 'BranchReg'):
                    todo += [pc + 1 + off, pc + 1]
                else:
                    todo.append(pc + (2 if op == 0x18 else 1))
            return False
        changed = True
        fns = set(im.calls.values())
        while changed:
            changed = False
            for f in sorted(fns - noret):
                if not may_return(f):
                    noret.add(f)
                    changed = True
        return noret

    def shape(self, f):
        if f not in self.shapes:
            im = self.im
            h = hashlib.sha256()
            for p in range(f, self.end_of(f)):
                if p not in im.starts:
                    continue
                op, d, s, off, imm = im.ins[p]
                if op in (0x85, 0x18):
                    imm = 0
                h.update(struct.pack('<BBBhQ', op, d, s, off, imm & MASK))
            self.shapes[f] = h.hexdigest()
        return self.shapes[f]

    def lddw(self, pc):
        im = self.im
        return im.ins[pc][4] & 0xffffffff | ((im.ins[pc + 1][4] & 0xffffffff) << 32)

    def rd(self, a, n):
        for lo, hi, imm, data in self.im.regions:
            if lo <= a and a + n <= lo + len(data):
                return bytes(data[a - lo:a - lo + n])

    def summary(self, f, depth=0):
        if f in self.summ:
            return self.summ[f]
        if f in self.noret:
            return dict(args={}, wild=False, esc=set(), ret=None, noret=True)
        if f in self.inprog or depth > DEPTH_MAX or self.end_of(f) - f > SUMMARY_MAX:
            return None
        self.inprog.add(f)
        try:
            res = Walker(self, f, 'summary', depth).run()
        finally:
            self.inprog.discard(f)
        g = GROW.get(self.shape(f))
        if g is not None and res is not None:
            # premise V: the values a RawVec grow routine stores in the RawVec it is given. The
            # routine's own summary must show that it writes nothing else through r1 (no write
            # at an unknown offset, r1 does not escape); only the two values are assumed.
            ent = res['args'].get(1)
            cap, ptr = g['cap'], g['ptr']
            if ent != 'any' and 1 not in res['esc'] and set(ent or {}) <= {cap, ptr}:
                ent = dict(ent or {})
                for o, val in ((cap, mk_i(0, (1 << 63) - 1)), (ptr, mk_i(1, MASK))):
                    if o in ent:
                        ent[o] = (val, ent[o][1])
                res = dict(res)
                res['args'] = dict(res['args'])
                res['args'][1] = ent
                res['grow'] = True
                self.grow_used.add((f, self.shape(f)))
            else:
                self.grow_refused.add((f, self.shape(f)))
        self.summ[f] = res
        return res


class State:
    __slots__ = ('regs', 'cells', 'mirror', 'exposed', 'acells', 'wr', 'aesc')

    def __init__(self, regs, cells, mirror, exposed, acells=None, wr=frozenset(), aesc=frozenset()):
        self.regs = regs          # 11 values (None = unknown)
        self.cells = cells        # own frame offset -> value (8-byte cells)
        self.mirror = mirror      # reg -> own frame offset it holds unchanged
        self.exposed = exposed    # lowest own frame offset others may reach, or None
        self.acells = acells if acells is not None else {}   # (arg, off) -> value (summary mode)
        self.wr = wr              # (arg, off) written on this path (summary mode)
        self.aesc = aesc          # arguments escaped on this path (summary mode)

    def copy(self):
        return State(list(self.regs), dict(self.cells), dict(self.mirror), self.exposed,
                     dict(self.acells), self.wr, self.aesc)

    def key(self):
        return (tuple(self.regs), tuple(sorted(self.cells.items())), tuple(sorted(self.mirror.items())),
                self.exposed, tuple(sorted(self.acells.items())), tuple(sorted(self.wr)), tuple(sorted(self.aesc)))


def lost(x, j):
    """The frame offset / argument whose pointer the join result j no longer tracks."""
    if x is None:
        return None, None
    if x[0] in ('fp', 'fpx') and (j is None or j[0] not in ('fp', 'fpx')):
        return ('fp', x[1]), None
    if x[0] in ('arg', 'argx') and (j is None or j[0] not in ('arg', 'argx') or j[1] != x[1]):
        return None, x[1]
    return None, None


def join_state(a, b, w=False):
    jf = widen if w else join
    exp, aesc = [], set()

    def jn(x, y):
        j = None if (x is None or y is None) else jf(x, y)
        for z in (x, y):
            f_, a_ = lost(z, j)
            if f_:
                exp.append(f_[1])
            if a_:
                aesc.add(a_)
        return j
    regs = [jn(x, y) for x, y in zip(a.regs, b.regs)]
    cells = {}
    for k in a.cells.keys() | b.cells.keys():
        j = jn(a.cells.get(k), b.cells.get(k))
        if j is not None:
            cells[k] = j
    acells = {}
    for k in a.acells.keys() | b.acells.keys():
        j = jn(a.acells.get(k), b.acells.get(k))
        if j is not None:
            acells[k] = j
    mirror = {r: o for r, o in a.mirror.items() if b.mirror.get(r) == o}
    lows = [x for x in (a.exposed, b.exposed) if x is not None] + exp
    ex = min(lows) if lows else None
    return State(regs, cells, mirror, ex, acells, a.wr & b.wr, a.aesc | b.aesc | aesc)


class Walker:
    def __init__(self, prog, f, mode, depth=0):
        self.p = prog
        self.f = f
        self.end = prog.end_of(f)
        self.mode = mode
        self.depth = depth
        self.before = {}
        self.visits = collections.Counter()
        self.anyw = set()          # args written at unknown offsets (summary)
        self.maycells = collections.defaultdict(lambda: None)   # (arg, off) -> joined value written
        self.maykeys = set()
        self.wild = False
        self.esc = set()
        self.exits = []            # (wr, acells, r0)
        self.unknown = False
        self.ext_entries = set()

    def val(self, st, r):
        v = st.regs[r]
        return v if v is not None else TOP

    def run(self):
        im = self.p.im
        regs = [None] * 11
        if self.mode == 'summary':
            for a in range(1, 6):
                regs[a] = ('arg', a, 0)
        regs[10] = ('fp', 0)
        work = [(self.f, State(regs, {}, {}, None))]
        if self.mode != 'summary':
            # jumps into the body from code outside it: entries with nothing known
            for q in range(self.f + 1, self.end):
                if q not in im.starts:
                    continue
                for pr in im.pred.get(q, []):
                    if not (self.f <= pr < self.end):
                        r0 = [None] * 11
                        r0[10] = ('fp', 0)
                        work.append((q, State(r0, {}, {}, None)))
                        self.ext_entries.add(q)
        steps = 0
        while work:
            pc, st = work.pop()
            if not (self.f <= pc < self.end) or pc not in im.starts:
                self.unknown = True
                continue
            old = self.before.get(pc)
            if old is not None:
                self.visits[pc] += 1
                st = join_state(old, st, w=self.visits[pc] > WIDEN_AFTER)
                if st.key() == old.key():
                    continue
            self.before[pc] = st
            steps += 1
            if steps > STEP_MAX:
                self.unknown = True
                break
            for n, s2 in self.step(pc, st.copy()):
                work.append((n, s2))
        if self.mode != 'summary':
            return self
        if self.unknown:
            return None
        if not self.exits:
            return dict(args={}, wild=self.wild, esc=set(self.esc), ret=None, noret=True)
        must = frozenset.intersection(*[e[0] for e in self.exits])
        args = collections.defaultdict(dict)
        for (a, o) in self.maykeys:
            if a in self.anyw:
                continue
            v = self.maycells[(a, o)]
            if (a, o) in must:
                # value at exit on every path
                vals = [e[1].get((a, o)) for e in self.exits]
                v2 = vals[0]
                for x in vals[1:]:
                    v2 = join(v2, x) if v2 is not None and x is not None else None
                args[a][o] = (v2, True)
            else:
                args[a][o] = (v, False)
        out = {a: dict(cs) for a, cs in args.items()}
        for a in self.anyw:
            out[a] = 'any'
        r0 = None
        for e in self.exits:
            r0 = e[2] if r0 is None and e is self.exits[0] else (join(r0, e[2]) if r0 is not None and e[2] is not None else None)
        return dict(args=out, wild=self.wild, esc=set(self.esc), ret=r0, noret=False)

    # ---------------------------------------------------------- memory effects
    def expose(self, st, off):
        st.exposed = off if st.exposed is None else min(st.exposed, off)

    def _forget(self, st, keep):
        """Drop the cells keep() rejects; a frame pointer held in a dropped cell may still be in
        memory, untracked: it is exposed."""
        cells = {}
        for k, v in st.cells.items():
            if keep(k):
                cells[k] = v
            elif v[0] in ('fp', 'fpx'):
                self.expose(st, v[1])
        st.cells = cells
        st.mirror = {r: o for r, o in st.mirror.items() if keep(o)}

    def clear_from(self, st, lo):
        self._forget(st, lambda k: k + 8 <= lo)

    def kill_cells(self, st, a, n):
        self._forget(st, lambda k: k + 8 <= a or a + n <= k)

    def arg_write(self, st, a, o, n, v, state_v=0):
        """Summary mode: a write of n bytes at arg a + o storing value v (8-byte only); the cell
        then holds state_v (default: v). A callee's may-write stores v but leaves join(old, v)."""
        for k in list(st.acells):
            if k[0] == a and not (k[1] + 8 <= o or o + n <= k[1]):
                del st.acells[k]
        keys = set()
        lo = o - (o % 8)
        for k in range(lo, o + n, 8):
            keys.add(k)
        exact = n == 8 and o % 8 == 0
        for k in keys:
            key = (a, k)
            self.maykeys.add(key)
            val = v if (exact and k == o) else None
            self.maycells[key] = val if key not in self.maycells_set() else (
                join(self.maycells[key], val) if self.maycells[key] is not None and val is not None else None)
            self._seen.add(key)
        sv = v if state_v == 0 else state_v
        if exact and sv is not None:
            st.acells[(a, o)] = sv
        if exact and state_v == 0:
            st.wr = st.wr | {(a, o)}
        # partial writes leave the cell partly old: not a must-write of a known value
        if not exact:
            st.wr = st.wr - {(a, k) for k in keys}

    def maycells_set(self):
        if not hasattr(self, '_seen'):
            self._seen = set()
        return self._seen

    def wild_write(self, st):
        """A write through a pointer that is neither own frame nor a tracked argument."""
        if self.mode == 'summary':
            self.wild = True
            for k in list(st.acells):
                if k[0] in st.aesc:
                    del st.acells[k]
        if st.exposed is not None:
            self.clear_from(st, st.exposed)

    def store(self, st, base, off, n, v):
        if v is not None and v[0] in ('fp', 'fpx') and base[0] != 'fp':
            self.expose(st, v[1])
        if v is not None and v[0] in ('arg', 'argx') and self.mode == 'summary':
            if not (base[0] == 'fp'):
                self.esc.add(v[1])
                st.aesc = st.aesc | {v[1]}
        if base[0] == 'fp':
            a = base[1] + off
            self.kill_cells(st, a, n)
            if n == 8 and v is not None and not is_top(v):
                st.cells[a] = v
            return
        if base[0] == 'fpx':
            self.clear_from(st, base[1])
            return
        if self.mode == 'summary' and base[0] == 'arg':
            self.arg_write(st, base[1], base[2] + off, n, v if n == 8 else None)
            return
        if base[0] in ('k', 'i') or base[0] == 'top':
            lo_, hi_, _ = as_int(base) if base[0] != 'top' else (0, MASK, None)
            if base[0] == 'k' and FP_LO <= (base[1] + off) & MASK <= FP_HI:
                st.cells = {}
                st.mirror = {}
                if self.mode == 'summary':
                    self.wild = True
                    st.acells = {}
                return
        if self.mode == 'summary' and base[0] == 'argx':
            self.anyw.add(base[1])
            for k in list(st.acells):
                if k[0] == base[1]:
                    del st.acells[k]
            return
        self.wild_write(st)

    def frame_reach(self, st, regs_idx):
        direct = {}
        for r in regs_idx:
            v = st.regs[r]
            if v is not None and v[0] in ('fp', 'fpx'):
                direct[r] = v
        seen = set(v[1] for v in direct.values())
        todo = list(seen)
        while todo:
            lo = todo.pop()
            for k, v in st.cells.items():
                if k >= lo and v[0] in ('fp', 'fpx') and v[1] not in seen:
                    seen.add(v[1])
                    todo.append(v[1])
        indirect = seen - {v[1] for v in direct.values() if v[0] == 'fp'}
        return direct, seen, indirect

    def call(self, pc, st, callee):
        sm = self.p.summary(callee, self.depth + 1) if callee is not None else None
        direct, seen, indirect = self.frame_reach(st, range(1, 6))
        # ---- summary bookkeeping for the function being summarised
        if self.mode == 'summary':
            for r in range(1, 6):
                v = st.regs[r]
                if v is None or v[0] not in ('arg', 'argx'):
                    continue
                a = v[1]
                if sm is None:
                    self.anyw.add(a)
                    self.esc.add(a)
                    st.aesc = st.aesc | {a}
                    for k in list(st.acells):
                        if k[0] == a:
                            del st.acells[k]
                    continue
                if r in sm['esc']:
                    self.esc.add(a)
                    st.aesc = st.aesc | {a}
                ent = sm['args'].get(r)
                if not ent:
                    continue
                if ent == 'any' or v[0] == 'argx':
                    self.anyw.add(a)
                    for k in list(st.acells):
                        if k[0] == a:
                            del st.acells[k]
                    continue
                for o, (x, must) in ent.items():
                    k = v[2] + o
                    old = st.acells.get((a, k))
                    if must:
                        self.arg_write(st, a, k, 8, x)
                    else:
                        was = (a, k) in st.wr
                        self.arg_write(st, a, k, 8, x,
                                       state_v=join(old, x) if old is not None and x is not None else None)
                        # a may-write keeps an earlier must-write on this path a must-write
                        if was:
                            st.wr = st.wr | {(a, k)}
            if sm is None or sm['wild']:
                self.wild = True
                for k in list(st.acells):
                    if k[0] in st.aesc:
                        del st.acells[k]
            # an argument the callee writes through, holding a pointer this function loaded from
            # memory (not an argument, not the own frame): those writes are wild for us
            for r in range(1, 6):
                v = st.regs[r]
                if v is not None and v[0] in ('k', 'fp', 'fpx', 'arg', 'argx'):
                    continue
                if sm is None or sm['args'].get(r):
                    self.wild = True
                    for k in list(st.acells):
                        if k[0] in st.aesc:
                            del st.acells[k]
        # ---- own frame
        if sm is not None:
            for r in range(1, 6):
                v = st.regs[r]
                if not sm['args'].get(r):
                    continue
                if v is not None and v[0] == 'k' and FP_LO <= v[1] <= FP_HI + 0x1000:
                    self.clear_from(st, FRAME_LO)          # an absolute stack address
                elif v is None or v[0] in ('i', 'top'):
                    if st.exposed is not None:             # an unknown pointer: may reach exposed cells
                        self.clear_from(st, st.exposed)
        if sm is None:
            lows = list(seen)
            if st.exposed is not None:
                lows.append(st.exposed)
            if lows:
                self.clear_from(st, min(lows))
                self.expose(st, min(lows))
        else:
            if sm['wild']:
                lows = list(indirect)
                for r, v in direct.items():
                    if r in sm['esc'] or v[0] == 'fpx':
                        lows.append(v[1])
                if st.exposed is not None:
                    lows.append(st.exposed)
                if lows:
                    self.clear_from(st, min(lows))
            writes = collections.defaultdict(list)
            for r, v in direct.items():
                if r in sm['esc']:
                    self.expose(st, v[1])
                ent = sm['args'].get(r)
                if not ent:
                    continue
                if ent == 'any' or v[0] == 'fpx':
                    self.clear_from(st, v[1])
                    continue
                for o, (x, must) in ent.items():
                    writes[v[1] + o].append((x, must))
            for a, ws in sorted(writes.items()):
                old = st.cells.get(a)
                self.kill_cells(st, a, 8)
                if len(ws) == 1 and ws[0][1]:
                    nv = ws[0][0]
                else:
                    nv = old
                    for x, must in ws:
                        nv = join(nv, x) if nv is not None and x is not None else None
                    if any(m for _, m in ws) and len(ws) > 1:
                        # several must-writes: the last one wins, order unknown: join them
                        nv2 = None
                        first = True
                        for x, must in ws:
                            nv2 = x if first else (join(nv2, x) if nv2 is not None and x is not None else None)
                            first = False
                        if all(m for _, m in ws):
                            nv = nv2
                if nv is not None and nv[0] in ('k', 'i', 'fp', 'fpx'):
                    st.cells[a] = nv
                elif nv is not None:
                    self.drop_ptr(st, nv, None)
            # pointers into the own frame that the callee can load from memory it was given:
            # it writes through them only as wild writes (handled above)
        ret = sm['ret'] if sm is not None else None
        for r in range(0, 6):
            st.regs[r] = None
            st.mirror.pop(r, None)
        if ret is not None and ret[0] in ('k', 'i'):
            st.regs[0] = ret

    def syscall(self, pc, st, name):
        r1, r2, r3, r4 = st.regs[1], st.regs[2], st.regs[3], st.regs[4]
        n = r3[1] if r3 is not None and r3[0] == 'k' else None
        if name in LOGS:
            pass
        elif name in (b'sol_memcpy_', b'sol_memmove_', b'sol_memset_'):
            if name != b'sol_memset_' and r2 is not None and r2[0] in ('fp', 'fpx') and not (r1 is not None and r1[0] == 'fp'):
                self.expose(st, r2[1])
            if r1 is not None and r1[0] == 'fp' and n is not None:
                a = r1[1]
                srcvals = {}
                if name != b'sol_memset_' and r2 is not None and r2[0] == 'fp' and n % 8 == 0:
                    srcvals = {k - r2[1]: v for k, v in st.cells.items() if r2[1] <= k and k + 8 <= r2[1] + n}
                self.kill_cells(st, a, n)
                if name == b'sol_memset_' and r2 is not None and r2[0] == 'k':
                    for k in range(a, a + n - 7, 8):
                        st.cells[k] = K((r2[1] & 0xff) * 0x0101010101010101)
                for o, v in srcvals.items():
                    st.cells[a + o] = v
            elif r1 is not None and r1[0] in ('fp', 'fpx'):
                self.clear_from(st, r1[1])
            elif self.mode == 'summary' and r1 is not None and r1[0] == 'arg' and n is not None:
                srcvals = {}
                if name != b'sol_memset_' and r2 is not None and r2[0] == 'fp' and n % 8 == 0 and r1[2] % 8 == 0:
                    srcvals = {k - r2[1]: v for k, v in st.cells.items() if r2[1] <= k and k + 8 <= r2[1] + n}
                for k in range(0, n - (n % 8), 8):
                    self.arg_write(st, r1[1], r1[2] + k, 8, srcvals.get(k))
                if n % 8:
                    self.arg_write(st, r1[1], r1[2] + n - (n % 8), n % 8, None)
            elif self.mode == 'summary' and r1 is not None and r1[0] in ('arg', 'argx'):
                self.anyw.add(r1[1])
                for k in list(st.acells):
                    if k[0] == r1[1]:
                        del st.acells[k]
            else:
                self.wild_write(st)
        elif name == b'sol_memcmp_':
            if r4 is not None and r4[0] == 'fp':
                self.kill_cells(st, r4[1], 4)
            elif r4 is not None and r4[0] == 'fpx':
                self.clear_from(st, r4[1])
            elif self.mode == 'summary' and r4 is not None and r4[0] == 'arg':
                self.arg_write(st, r4[1], r4[2], 4, None)
            elif self.mode == 'summary' and r4 is not None and r4[0] == 'argx':
                self.anyw.add(r4[1])
            else:
                self.wild_write(st)
        else:
            direct, seen, indirect = self.frame_reach(st, range(1, 6))
            if seen:
                self.clear_from(st, min(seen))
            if self.mode == 'summary':
                for r in range(1, 6):
                    v = st.regs[r]
                    if v is not None and v[0] in ('arg', 'argx'):
                        self.anyw.add(v[1])
            self.wild_write(st)
        for r in range(0, 6):
            st.regs[r] = None
            st.mirror.pop(r, None)

    # ---------------------------------------------------------- one instruction
    def step(self, pc, st):
        p = self.p
        im = p.im
        op, d, s, off, imm = im.ins[pc]
        mn, kind, form, w, eff = im.op[op]
        nxt = pc + (2 if op == 0x18 else 1)
        if kind == 'Exit':
            if self.mode == 'summary':
                self.exits.append((st.wr, dict(st.acells), st.regs[0]))
            return []
        if kind == 'Jump':
            return [(pc + 1 + off, st)]
        if form in ('BranchImm', 'BranchReg'):
            x = self.val(st, d)
            y = K(sx(imm)) if form == 'BranchImm' else self.val(st, s)
            out = []
            for taken, tgt in ((True, pc + 1 + off), (False, pc + 1)):
                s2 = st.copy() if taken else st
                ok = True
                if kind in ('Eq', 'Ne', 'UGt', 'UGe', 'ULt', 'ULe', 'SGt', 'SGe', 'SLt', 'SLe'):
                    if y[0] == 'k':
                        # an argument compared other than with 0 is used as an integer: refine
                        # it, and stop tracking it as a pointer (it escapes tracking)
                        as_int_arg = x[0] in ('arg', 'argx') and not (kind in ('Eq', 'Ne') and y[1] == 0)
                        ok, nv = refine(None if (x[0] == 'top' or as_int_arg) else x, kind, y[1], taken)
                        if ok and (x[0] not in ('fp', 'fpx', 'arg', 'argx') or as_int_arg):
                            if as_int_arg:
                                self.drop_ptr(s2, x, nv)
                            s2.regs[d] = norm(nv)
                            if d in s2.mirror and nv is not None and nv[0] in ('k', 'i'):
                                s2.cells[s2.mirror[d]] = nv
                    elif x[0] == 'k' and form == 'BranchReg':
                        flip = {'Eq': 'Eq', 'Ne': 'Ne', 'UGt': 'ULt', 'UGe': 'ULe', 'ULt': 'UGt', 'ULe': 'UGe',
                                'SGt': 'SLt', 'SGe': 'SLe', 'SLt': 'SGt', 'SLe': 'SGe'}[kind]
                        as_int_arg = y[0] in ('arg', 'argx') and not (kind in ('Eq', 'Ne') and x[1] == 0)
                        ok, nv = refine(None if (y[0] == 'top' or as_int_arg) else y, flip, x[1], taken)
                        if ok and (y[0] not in ('fp', 'fpx', 'arg', 'argx') or as_int_arg):
                            if as_int_arg:
                                self.drop_ptr(s2, y, nv)
                            s2.regs[s] = norm(nv)
                            if s in s2.mirror and nv is not None and nv[0] in ('k', 'i'):
                                s2.cells[s2.mirror[s]] = nv
                    elif x[0] == 'fp' and y[0] == 'fp' and kind in ('Eq', 'Ne'):
                        same = x[1] == y[1]
                        ok = (same == taken) if kind == 'Eq' else (same != taken)
                elif kind == 'Set' and x[0] == 'k' and y[0] == 'k':
                    ok = bool(x[1] & y[1]) == taken
                if ok:
                    out.append((tgt, s2))
            return out
        if kind == 'Call':
            if pc in im.calls:
                t = im.calls[pc]
                if t in p.noret:
                    return []
                self.call(pc, st, t)
            else:
                name = p.host(pc)
                if name in (b'abort', b'sol_panic_'):
                    return []
                self.syscall(pc, st, name)
            return [(nxt, st)]
        if kind == 'CallX':
            self.call(pc, st, None)
            return [(nxt, st)]
        if kind == 'Store':
            base = self.val(st, d)
            n = WIDTH[w]
            if form == 'StoreImm':
                v = K(sx(imm)) if n == 8 else None
            else:
                v = st.regs[s] if n == 8 else None
                if s == 10:
                    v = ('fp', 0)
            self.store(st, base, off, n, v)
            return [(nxt, st)]
        if kind == 'Load':
            base = self.val(st, s)
            n = WIDTH[w]
            v = None
            if base[0] == 'fp' and n == 8:
                v = st.cells.get(base[1] + off)
            elif base[0] == 'arg' and n == 8 and self.mode == 'summary':
                v = st.acells.get((base[1], base[2] + off))
            if n < 8:
                v = mk_i(0, (1 << (8 * n)) - 1)
            if d != 10:
                st.regs[d] = v
                st.mirror.pop(d, None)
                if base[0] == 'fp' and n == 8:
                    st.mirror[d] = base[1] + off
            return [(nxt, st)]
        if op == 0x18:
            st.regs[d] = K(p.lddw(pc))
            st.mirror.pop(d, None)
            return [(nxt, st)]
        if kind == 'Mov':
            if form == 'DstImm':
                v = K(sx(imm)) if w == 64 else K(imm & 0xffffffff)
            else:
                v = self.val(st, s) if s != 10 else ('fp', 0)
                if w == 32:
                    v0 = v
                    v = K(v[1] & 0xffffffff) if v[0] == 'k' else (
                        mk_i(0, min(v[2], 0xffffffff)) if v[0] == 'i' else mk_i(0, 0xffffffff))
                    self.drop_ptr(st, v0, v)
            st.regs[d] = norm(v)
            st.mirror.pop(d, None)
            if form == 'DstSrc' and w == 64 and s in st.mirror:
                st.mirror[d] = st.mirror[s]
            return [(nxt, st)]
        if kind in ('Add', 'Sub', 'Mul', 'UDiv', 'URem', 'Or', 'And', 'Xor', 'LSh', 'RSh', 'ARSh'):
            x = self.val(st, d)
            if form == 'DstImm':
                y = K(sx(imm)) if w == 64 else K(imm & 0xffffffff)
            else:
                y = self.val(st, s) if s != 10 else ('fp', 0)
            r = norm(alu(kind, w, x, y))
            for z in (x, y):
                self.drop_ptr(st, z, r)
            st.regs[d] = r
            st.mirror.pop(d, None)
            return [(nxt, st)]
        if kind == 'Neg':
            x = self.val(st, d)
            self.drop_ptr(st, x, None)
            st.regs[d] = K(-x[1] & ((1 << w) - 1)) if x[0] == 'k' else (mk_i(0, 0xffffffff) if w == 32 else None)
            st.mirror.pop(d, None)
            return [(nxt, st)]
        if d != 10:
            self.drop_ptr(st, st.regs[d], None)
            st.regs[d] = None
            st.mirror.pop(d, None)
        return [(nxt, st)]

    def drop_ptr(self, st, z, r):
        """An operation turned pointer z into r: if r no longer tracks it, it escapes tracking."""
        f_, a_ = lost(z, r)
        if f_:
            self.expose(st, f_[1])
        if a_ is not None and self.mode == 'summary':
            self.esc.add(a_)
            st.aesc = st.aesc | {a_}


# ---------------------------------------------------------------- arms and guards
def find_arms(p):
    """[(arm block start, unwrap call pc)]: blocks passing the unwrap message to a direct call."""
    im = p.im
    out = []
    for pc in im.starts:
        if im.ins[pc][0] != 0x18 or im.ins[pc][1] != 1:
            continue
        if p.rd(p.lddw(pc), len(UNWRAP_MSG)) != UNWRAP_MSG:
            continue
        q = pc + 2
        for _ in range(12):
            if q not in im.starts:
                break
            o = im.ins[q]
            k = im.op[o[0]]
            if o[0] == 0x85 and q in im.calls:
                out.append((im.block(q), q))
                break
            if k[1] in ('Exit', 'Jump', 'Call', 'CallX') or k[2] in ('BranchImm', 'BranchReg') or o[1] == 1:
                break
            q += 2 if o[0] == 0x18 else 1
    return out


def guards_into(p, B):
    """(guard pc, N, compared reg) for conditional edges into block B on the 'equal to N' side."""
    im = p.im
    out = []
    for q in im.pred.get(B, []):
        if q not in im.starts:
            continue
        op, d, s, off, imm = im.ins[q]
        mn, kind, form, w, eff = im.op[op]
        if form not in ('BranchImm', 'BranchReg') or kind not in ('Eq', 'Ne'):
            continue
        taken_to_B, fall_to_B = q + 1 + off == B, q + 1 == B
        if taken_to_B == fall_to_B:
            continue
        if not ((kind == 'Eq' and taken_to_B) or (kind == 'Ne' and fall_to_B)):
            continue
        if form == 'BranchImm':
            out.append((q, sx(imm), d))
            continue
        N = None
        blk = im.block(q)
        r = q - 1
        while r >= blk:
            if r in im.starts:
                o2 = im.ins[r]
                k2 = im.op[o2[0]]
                if k2[1] in ('Call', 'CallX'):
                    break
                if o2[1] == s and k2[1] not in ('Store',) and k2[2] not in ('BranchImm', 'BranchReg'):
                    if o2[0] == 0x18:
                        N = p.lddw(r)
                    elif o2[0] == 0xb7:
                        N = sx(o2[4])
                    break
            r -= 1
        if N is not None:
            out.append((q, N, d))
    return out


def analyse(name):
    p = Prog(name)
    cands = []
    for B, call in find_arms(p):
        if call not in p.reach:
            continue
        for q, N, r in guards_into(p, B):
            if q in p.reach:
                cands.append((B, call, q, N, r))
    dead, proven, refused = set(), [], []
    walkers = {}
    for B, call, q, N, r in cands:
        f = p.owner(q)
        if f not in walkers:
            walkers[f] = Walker(p, f, 'guard').run()
        wk = walkers[f]
        if wk.unknown:
            refused.append(dict(arm=B, call=call, guard=q, N=hex(N), reg=r, value='analysis of f%d incomplete' % f))
            continue
        st = wk.before.get(q)
        if st is None:
            refused.append(dict(arm=B, call=call, guard=q, N=hex(N), reg=r, value='guard not reached by the analysis'))
            continue
        v = st.regs[r]
        if excludes(v, N):
            proven.append(dict(arm=B, call=call, guard=q, N=hex(N), reg=r, value=str(v)))
            dead.add((q, B))
        else:
            refused.append(dict(arm=B, call=call, guard=q, N=hex(N), reg=r, value=str(v),
                                killers=killers(p, wk, st.mirror.get(r), N)))
    return p, dict(candidates=len(cands), proven=proven, refused=refused, dead_edges=sorted(dead)), walkers


def killers(p, wk, cell, N):
    """Diagnostics: instructions after which the frame cell stops excluding N."""
    if cell is None:
        return []
    im = p.im
    out = []
    for pc, st in sorted(wk.before.items()):
        if not excludes(st.cells.get(cell), N):
            continue
        for n in im.after.get(pc, []):
            s2 = wk.before.get(n)
            if s2 is not None and not excludes(s2.cells.get(cell), N) and n not in wk.ext_entries:
                r = im.render(pc)
                out.append((pc, r[1], im.calls.get(pc), p.end_of(im.calls[pc]) - im.calls[pc] if pc in im.calls else None))
    return out[:6]


def contains(v, x, r10):
    if v is None or v[0] in ('top', 'arg', 'argx', 'fpx'):
        return True
    if v[0] == 'k':
        return x == v[1]
    if v[0] == 'i':
        return v[1] <= x <= v[2] and x not in v[3]
    if v[0] == 'fp':
        return x == (r10 + v[1]) & MASK
    return True


def validate(name, p, res, walkers, ledger):
    from ipcp_ms import traces_for
    import reclose_up
    from rangedead import known_targets
    im = p.im
    dead = set(map(tuple, res['dead_edges']))
    gpcs = collections.defaultdict(list)
    for x in res['proven']:
        gpcs[x['guard']].append(x)
    executed_edges, executed_slots = set(), set()
    bad_vals, nrows, vrows, vbad = [], 0, 0, []
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            pc = struct.unpack_from('<Q', data, o + 88)[0]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
            prev = pc
            f = p.owner(pc)
            if f in walkers:
                st = walkers[f].before.get(pc)
                regs = struct.unpack_from('<11Q', data, o)
                vrows += 1
                if st is None:
                    vbad.append((pc, 'executed row the analysis does not reach'))
                else:
                    for r in range(11):
                        v = st.regs[r]
                        if v is not None and not contains(v, regs[r], regs[10]):
                            vbad.append((pc, r, hex(regs[r]), str(v)))
                if pc in gpcs:
                    nrows += 1
    badedges = sorted(e for e in dead if e in executed_edges)
    if badedges:
        return dict(skipped='a trace takes an edge judged dead', edges=badedges[:10])
    if vbad:
        return dict(skipped='a traced register value lies outside the computed one', rows=vbad[:12],
                    checked_rows=vrows)
    other = set()
    for d_ in ('rangedead', 'fmtguard', 'builderalt', 'utf8dead', 'iocustom', 'iokind', 'tuplecomma', 'vtup',
               'backiter', 'fmtguard-g', 'builderalt-g'):
        fp_ = M / 'relocated/out7' / d_ / (name + '.json')
        if fp_.exists():
            j = json.loads(fp_.read_text())
            if not j.get('skipped'):
                de = j.get('dead_edges', [])
                if isinstance(de, list):
                    other |= {tuple(e) for e in de if isinstance(e, (list, tuple)) and len(e) == 2}
    R0 = reclose_up.closure(name, frozenset(other))
    R1 = reclose_up.closure(name, frozenset(other | dead))
    exec_missing = sorted(q for q in executed_slots if q in im.starts and q not in R1)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'result_niche_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(excluded=excluded, bound=len(bound), other_dead_edges=len(other), traced_guard_rows=nrows,
                checked_rows=vrows, reached_before=len(R0), reached_after=len(R1))


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = Path(os.environ.get('ND_OUT', str(M / 'relocated/out7/nichedead')))
    outd.mkdir(parents=True, exist_ok=True)
    for n in sys.argv[1:]:
        p, res, walkers = analyse(n)
        if res['dead_edges'] and os.environ.get('ND_NOVALIDATE') != '1':
            res.update(validate(n, p, res, walkers, ledger))
        elif not res['dead_edges']:
            res['skipped'] = 'no guard proven'
        res['grow_functions'] = sorted(p.grow_used)
        res['grow_refused'] = sorted(p.grow_refused)
        res['code_sha256'] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
        res['grow_shapes_sha256'] = hashlib.sha256(_gs.read_bytes()).hexdigest() if _gs.exists() else None
        (outd / (n + '.json')).write_text(json.dumps(res, indent=1, default=str) + '\n')
        print(n, res.get('skipped') or ('excluded %d of %d bound-only;' % (len(res['excluded']), res['bound'])
                                        if 'excluded' in res else 'not validated;'),
              'candidates %d proven %d refused %d' % (res['candidates'], len(res['proven']), len(res['refused'])),
              flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
