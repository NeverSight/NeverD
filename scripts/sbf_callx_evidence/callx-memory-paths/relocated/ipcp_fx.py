"""ipcp_ms.py with resolved CALLX edges and pointer-carrying argument views.

Differences from ipcp_ms.py:
- an argument view (ARGMEM) also carries pointers into the caller frame an
  argument points into, so a callee can follow Arguments -> args array ->
  function pointer within the caller's frame;
- a CALLX whose target is a constant set of code addresses calls exactly
  those functions: their summaries apply and they get arguments and views;
- other CALLX fall back by premise: a target loaded at offset 24, 32 or 40
  from an unknown base is a method of that vtable slot (premise of
  slot_bounds.py); anything else may be any released code address;
- a released function is analysed only when a reached CALLX may call it, and
  with unknown arguments only when a fallback may call it;
- a load narrower than a known constant cell reads its bytes.
Unchanged otherwise. Description of ipcp_ms.py follows.

Value-set propagation with interprocedural memory summaries (sound under
the relocated closure's premises; extends ipcp_vs.py).

ipcp_vs.py forgets every stack slot at every call. Most remaining sites sit
behind a branch on a value the preceding call wrote through an out-pointer
(Rust's Result written into the caller's frame) or returned in r0. Here each
function gets a summary, computed to a fixpoint over the call graph:

- writes through each pointer argument at fixed offsets, with the value sets
  written, split into must-writes (on every returning path) and may-writes;
- writes through an argument at an unknown offset, through an unknown pointer
  ("top"), or to an absolute stack address / outside the own frame ("abs");
- which arguments escape (stored to memory other than an own-frame spill,
  passed where they escape, returned) and which of r0, r6-r9 the function
  reads before writing them;
- the return value set, and whether any exit is reachable at all.

At a direct call the caller applies the summary to the cells its arguments
point at (strong update for must-writes, join for may-writes). A top write
clears the caller's slots only if the caller's frame is exposed: some pointer
into it was passed where it escapes, to a CALLX, in a register the callee reads
before writing, or stored outside the own frame. An abs write clears all.
Every value carries its pointer provenance through joins and arithmetic
(own frame, argument k, absolute stack constant, other constant, arbitrary),
so a widened or joined pointer still exposes what it may point at. A CALLX is
an unknown callee: top write, arguments and r0-r9 exposed. Syscalls write only
through their pointer arguments (memcpy/memset/memcmp by range, others
unbounded); logging syscalls write nothing. v3 programs keep the ipcp_vs rule
(every call clears all slots).

Branch pruning and edge refinement are as in ipcp_vs.py. Writes
relocated/<out>/<name> (default ipcp-ms.json) in the same format, plus
executed_not_reached (every executed slot must be reached), unreached_edges
(every executed transition must be an edge the analysis followed) and
value_violations (at every traced row, each register the analysis holds as
a constant set must hold a member of it)."""
import collections, glob, json, os, struct, sys
from pathlib import Path

E = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(E))
cwd = os.getcwd()
os.chdir(E)
import entry  # noqa: E402
os.chdir(cwd)
MASK = (1 << 64) - 1
INPUT = 0x400000000
FRAME = 4096
NOARG = object()
K = int(os.environ.get('VSP_K', '8'))
WIDEN = int(os.environ.get('VSP_WIDEN', '1000'))
CAP = int(os.environ.get('VSP_CAP', '400'))
# Without frame discipline (premise P3), a write at an unknown offset from a
# frame-derived pointer may reach any frame: treat it as an absolute stack write.
STRICT = os.environ.get('VSP_STRICT') == '1'
# Argument memory: a callee entered only by direct calls starts with the
# caller cells its pointer arguments point at that every reached call site
# knows (joined), kept until anything may have overwritten them.
ARGMEM = os.environ.get('VSP_ARGMEM') == '1'
LOGS = {b'sol_log_', b'sol_log_64_', b'sol_log_compute_units_', b'sol_log_pubkey', b'sol_log_data'}
RANGED = {b'sol_memcpy_': (1, 3), b'sol_memmove_': (1, 3), b'sol_memset_': (1, 3)}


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
    if w == 32:
        r = sx32(r) if kind in ('Add', 'Sub', 'Mul') else r
    return r


def cond1(kind, w, a, b):
    m = (1 << w) - 1
    x, y = a & m, b & m
    sx = x - (1 << w) if x >> (w - 1) else x
    sy = y - (1 << w) if y >> (w - 1) else y
    return {'Eq': x == y, 'Ne': x != y, 'UGt': x > y, 'UGe': x >= y, 'ULt': x < y, 'ULe': x <= y,
            'SGt': sx > sy, 'SGe': sx >= sy, 'SLt': sx < sy, 'SLe': sx <= sy, 'Set': (x & y) != 0}[kind]


# Values: None (unknown, may be any pointer), frozenset (constants),
# ('fp', o) own frame + o, ('arg', k, o) argument k + o, ('p', tags) an
# unknown value whose pointer provenance is tags: 'fp', k (1..5), 'abs'
# (stack-region constant), 'const' (other constant), 'top' (arbitrary).

