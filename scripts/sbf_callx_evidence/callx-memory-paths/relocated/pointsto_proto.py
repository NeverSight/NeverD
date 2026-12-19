"""Prototype: whole-program points-to bounds for CALLX targets (estimate only).

Atoms of an abstract value:
  ('c', slot)        a code address
  ('r', addr)        an exact address in immutable image data
  ('R', base)        somewhere in the image-data object that starts at base
  ('o', obj, off)    a pointer into an abstract object; off None = unknown
Objects: ('frame', F) per function, 'heap', 'input', 'stack'. A value without
atoms is a scalar. Image-data objects begin at referenced addresses (LDDW
immediates and data words) and end at the next one; pointer arithmetic from
one stays inside it (an extra premise, like the vtable one). Registers are
flow-sensitive per function and shared by all its invocations; memory is one
flow-insensitive weak-update map; scalar constants are tracked to size copies.
"""
import bisect, collections, json, os, struct, sys, time
from pathlib import Path
M = Path(__file__).resolve().parents[1]
OUT = Path(sys.argv[1]).resolve() if __name__ == '__main__' else None
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
hosts = entry.image.hosts
NEVER = {b'abort', b'sol_panic_'}
STACK, HEAP, INPUT = 0x200000000, 0x300000000, 0x400000000
REGION = 0x100000000
WIDEN_AFTER = 3
E = frozenset()


