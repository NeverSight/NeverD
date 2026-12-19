"""Generate ipcp_fx.py from ipcp_ms.py (kept separate so ipcp_ms.py results stay reproducible).
Usage: python3 gen_ipcp_fx.py   (in relocated/)"""
from pathlib import Path

HERE = Path(__file__).resolve().parent
s = (HERE / 'ipcp_ms.py').read_text()


def rep(old, new, cnt=1):
    global s
    assert s.count(old) == cnt, (old[:100], s.count(old))
    s = s.replace(old, new)


# 1. extract the direct-call body before anything moves
a = s.index("                    if kind == 'Call' and pc in im.calls and im.calls[pc] != im.entry:\n")
b = s.index("                    elif kind == 'Call' and pc not in im.calls:\n")
block = s[a:b]
start = block.index("                        if not precise:\n")
end = block.index("                        ret = g.ret if S(g.ret) else None\n")
lines = []
for ln in block[start:end].splitlines():
    if not ln.strip():
        lines.append('')
        continue
    assert ln.startswith(' ' * 24), ln
    lines.append(ln[12:])
body = '\n'.join(lines)
s = s[:a] + '''                    if kind == 'Call' and pc in im.calls and im.calls[pc] != im.entry:
                        ret, ok = do_call(im.calls[pc], pc, regs, slots, pcells)
                        if not ok:
                            succs = []
''' + s[b:]

# 2. docstring
rep('"""Value-set propagation with interprocedural memory summaries (sound under\nthe relocated closure\'s premises; extends ipcp_vs.py).', '''"""ipcp_ms.py with resolved CALLX edges and pointer-carrying argument views.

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
the relocated closure\'s premises; extends ipcp_vs.py).''')

# 3. provenance: 'ptr' marks an unknown non-frame value that is not arbitrary
rep('''def from_prov(tags):
    tags = frozenset(tags)
    return None if tags <= frozenset(['top']) else ('p', tags)''', '''def from_prov(tags):
    tags = frozenset(tags)
    return None if tags <= frozenset(['top']) else ('p', tags)


def is_slot_tag(t):
    return isinstance(t, tuple) and t[0] == 'slot'


INERT = frozenset(['top', 'const', 'abs', 'ptr'])''')
rep('''            if tags & {'const', 'top', 'abs'} or any(isinstance(t, int) for t in tags):
                pcells.clear()
            if 'abs' in tags:
                cur.abs = True
                slots.clear()
            if 'top' in tags:''', '''            if tags & {'const', 'top', 'abs', 'ptr'} or any(isinstance(t, int) for t in tags):
                pcells.clear()
            if 'abs' in tags:
                cur.abs = True
                slots.clear()
            if tags & {'top', 'ptr'}:''')
rep('''                        vt = prov(val) - {'top', 'const', 'abs'}
                        if vt:''', '''                        vt = frozenset(t for t in prov(val) - INERT if not is_slot_tag(t))
                        if vt:''')

# 4. loads: narrower reads of constant cells, slot tags
rep('''                elif kind == 'Load':
                    base, n = regs[s], w // 8
                    if isinstance(base, tuple) and base[0] == 'fp':
                        regs[d] = slots.get((base[1] + off, n))
                    elif isinstance(base, tuple) and base[0] == 'arg':
                        regs[d] = pcells.get((base[1], base[2] + off, n))
                    elif S(base):
                        regs[d] = self.read_image([b + off for b in base], n)
                    else:
                        regs[d] = None''', '''                elif kind == 'Load':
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
                    elif n == 8 and off in (24, 32, 40) and 'fp' not in prov(base) \\
                            and not any(isinstance(t, int) for t in prov(base)):
                        # premise of slot_bounds.py: an 8-byte load at these offsets that
                        # feeds a CALLX reads a vtable method slot
                        regs[d] = ('p', frozenset(['ptr', ('slot', off // 8)]))
                    else:
                        regs[d] = None''')

# 5. helpers inside analyze(): subcell, make_view, do_call (with the moved body)
rep('''        reached, edges, decided, st_at = set(), set(), {}, {}
        while work:''', '''        def subcell(cells, k, a0, n):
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
''' + body + '''
            return (g.ret if S(g.ret) else None), g.returns

        reached, edges, decided, st_at = set(), set(), {}, {}
        while work:''')

# 6. CALLX resolution and fallback
rep('''                    else:
                        # CALLX, or a call to the program entry: unknown callee
                        cur.top = True''', '''                    elif kind == 'CallX' and self.resolve(regs[d if im.v == 3 else (imm & 0xf)]):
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
                        cur.top = True''')

# 7. state and premise helpers
rep('''        self.argmem = {}
        self.state_at = {}''', '''        self.argmem = {}
        self.state_at = {}
        self.callx_targets = collections.defaultdict(set)
        self.callx_fallback = set()
        self.unknown_entry = set()
        self.new_unknown = set()
        self.vtables = self.find_vtables()''')
rep('''    def get(self, f):''', '''    def find_vtables(self):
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
            if (drop and im.slot(drop) is None) or not align or align & (align - 1) or align > 4096 \\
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

    def get(self, f):''')

# 8. run(): seed the entry only; enter fallback targets with unknown arguments
rep('''        pending = [im.entry] + sorted(self.released)
        args = {f: [None] * 5 for f in self.released}
        args[im.entry] = [None] * 5''', '''        pending = [im.entry]
        args = {im.entry: [None] * 5}''')
rep('''            for pc, callee, cargs, view in calls:
                if callee in self.released or callee == im.entry:
                    continue''', '''            if self.new_unknown:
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
                    continue''')

(HERE / 'ipcp_fx.py').write_text(s)
print('written ipcp_fx.py')