def S(x):
    return isinstance(x, frozenset)


def canon(v):
    if S(v):
        return ('S',) + tuple(sorted(v))
    if isinstance(v, tuple) and v[0] == 'p':
        return ('p',) + tuple(sorted(map(str, v[1])))
    return v


def stackish(v):
    return (v & MASK) >> 32 == 2


def prov(x):
    if x is None:
        return frozenset(['top'])
    if S(x):
        return frozenset(['abs']) if any(stackish(v) for v in x) else frozenset(['const'])
    if x[0] == 'fp':
        return frozenset(['fp'])
    if x[0] == 'arg':
        return frozenset([x[1]])
    return x[1]


def from_prov(tags):
    tags = frozenset(tags)
    return None if tags <= frozenset(['top']) else ('p', tags)


def is_slot_tag(t):
    return isinstance(t, tuple) and t[0] == 'slot'


INERT = frozenset(['top', 'const', 'abs', 'ptr'])


def fs(it):
    out = frozenset(v & MASK for v in it)
    return out if len(out) <= K else from_prov(['const'])


def join(a, b):
    if a == b:
        return a
    if S(a) and S(b):
        u = a | b
        if len(u) <= K:
            return u
    return from_prov(prov(a) | prov(b))


def widen(v):
    return None if v is None else from_prov(prov(v))


def lift(kind, w, a, b):
    if not S(a) or (b is not NOARG and not S(b)):
        tags = prov(a) | (prov(b) if b is not NOARG else frozenset())
        if w != 64:
            return None
        return from_prov(tags | {'top'})
    out = set()
    for x in a:
        for y in ([None] if b is NOARG else b):
            r = alu1(kind, w, x, y)
            if r is None:
                return from_prov(prov(a) | {'top'})
            out.add(r)
            if len(out) > K:
                return from_prov(['const', 'top'])
    return frozenset(out)


def join_map(s, t, must=True):
    out = {}
    for k, v in s.items():
        if k in t:
            j = join(v, t[k])
            if j is not None:
                out[k] = j
    return out


def join_state(s, t):
    return ([join(x, y) for x, y in zip(s[0], t[0])], join_map(s[1], t[1]), join_map(s[2], t[2]))


def overl(k, a, n):
    return k[0] < a + n and a < k[0] + k[1]


class Summary:
    __slots__ = ('may', 'must', 'argx', 'ranges', 'top', 'abs', 'esc', 'reads', 'ret', 'returns')

    def __init__(self):
        self.may, self.must, self.argx, self.ranges = {}, {}, set(), set()
        self.top = self.abs = False
        self.esc, self.reads = set(), set()
        self.ret, self.returns = frozenset(), False      # optimistic start

    def key(self):
        return (tuple(sorted((k, canon(v)) for k, v in self.may.items())),
                tuple(sorted((k, canon(v)) for k, v in self.must.items())),
                tuple(sorted(self.argx)), tuple(sorted(self.ranges)), self.top, self.abs,
                tuple(sorted(self.esc)), tuple(sorted(self.reads)), canon(self.ret), self.returns)