class Analysis:
    def __init__(self, name):
        self.name = name
        im = self.im = entry.Image(name)
        self.ins, self.starts, self.base, self.N = im.ins, im.starts, im.base, len(im.ins)
        self.v3 = im.v == 3
        self.ro = {}
        refs = set()
        for lo, hi, immutable, data in im.regions:
            for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
                a = lo + o
                if not (self.base <= a < self.base + 8 * self.N):
                    self.ro[a] = w = struct.unpack_from('<Q', data, o)[0]
                    refs.add(w)
        self.ro_lo = min(self.ro) if self.ro else 0
        self.ro_hi = max(self.ro) + 8 if self.ro else 0
        for pc in self.starts:
            if self.ins[pc][0] == 0x18:
                refs.add(self.lddw(pc))
        self.refs = sorted(r for r in refs if self.ro_lo <= r < self.ro_hi)
        self.mem = collections.defaultdict(lambda: E)
        self.mem_any = collections.defaultdict(lambda: E)
        self.mem_by_obj = collections.defaultdict(set)
        self.anywhere = E
        self.entry_state = {}
        self.returns = collections.defaultdict(lambda: E)
        self.callers = collections.defaultdict(set)     # function -> functions that call it
        self.callx = collections.defaultdict(set)
        self.lost = set()
        self.unknown = collections.Counter()
        self.version = 0
        self.ro_object_cache = {}
        self.readers = collections.defaultdict(set)    # object -> functions that load it
        self.dirty = set()
        self.current = None
        self.every_cache = (None, None)

    def lddw(self, pc):
        return ((self.ins[pc + 1][4] & 0xffffffff) << 32) | (self.ins[pc][4] & 0xffffffff)

    # ---- values ----------------------------------------------------------
    def classify(self, v):
        s = self.im.slot(v)
        if s is not None:
            return frozenset({('c', s)})
        if self.ro_lo <= v < self.ro_hi:
            return frozenset({('r', v)})
        if STACK <= v < STACK + REGION:
            return frozenset({('o', 'stack', None)})
        if HEAP <= v < HEAP + REGION:
            return frozenset({('o', 'heap', v - HEAP)})
        if INPUT <= v < INPUT + REGION:
            return frozenset({('o', 'input', None)})
        return E

    def ro_object(self, addr):
        k = bisect.bisect_right(self.refs, addr) - 1
        return self.refs[k] if k >= 0 else self.ro_lo

    def shift(self, atoms, delta):
        if delta == 0:
            return atoms
        out = set()
        for a in atoms:
            t = a[0]
            if t == 'r':
                out.add(('r', a[1] + delta) if delta is not None else ('R', self.ro_object(a[1])))
            elif t == 'o':
                out.add(('o', a[1], None if a[2] is None or delta is None else a[2] + delta))
            else:
                out.add(a)
        return frozenset(out)

    def blur(self, atoms):
        return self.shift(atoms, None)

    # ---- memory ------------------------------------------------------------
    def ro_words(self, lo, hi):
        out = set()
        b = lo - lo % 8
        while b < hi:
            w = self.ro.get(b)
            if w is not None:
                out |= self.classify(w)
            b += 8
        return out

    def ro_object_words(self, base):
        r = self.ro_object_cache.get(base)
        if r is None:
            k = bisect.bisect_right(self.refs, base)
            end = self.refs[k] if k < len(self.refs) else self.ro_hi
            r = self.ro_object_cache[base] = frozenset(self.ro_words(base, end))
        return r

    def everything(self):
        if self.every_cache[0] == self.version:
            return self.every_cache[1]
        out = set(self.anywhere)
        for v in self.mem.values():
            out |= v
        for v in self.mem_any.values():
            out |= v
        out = frozenset(out | self.ro_words(self.ro_lo, self.ro_hi))
        self.every_cache = (self.version, out)
        return out

    def load(self, addr, width):
        self.readers['*anywhere'].add(self.current)
        out = set(self.anywhere)
        if not addr:
            # No pointer reaches this address yet: nothing to read. A final
            # pass counts dereferences that stay empty at the fixpoint.
            self.unknown['load'] += 1
            return E
        for a in addr:
            t = a[0]
            if t == 'c':
                continue
            if t == 'r':
                out |= self.ro_words(a[1] - 7, a[1] + width)
            elif t == 'R':
                out |= self.ro_object_words(a[1])
            else:
                obj, off = a[1], a[2]
                if obj == 'input':
                    continue
                self.readers[obj].add(self.current)
                out |= self.mem_any[obj]
                if off is None:
                    for o in self.mem_by_obj[obj]:
                        out |= self.mem[(obj, o)]
                else:
                    for o in range(off - 7, off + width):
                        v = self.mem.get((obj, o))
                        if v:
                            out |= v
        return frozenset(out)

    def store(self, addr, value):
        if not value:
            return
        if not addr:
            self.unknown['store'] += 1
            return
        for a in addr:
            if a[0] != 'o':
                continue
            obj, off = a[1], a[2]
            if obj == 'input':
                continue
            if off is None:
                if not value <= self.mem_any[obj]:
                    self.mem_any[obj] = self.mem_any[obj] | value
                    self.version += 1
                    self.dirty |= self.readers[obj] | self.readers['*all']
            else:
                k = (obj, off)
                if not value <= self.mem[k]:
                    self.mem[k] = self.mem[k] | value
                    self.mem_by_obj[obj].add(off)
                    self.version += 1
                    self.dirty |= self.readers[obj] | self.readers['*all']

    def copy(self, dst, src, n):
        if n is None or n > 1 << 16:
            self.store(self.blur(dst), self.load(self.blur(src), 8))
            return
        for s in src:
            for d in dst:
                if s[0] == 'r' and d[0] == 'o' and d[2] is not None:
                    for b in range(s[1] - s[1] % 8, s[1] + n, 8):
                        w = self.ro.get(b)
                        if w is not None:
                            self.store({('o', d[1], d[2] + b - s[1])}, self.classify(w))
                elif s[0] == 'o' and s[2] is not None and d[0] == 'o' and d[2] is not None and s[1] != 'input':
                    for o in list(self.mem_by_obj[s[1]]):
                        if s[2] - 7 <= o < s[2] + n:
                            self.store({('o', d[1], d[2] + o - s[2])}, self.mem[(s[1], o)])
                    if self.mem_any[s[1]]:
                        self.store({('o', d[1], None)}, self.mem_any[s[1]])
                else:
                    self.store(self.blur({d}), self.load(self.blur({s}), 8))

    # ---- functions -----------------------------------------------------------
    def enter(self, f, regs):
        st = self.entry_state.get(f)
        grew = False
        if st is None:
            st = self.entry_state[f] = [E] * 11
            st[10] = frozenset({('o', ('frame', f), 0)})
            grew = True
        for r in range(1, 6):
            if not regs[r] <= st[r]:
                st[r] = st[r] | regs[r]
                grew = True
        return grew

    def run_function(self, f):
        self.current = f
        ins, im = self.ins, self.im
        start_regs = list(self.entry_state[f])
        block_in = {f: (start_regs, [None] * 11)}
        visits = collections.Counter()
        work = [f]
        grown = set()
        ret = self.returns[f]
        while work:
            pc = work.pop()
            regs, consts = block_in[pc]
            regs, consts = list(regs), list(consts)
            while True:
                if pc not in self.starts:
                    break
                op, d, s, off, imm = ins[pc]
                mnem, kind, form, w, eff = im.op[op]
                nxt = pc + (2 if op == 0x18 else 1)
                succ = None
                if kind == 'Exit':
                    if not regs[0] <= ret:
                        ret = ret | regs[0]
                    succ = []
                elif op == 0x18:
                    v = self.lddw(pc)
                    regs[d], consts[d] = self.classify(v), v
                elif form == 'Load':
                    width = {0x61: 4, 0x69: 2, 0x71: 1, 0x79: 8}.get(op, 8)
                    regs[d], consts[d] = self.load(self.shift(regs[s], off), width), None
                elif form == 'StoreReg':
                    self.store(self.shift(regs[d], off), regs[s])
                elif form == 'StoreImm':
                    pass
                elif kind == 'Call':
                    callee = im.calls.get(pc)
                    r0, noreturn = E, False
                    if callee is not None:
                        if self.enter(callee, regs):
                            grown.add(callee)
                        self.callers[callee].add(f)
                        r0 = self.returns[callee]
                    else:
                        h = hosts.get(imm & 0xffffffff)
                        noreturn = h in NEVER
                        if h in (b'sol_memcpy_', b'sol_memmove_'):
                            self.copy(regs[1], regs[2], consts[3])
                        elif h == b'sol_alloc_free_':
                            r0 = frozenset({('o', 'heap', None)})
                    if noreturn:
                        succ = []
                    else:
                        for r in range(1, 6):
                            regs[r], consts[r] = E, None
                        regs[0], consts[0] = r0, None
                elif kind == 'CallX':
                    reg = d if self.v3 else (imm & 0xf)
                    targets = {a[1] for a in regs[reg] if a[0] == 'c'}
                    if not targets:
                        self.lost.add(pc)
                    r0 = E
                    for t in targets:
                        self.callx[pc].add(t)
                        if self.enter(t, regs):
                            grown.add(t)
                        self.callers[t].add(f)
                        r0 = r0 | self.returns[t]
                    for r in range(1, 6):
                        regs[r], consts[r] = E, None
                    regs[0], consts[0] = r0, None
                elif kind == 'Mov':
                    if form == 'DstSrc':
                        regs[d], consts[d] = (regs[s], consts[s]) if w == 64 else (self.blur(regs[s]), None)
                    else:
                        regs[d], consts[d] = E, (imm % (1 << 64) if w == 64 else imm & 0xffffffff)
                elif kind in ('Add', 'Sub') and form == 'DstImm':
                    delta = imm if kind == 'Add' else -imm
                    regs[d] = self.shift(regs[d], delta) if w == 64 else self.blur(regs[d])
                    consts[d] = None if consts[d] is None else (consts[d] + delta) % (1 << (64 if w == 64 else 32))
                elif kind in ('Add', 'Sub') and form == 'DstSrc':
                    if consts[s] is not None and w == 64 and not regs[s]:
                        delta = consts[s] if kind == 'Add' else -consts[s]
                        if delta >= 1 << 63:
                            delta -= 1 << 64
                        regs[d] = self.shift(regs[d], delta)
                    else:
                        regs[d] = self.blur(regs[d] | regs[s])
                    consts[d] = None
                elif form in ('DstImm', 'DstSrc', 'Dst', 'Endian'):
                    other = regs[s] if form == 'DstSrc' else E
                    regs[d], consts[d] = self.blur(regs[d] | other), None
                if succ is None:
                    succ = im.after[pc] if (kind == 'Jump' or form in ('Branch', 'BranchImm', 'BranchReg')) else [nxt]
                if len(succ) == 1 and succ[0] not in self.block_starts and succ[0] in self.starts:
                    pc = succ[0]
                    continue
                for t in succ:
                    if t not in self.starts:
                        continue
                    if t not in block_in:
                        block_in[t] = (list(regs), list(consts))
                        work.append(t)
                        continue
                    old, oc = block_in[t]
                    ch = False
                    visits[t] += 1
                    widen = visits[t] > WIDEN_AFTER
                    for r in range(11):
                        if not regs[r] <= old[r]:
                            v = old[r] | regs[r]
                            old[r] = self.blur(v) if widen else v
                            ch = True
                        if oc[r] is not None and oc[r] != consts[r]:
                            oc[r] = None
                            ch = True
                    if ch:
                        work.append(t)
                break
        if ret != self.returns[f]:
            self.returns[f] = ret
            grown |= self.callers[f]
        return grown

    def run(self, budget):
        im = self.im
        self.block_starts = set(im.blocks)
        t0 = time.time()
        self.enter(im.entry, [E] * 11)
        self.entry_state[im.entry][1] = frozenset({('o', 'input', 0)})
        pending, queued = [im.entry], {im.entry}
        self.runs = 0
        while pending:
            if time.time() - t0 > budget:
                return False
            f = pending.pop()
            queued.discard(f)
            self.runs += 1
            grown = self.run_function(f)
            grown |= self.dirty
            self.dirty = set()
            for g in grown:
                if g not in queued:
                    queued.add(g)
                    pending.append(g)
        return True