class MS:
    def __init__(self, name, released):
        self.im = im = entry.Image(name)
        self.precise = im.v != 3
        self.released = released
        self.final = {}
        self.blocks = set(im.blocks)
        self.summ = {}
        self.users = collections.defaultdict(set)
        self.flags = {}
        self.argmem = {}
        self.state_at = {}
        self.callx_targets = collections.defaultdict(set)
        self.callx_fallback = set()
        self.unknown_entry = set()
        self.new_unknown = set()
        self.vtables = self.find_vtables()
        self.reads_cache = {}
        rel_reads = set()
        for f in released:
            rel_reads |= self.reads_before_def(f)
        self.callx_reads = rel_reads

    def reads_before_def(self, f):
        """Registers among r0, r6-r9 some path from f reads before writing."""
        if f in self.reads_cache:
            return self.reads_cache[f]
        im = self.im
        out, seen = set(), {}
        todo = [(f, frozenset())]
        while todo:
            pc, defined = todo.pop()
            if pc not in im.starts:
                continue
            old = seen.get(pc)
            if old is not None and old <= defined:
                continue
            defined = defined if old is None else (old & defined)
            seen[pc] = defined
            op, d, s, off, imm = im.ins[pc]
            name, kind, form, w, eff = im.op[op]
            used = set()
            if kind == 'Load':
                used.add(s)
            elif kind == 'Store':
                used.add(d)
                if form != 'StoreImm':
                    used.add(s)
            elif form in ('BranchImm', 'BranchReg'):
                used.add(d)
                if form == 'BranchReg':
                    used.add(s)
            elif kind == 'Exit':
                used.add(0)
            elif kind == 'CallX':
                used.add(d if im.v == 3 else (imm & 0xf))
            elif kind in ('Call',):
                pass
            elif op != 0x18 and kind != 'Jump':
                if form == 'DstSrc':
                    used.add(s)
                if kind != 'Mov':
                    used.add(d)
            for r in used:
                if r in (0, 6, 7, 8, 9) and r not in defined:
                    out.add(r)
            nd = set(defined)
            if kind in ('Call', 'CallX'):
                nd.add(0)
            elif kind not in ('Store', 'Jump', 'Exit') and form not in ('BranchImm', 'BranchReg'):
                nd.add(d)
            nd = frozenset(nd)
            if kind == 'Exit':
                continue
            if kind == 'Jump':
                todo.append((pc + 1 + off, nd))
            elif form in ('BranchImm', 'BranchReg'):
                todo.append((pc + 1 + off, nd))
                todo.append((pc + 1, nd))
            else:
                todo.append((pc + (2 if op == 0x18 else 1), nd))
        self.reads_cache[f] = out
        return out

    def read_image(self, addrs, n):
        out = set()
        for a in addrs:
            v = self.im.ro(a & MASK, n)
            if v is None:
                return None
            out.add(v)
        return frozenset(out) if len(out) <= K else from_prov(['const'])

    def find_vtables(self):
        im = self.im
        words = []
        N, base = len(im.ins), im.base
        for lo, hi, immutable, data in im.regions:
            for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
                a = lo + o
                if not (base <= a < base + 8 * N):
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

    def resolve(self, t):
        """Code slots a CALLX target value names exactly, or None."""
        if not S(t) or not t:
            return None
        out = []
        for v in t:
            sl = self.im.slot(v)
            if sl is None:
                return None
            out.append(sl)
        return sorted(set(out))

    def fallback(self, t):
        """Targets of a CALLX whose value is unknown."""
        tags = prov(t) if t is not None else frozenset(['top'])
        slots_k = {x[1] for x in tags if is_slot_tag(x)}
        if slots_k and tags <= (frozenset(['ptr']) | {('slot', k) for k in slots_k}):
            out = set()
            for b, ms in self.vtables.items():
                for k in slots_k:
                    if k < len(ms) and ms[k] is not None and ms[k] in self.released:
                        out.add(ms[k])
            return out
        return set(self.released)

    def get(self, f):
        s = self.summ.get(f)
        if s is None:
            s = self.summ[f] = Summary()
            s.reads = self.reads_before_def(f)
        return s

    def analyze(self, f, args, argmem=None):
        im = self.im
        regs0 = [None] * 11
        regs0[10] = ('fp', 0)
        if f == im.entry:
            regs0[1] = frozenset([INPUT])
        else:
            for k in range(1, 6):
                a = args[k - 1]
                regs0[k] = a if S(a) else ('arg', k, 0)
        cur = Summary()
        cur.reads = self.reads_before_def(f)
        cur.returns = False
        exposed_prev, spill_fp_prev, spill_args_prev = self.flags.get(f, (False, False, frozenset()))
        exposed = [False]
        spilled = set()
        pc0 = {}
        if ARGMEM and argmem and f != im.entry:
            pc0 = {key: v for key, v in argmem.items() if isinstance(regs0[key[0]], tuple)}
        state_in = {f: (regs0, {}, pc0)}
        work = [f]
        calls, exit_pcells, exit_rets = [], [], []
        visits = collections.Counter()
        precise = self.precise

        def expose(tags):
            for t in tags:
                if t == 'fp':
                    exposed[0] = True
                elif isinstance(t, int):
                    cur.esc.add(t)

        def write_unknown(base, slots, pcells):
            """A write of unknown extent through base."""
            tags = prov(base)
            if 'fp' in tags:
                slots.clear()
                if STRICT:
                    cur.abs = True
                    pcells.clear()
            for t in tags:
                if isinstance(t, int):
                    cur.argx.add(t)
            if tags & {'const', 'top', 'abs', 'ptr'} or any(isinstance(t, int) for t in tags):
                pcells.clear()
            if 'abs' in tags:
                cur.abs = True
                slots.clear()
            if tags & {'top', 'ptr'}:
                cur.top = True
                if exposed_prev or spill_fp_prev or not precise:
                    slots.clear()
                cur.argx.update(spill_args_prev)

        def write_cell(base, off, n, val, slots, pcells, must=True, may_val=None):
            """Write n bytes at base+off. must: definitely written (strong)."""
            if isinstance(base, tuple) and base[0] == 'fp':
                a = base[1] + off
                if not (-FRAME <= a and a + n <= 0):
                    cur.abs = True
                    slots.clear()
                    pcells.clear()
                    return
                old = slots.get((a, n))
                for k in [k for k in slots if overl(k, a, n)]:
                    del slots[k]
                v = val if must else (join(old, may_val) if old is not None else None)
                if v is not None:
                    slots[(a, n)] = v
                return
            if isinstance(base, tuple) and base[0] == 'arg':
                k, a = base[1], base[2] + off
                cur.may[(k, a, n)] = join(cur.may[(k, a, n)], val if must else may_val) if (k, a, n) in cur.may \
                    else (val if must else may_val)
                old = pcells.get((k, a, n))
                for key in [key for key in pcells if key[0] != k or overl(key[1:], a, n)]:
                    del pcells[key]
                v = val if must else (join(old, may_val) if old is not None else None)
                if v is not None:
                    pcells[(k, a, n)] = v
                return
            if S(base):
                if any(stackish(b + off) for b in base):
                    cur.abs = True
                    slots.clear()
                pcells.clear()
                return
            write_unknown(base, slots, pcells)

        def mapv(v, regs):
            """A value from a callee summary, seen by this caller after the call."""
            if v is None or S(v):
                return v
            if v[0] == 'fp':
                return None                     # the callee's frame is gone
            if v[0] == 'arg':
                b = regs[v[1]]
                if isinstance(b, tuple) and b[0] == 'fp':
                    return ('fp', b[1] + v[2])
                if isinstance(b, tuple) and b[0] == 'arg':
                    return ('arg', b[1], b[2] + v[2])
                if S(b):
                    return fs(x + v[2] for x in b)
                return from_prov(prov(b))
            tags = set()
            for t in v[1]:
                if t == 'fp':
                    tags.add('top')
                elif isinstance(t, int):
                    tags |= prov(regs[t])
                else:
                    tags.add(t)
            return from_prov(tags)

        def write_range(base, lo, hi, slots, pcells):
            if isinstance(base, tuple) and base[0] == 'fp':
                a, b = base[1] + lo, base[1] + hi
                if not (-FRAME <= a and b <= 0):
                    cur.abs = True
                    slots.clear()
                    pcells.clear()
                    return
                for k in [k for k in slots if overl(k, a, b - a)]:
                    del slots[k]
                return
            if isinstance(base, tuple) and base[0] == 'arg':
                k = base[1]
                cur.ranges.add((k, base[2] + lo, base[2] + hi))
                for key in [key for key in pcells if key[0] != k or overl(key[1:], base[2] + lo, hi - lo)]:
                    del pcells[key]
                return
            if S(base):
                if any(stackish(b + lo) or stackish(b + hi - 1) for b in base):
                    cur.abs = True
                    slots.clear()
                pcells.clear()
                return
            write_unknown(base, slots, pcells)

        def subcell(cells, k, a0, n):
            """A narrower read inside a known constant cell."""
            for (key, v) in cells.items():
                if k is None:
                    ca, cn = key
                else:
                    if key[0] != k:
                        continue
                    ca, cn = key[1], key[2]
                if ca <= a0 and a0 + n <= ca + cn and cn > n and S(v):
                    sh = (a0 - ca) * 8
                    m = (1 << (8 * n)) - 1
                    return fs((x >> sh) & m for x in v)
            return None

        def make_view(regs, slots, pcells):
            view = {}
            for k in range(1, 6):
                b = regs[k]
                if isinstance(b, tuple) and b[0] == 'fp':
                    for (a, n), v in slots.items():
                        if S(v):
                            view[(k, a - b[1], n)] = v
                        elif isinstance(v, tuple) and v[0] == 'fp' and n == 8:
                            view[(k, a - b[1], n)] = ('arg', k, v[1] - b[1])
                elif isinstance(b, tuple) and b[0] == 'arg':
                    for (j, a, n), v in pcells.items():
                        if j == b[1]:
                            if S(v):
                                view[(k, a - b[2], n)] = v
                            elif isinstance(v, tuple) and v[0] == 'arg' and v[1] == j and n == 8:
                                view[(k, a - b[2], n)] = ('arg', k, v[2] - b[2])
            return view

        def do_call(callee, pc, regs, slots, pcells):
            """Apply a call to callee at pc in place; returns (r0, returns)."""
            view = make_view(regs, slots, pcells) if ARGMEM else {}
            calls.append((pc, callee, [x if S(x) else None for x in regs[1:6]], view))
            g = self.get(callee)
            self.users[callee].add(f)
            if not precise:
                slots.clear()
                pcells.clear()
                cur.top = True
            else:
                if g.abs:
                    cur.abs = True
                    slots.clear()
                    pcells.clear()
                if g.top:
                    cur.top = True
                    passed = any('fp' in prov(regs[r]) for r in [1, 2, 3, 4, 5] + sorted(g.reads))
                    if exposed_prev or (passed and spill_fp_prev):
                        slots.clear()
                    if passed:
                        cur.argx.update(spill_args_prev)
                    pcells.clear()
                at_call = list(regs)
                targets = []
                for key in g.may:
                    k, o, n = key
                    b = at_call[k]
                    if isinstance(b, tuple) and b[0] in ('fp', 'arg'):
                        targets.append((b[0], b[1] if b[0] == 'arg' else None,
                                        (b[2] if b[0] == 'arg' else b[1]) + o, n, k))
                shared = set()
                for i, x in enumerate(targets):
                    for y in targets[i + 1:]:
                        if x[0] == y[0] and x[1] == y[1] and x[4] != y[4] and overl((x[2], x[3]), y[2], y[3]):
                            shared.add(x[4])
                            shared.add(y[4])
                for key, v in sorted(g.may.items()):
                    k, o, n = key
                    if key in g.must and k not in shared:
                        write_cell(at_call[k], o, n, mapv(g.must[key], at_call), slots, pcells, must=True)
                    else:
                        write_cell(at_call[k], o, n, None, slots, pcells, must=False,
                                   may_val=mapv(v, at_call))
                for k in sorted(g.argx):
                    write_unknown(from_prov(prov(at_call[k])) if not S(at_call[k]) else at_call[k],
                                  slots, pcells)
                if STRICT and any(r in g.argx for r in range(1, 6) if 'fp' in prov(at_call[r])):
                    cur.abs = True
                    slots.clear()
                    pcells.clear()
                for (k, lo, hi) in sorted(g.ranges):
                    write_range(at_call[k], lo, hi, slots, pcells)
                for k in g.esc:
                    expose(prov(at_call[k]) - {'top', 'const', 'abs'})
                for r in g.reads:
                    expose(prov(at_call[r]) - {'top', 'const', 'abs'})
            return (g.ret if S(g.ret) else None), g.returns

        reached, edges, decided, st_at = set(), set(), {}, {}
        while work:
            pc = work.pop()
            regs, slots, pcells = state_in[pc]
            regs, slots, pcells = list(regs), dict(slots), dict(pcells)
            while True:
                if pc not in im.starts:
                    break
                reached.add(pc)
                rec = st_at.get(pc)
                snap = [x if S(x) else None for x in regs]
                st_at[pc] = snap if rec is None else [join(x, y) if S(x) and S(y) else None
                                                     for x, y in zip(rec, snap)]
                op, d, s, off, imm = im.ins[pc]
                name, kind, form, w, eff = im.op[op]
                nxt = pc + (2 if op == 0x18 else 1)
                succs, refine = None, {}
                if op == 0x18:
                    regs[d] = frozenset([((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)])
                elif kind == 'Load':
                    base, n = regs[s], w // 8
                    if isinstance(base, tuple) and base[0] == 'fp':
                        a0 = base[1] + off
                        regs[d] = slots.get((a0, n))
                        if regs[d] is None:
                            regs[d] = subcell(slots, None, a0, n)
                    elif isinstance(base, tuple) and base[0] == 'arg':
                        a0 = base[2] + off
                        regs[d] = pcells.get((base[1], a0, n))
                        if regs[d] is None:
                            regs[d] = subcell(pcells, base[1], a0, n)
                    elif S(base):
                        regs[d] = self.read_image([b + off for b in base], n)
                    elif n == 8 and off in (24, 32, 40) and 'fp' not in prov(base) \
                            and not any(isinstance(t, int) for t in prov(base)):
                        # premise of slot_bounds.py: an 8-byte load at these offsets that
                        # feeds a CALLX reads a vtable method slot
                        regs[d] = ('p', frozenset(['ptr', ('slot', off // 8)]))
                    else:
                        regs[d] = None
                    if n < 8 and not S(regs[d]):
                        regs[d] = None
                elif kind == 'Store':
                    base, n = regs[d], w // 8
                    if form == 'StoreImm':
                        val = frozenset([sx32(imm) & ((1 << w) - 1)])
                    else:
                        val = regs[s]
                        vt = frozenset(t for t in prov(val) - INERT if not is_slot_tag(t))
                        if vt:
                            if isinstance(base, tuple) and base[0] == 'fp' and -FRAME <= base[1] + off \
                                    and base[1] + off + n <= 0:
                                spilled.update(vt)
                            else:
                                expose(vt)
                        if S(val):
                            val = frozenset(v & ((1 << w) - 1) for v in val)
                        elif n < 8:
                            val = None
                    write_cell(base, off, n, val, slots, pcells)
                elif form in ('BranchImm', 'BranchReg'):
                    a = regs[d]
                    b = regs[s] if form == 'BranchReg' else frozenset([sx32(imm)])
                    taken, fall = pc + 1 + off, pc + 1
                    if taken == fall:
                        succs = [fall]          # both outcomes continue at the same slot: no fact
                    elif S(a) and S(b) and len(a) * len(b) <= 64:
                        outs = {cond1(kind, w, x, y) for x in a for y in b}
                        succs = [taken] if outs == {True} else [fall] if outs == {False} else [taken, fall]
                        if len(succs) == 1:
                            decided.setdefault(pc, set()).add((tuple(sorted(a)), tuple(sorted(b)), succs[0]))
                        if len(b) == 1 and len(succs) == 2:
                            (y,) = tuple(b)
                            refine[taken] = (d, fs(x for x in a if cond1(kind, w, x, y)))
                            refine[fall] = (d, fs(x for x in a if not cond1(kind, w, x, y)))
                    else:
                        succs = [taken, fall]
                        if w == 64 and kind in ('Eq', 'Ne') and not S(a) and S(b) and len(b) == 1:
                            refine[taken if kind == 'Eq' else fall] = (d, b)
                elif kind == 'Jump':
                    succs = [pc + 1 + off]
                elif kind == 'Exit':
                    r0 = regs[0]
                    expose(prov(r0) - {'top', 'const', 'abs', 'fp'})
                    exit_rets.append(r0 if S(r0) else None)
                    exit_pcells.append(dict(pcells))
                    succs = []
                elif kind in ('Call', 'CallX'):
                    ret = None
                    if kind == 'Call' and pc in im.calls and im.calls[pc] != im.entry:
                        ret, ok = do_call(im.calls[pc], pc, regs, slots, pcells)
                        if not ok:
                            succs = []
                    elif kind == 'Call' and pc not in im.calls:
                        nm = entry.image.hosts.get(imm & 0xffffffff)
                        if nm in (b'abort', b'sol_panic_'):
                            succs = []
                        elif nm in LOGS:
                            pass
                        elif not precise:
                            slots.clear()
                            pcells.clear()
                            cur.top = True
                        elif nm in RANGED:
                            dst, ln = RANGED[nm]
                            L = regs[ln]
                            if S(L) and max(L) <= FRAME * 4:
                                write_range(regs[dst], 0, max(L) if max(L) else 0, slots, pcells)
                            else:
                                write_unknown(from_prov(prov(regs[dst])), slots, pcells)
                        elif nm == b'sol_memcmp_':
                            write_range(regs[4], 0, 4, slots, pcells)
                        else:
                            for k in range(1, 6):
                                v = regs[k]
                                if S(v):
                                    write_range(v, 0, 1 << 20, slots, pcells)
                                else:
                                    write_unknown(from_prov(prov(v)), slots, pcells)
                    elif kind == 'CallX' and self.resolve(regs[d if im.v == 3 else (imm & 0xf)]):
                        targets = self.resolve(regs[d if im.v == 3 else (imm & 0xf)])
                        self.callx_targets[pc] |= set(targets)
                        outs = []
                        for g_ in targets:
                            s2, p2 = (slots, pcells) if len(targets) == 1 else (dict(slots), dict(pcells))
                            r_, ok_ = do_call(g_, pc, regs, s2, p2)
                            outs.append((s2, p2, r_, ok_))
                        live = [o for o in outs if o[3]]
                        if not live:
                            succs = []
                        elif len(targets) > 1:
                            s_acc, p_acc, r_acc = live[0][0], live[0][1], live[0][2]
                            for s2, p2, r_, _ in live[1:]:
                                s_acc, p_acc, r_acc = join_map(s_acc, s2), join_map(p_acc, p2), join(r_acc, r_)
                            slots.clear()
                            slots.update(s_acc)
                            pcells.clear()
                            pcells.update(p_acc)
                            ret = r_acc
                        else:
                            ret = live[0][2]
                    else:
                        # CALLX that does not resolve, or a call to the program entry: unknown callee
                        if kind == 'CallX':
                            fb = self.fallback(regs[d if im.v == 3 else (imm & 0xf)])
                            self.callx_targets[pc] |= fb
                            self.callx_fallback.add(pc)
                            new = fb - self.unknown_entry
                            if new:
                                self.unknown_entry |= new
                                self.new_unknown |= new
                        cur.top = True
                        passed = any('fp' in prov(regs[r]) for r in list(range(1, 6)) + sorted(self.callx_reads))
                        for r in list(range(1, 6)) + sorted(self.callx_reads):
                            expose(prov(regs[r]) - {'top', 'const', 'abs'})
                        if exposed_prev or (passed and spill_fp_prev) or not precise:
                            slots.clear()
                        if passed:
                            cur.argx.update(spill_args_prev)
                        pcells.clear()
                    for k in range(0, 6):
                        regs[k] = None
                    regs[0] = ret
                else:
                    a = regs[d]
                    if kind == 'Mov':
                        b = regs[s] if form == 'DstSrc' else frozenset([sx32(imm)])
                        if w == 64:
                            regs[d] = b
                        elif S(b):
                            regs[d] = fs(x & 0xffffffff for x in b)
                        else:
                            regs[d] = None
                    elif kind in ('Add', 'Sub') and w == 64 and isinstance(a, tuple) and a[0] in ('fp', 'arg') \
                            and form == 'DstImm':
                        delta = s64(sx32(imm))
                        delta = delta if kind == 'Add' else -delta
                        regs[d] = ('fp', a[1] + delta) if a[0] == 'fp' else ('arg', a[1], a[2] + delta)
                    elif kind in ('EndianLE', 'EndianBE'):
                        if S(a):
                            m = (1 << imm) - 1
                            regs[d] = fs((x & m) if kind == 'EndianLE' else
                                         int.from_bytes((x & m).to_bytes(imm // 8, 'little'), 'big') for x in a)
                        else:
                            regs[d] = None
                    elif form in ('DstSrc', 'DstImm', 'Dst'):
                        b = regs[s] if form == 'DstSrc' else (frozenset([sx32(imm)]) if form == 'DstImm' else NOARG)
                        regs[d] = lift(kind, w, a, b)
                    else:
                        regs[d] = None
                regs[10] = ('fp', 0)
                if succs is None:
                    succs = [nxt]
                if len(succs) == 1 and succs[0] in im.starts and succs[0] not in self.blocks:
                    edges.add((pc, succs[0]))
                    pc = succs[0]
                    continue
                for v in succs:
                    r2 = regs
                    if v in refine:
                        r2 = list(regs)
                        reg, val = refine[v]
                        if S(val) and not val:
                            continue
                        if S(val):
                            r2[reg] = val
                    edges.add((pc, v))
                    old = state_in.get(v)
                    new_state = (list(r2), dict(slots), dict(pcells))
                    if old is None:
                        state_in[v] = new_state
                        work.append(v)
                    else:
                        new = join_state(old, new_state)
                        visits[v] += 1
                        if visits[v] > WIDEN:
                            new = ([widen(x) for x in new[0][:10]] + [('fp', 0)], {}, {})
                        if new != old:
                            state_in[v] = new
                            work.append(v)
                break
        if exposed[0]:
            for t in spilled:
                if isinstance(t, int):
                    cur.esc.add(t)
        cur.returns = bool(exit_rets)
        if exit_rets:
            r = exit_rets[0]
            for x in exit_rets[1:]:
                r = join(r, x)
            cur.ret = r
            m = exit_pcells[0]
            for p in exit_pcells[1:]:
                m = join_map(m, p)
            cur.must = {k: v for k, v in m.items() if k in cur.may}
        else:
            cur.ret = frozenset()
        self.final[f] = (reached, edges, decided, st_at)
        flags = (exposed[0] or exposed_prev, ('fp' in spilled) or spill_fp_prev,
                 frozenset(t for t in spilled if isinstance(t, int)) | spill_args_prev)
        return calls, cur, flags

    def run(self):
        im = self.im
        pending = [im.entry]
        args = {im.entry: [None] * 5}
        done = {}
        rounds = 0
        self.count = collections.Counter()
        while pending:
            rounds += 1
            f = pending.pop()
            a = args.get(f)
            ka = (tuple(canon(x) for x in a), tuple(sorted((k2, canon(v)) for k2, v in (self.argmem.get(f) or {}).items())))
            if a is None or done.get(f) == ka:
                continue
            done[f] = ka
            self.count[f] += 1
            if self.count[f] > CAP:
                raise RuntimeError('no fixpoint for %d within %d analyses' % (f, CAP))
            calls, summ, flags = self.analyze(f, a, self.argmem.get(f))
            if flags != self.flags.get(f, (False, False, frozenset())):
                self.flags[f] = flags
                done.pop(f, None)
                pending.append(f)
            old = self.summ.get(f)
            if old is None or old.key() != summ.key():
                self.summ[f] = summ
                for u in self.users[f]:
                    done.pop(u, None)
                    pending.append(u)
            if self.new_unknown:
                for g_ in sorted(self.new_unknown):
                    if args.get(g_) != [None] * 5 or self.argmem.get(g_):
                        args[g_] = [None] * 5
                        self.argmem[g_] = {}
                        done.pop(g_, None)
                        pending.append(g_)
                self.new_unknown = set()
            for pc, callee, cargs, view in calls:
                if callee == im.entry:
                    continue
                if callee in self.unknown_entry:
                    continue
                old = args.get(callee)
                new = cargs if old is None else [join(x, y) if S(x) and S(y) else None for x, y in zip(old, cargs)]
                changed = old is None or [canon(x) for x in new] != [canon(x) for x in old]
                if ARGMEM:
                    om = self.argmem.get(callee)
                    nm = dict(view) if om is None else {key: join(v, view[key]) for key, v in om.items()
                                                       if key in view and S(join(v, view[key]))}
                    if om is None or {k2: canon(v) for k2, v in nm.items()} != {k2: canon(v) for k2, v in om.items()}:
                        self.argmem[callee] = nm
                        changed = True
                if changed:
                    args[callee] = new
                    done.pop(callee, None)
                    pending.append(callee)
        self.rounds = rounds
        self.reached, self.edges, self.decided, self.state_at = set(), set(), {}, {}
        for f, (r, e, dcd, st) in self.final.items():
            self.reached |= r
            self.edges |= e
            for pc, x in dcd.items():
                self.decided.setdefault(pc, set()).update(x)
            for pc, snap in st.items():
                old = self.state_at.get(pc)
                self.state_at[pc] = snap if old is None else [join(x, y) if S(x) and S(y) else None
                                                              for x, y in zip(old, snap)]
        return self.reached


def traces_for(name, X, M):
    programs = {}
    for line in open(X / 'programs.tsv'):
        n, so, pid, loader, sha = line.rstrip('\n').split('\t')
        programs[n] = pid
    out = []
    pats = [str(X / 'out' / name / '**' / '*.regs'), str(M / 'traces' / name / '*.regs'),
            str(X / 'concolic' / '**' / name / '**' / '*.regs'), str(X / 'mainnet' / '**' / name / '**' / '*.regs')]
    seen = set()
    for pat in pats:
        for path in glob.glob(pat, recursive=True):
            if path in seen:
                continue
            seen.add(path)
            idp = path[:-5] + '.program_id'
            if os.path.exists(idp) and open(idp).read().strip() == programs[name]:
                out.append(path)
    return out


if __name__ == '__main__':
    out = Path(sys.argv[1]).resolve()
    dest_name = sys.argv[2] if len(sys.argv) > 2 else 'ipcp-ms.json'
    only = set(sys.argv[3:])
    X = E.parent / 'callx-synthetic-exec'
    rows = [json.loads(l) for l in open(E / 'final/confirmed.jsonl')]
    open_by = collections.defaultdict(list)
    for r in rows:
        if r['disposition'] in ('relocated_closure_target_bound', 'relocated_closure_constant_unreachable'):
            open_by[r['sample']].append(r['slot'])
    report, total = {}, collections.Counter()
    for name in sorted(open_by):
        if only and name not in only:
            continue
        cert = json.loads((out / (name + '.json')).read_text())
        a = MS(name, set(cert['released_slots']))
        try:
            reached = a.run()
        except RuntimeError as e:
            report[name] = dict(open=len(open_by[name]), excluded=[], error=str(e))
            print(name, 'error', e, flush=True)
            continue
        excluded = sorted(s for s in open_by[name] if s not in reached)
        why = {}
        for site in excluded:
            seen, todo, edges = {site}, [site], []
            while todo and len(seen) < 20000:
                u = todo.pop()
                for p in a.im.pred.get(u, ()):
                    if p in reached:
                        edges.append(dict(branch=p, toward=u, decided=sorted([list(map(list, x[:2])) + [x[2]]
                                                                             for x in a.decided.get(p, ())])))
                    elif p not in seen:
                        seen.add(p)
                        todo.append(p)
            why[str(site)] = dict(pruned_edges=edges[:12], unreached_region=len(seen))
        executed = set()
        for path in glob.glob(str(X / 'out' / name / '**' / 'covered.bin'), recursive=True):
            executed.update(i for i, b in enumerate(Path(path).read_bytes()) if b)
        missed = sorted(p for p in executed if p in a.im.starts and p not in reached)[:20]
        bad_edges, bad_values, rows_checked = set(), [], 0
        call_sites_by_ret = collections.defaultdict(set)
        for tr in traces_for(name, X, E):
            data = Path(tr).read_bytes()
            prev = None
            stack = []
            for o in range(0, len(data) - 95, 96):
                row = struct.unpack_from('<12Q', data, o)
                pc = row[11]
                rows_checked += 1
                st = a.state_at.get(pc)
                if st is not None:
                    for r, v in enumerate(st[:10]):
                        if S(v) and row[r] not in v:
                            if len(bad_values) < 20:
                                bad_values.append(dict(trace=Path(tr).name, pc=pc, reg=r, value=row[r], allowed=sorted(v)))
                if pc not in a.reached:
                    pass
                if prev is not None:
                    ppc = prev
                    op = a.im.ins[ppc][0] if ppc in a.im.starts else None
                    kind = a.im.op[op][1] if op is not None else None
                    if kind == 'CallX' or (kind == 'Call' and ppc in a.im.calls):
                        stack.append(ppc)
                    elif kind == 'Call':
                        if (ppc, pc) not in a.edges:
                            bad_edges.add((ppc, pc))
                    elif kind == 'Exit':
                        if stack:
                            c = stack.pop()
                            if (c, pc) not in a.edges and c in a.reached:
                                nn = c + 1
                                if (c, nn) not in a.edges:
                                    bad_edges.add((c, nn))
                    elif op is not None:
                        if (ppc, pc) not in a.edges:
                            bad_edges.add((ppc, pc))
                prev = pc
        report[name] = dict(open=len(open_by[name]), excluded=excluded, why=why, executed=len(executed),
                            executed_not_reached=missed, unreached_edges=sorted(bad_edges)[:20],
                            unreached_edge_count=len(bad_edges), value_violations=bad_values,
                            trace_rows=rows_checked, rounds=a.rounds)
        total['open'] += len(open_by[name])
        total['excluded'] += len(excluded)
        total['programs_with_violation'] += bool(missed or bad_edges or bad_values)
        total['trace_rows'] += rows_checked
        print(name, len(open_by[name]), len(excluded), 'missed', len(missed), 'edges', len(bad_edges),
              'values', len(bad_values), 'rows', rows_checked, 'rounds', a.rounds, flush=True)
    dest = out / dest_name
    dest.write_text(json.dumps(dict(totals=dict(total), domain='value sets of at most %d constants with memory summaries' % K,
                                    programs=report), indent=1) + '\n')
    print(json.dumps(dict(total)))