if __name__ == '__main__':
    out = OUT
    rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
    status = collections.defaultdict(dict)
    for r in rows:
        status[r['sample']][r['slot']] = r
    for name in sys.argv[2:]:
        t0 = time.time()
        a = Analysis(name)
        done = a.run(int(os.environ.get('BUDGET', '900')))
        if done:
            # Count dereferences whose address is still empty at the fixpoint.
            a.unknown.clear()
            for f in list(a.entry_state):
                a.run_function(f)
        sizes = collections.Counter()
        report = {}
        for slot, r in status[name].items():
            if r['disposition'] != 'no_target_or_unreachable_evidence':
                continue
            if slot in a.lost:
                sizes['lost'] += 1
            elif slot not in a.callx:
                sizes['not_reached'] += 1
            else:
                n = len(a.callx[slot])
                sizes['1' if n == 1 else '2-4' if n <= 4 else '5-16' if n <= 16 else '>16'] += 1
            report[slot] = sorted(a.callx.get(slot, ()))
        missed = []
        for slot, r in status[name].items():
            for t in (r.get('observed_targets') or []) + (r.get('synthetic_targets') or []):
                if t not in a.callx.get(slot, ()):
                    missed.append((slot, t))
        print(name, 'done' if done else 'budget', round(time.time() - t0, 1), 's', 'runs', a.runs,
              'functions', len(a.entry_state), 'callx', len(a.callx), 'lost', len(a.lost),
              'unknown', dict(a.unknown), 'open', dict(sizes), 'observed_missed', len(missed), missed[:5],
              flush=True)
        json.dump({str(k): v for k, v in report.items()}, open(out / ('pointsto-' + name + '.json'), 'w'))
