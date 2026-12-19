"""Demand-driven proof that core::fmt::write never takes its format-spec branch.

The spec test of write loads the Arguments field fmt (Option<&[Placeholder]>) at
[r3 + K] and branches on zero. This proves, per program, that the loaded word is
0 at every reachable entry of write, by walking backward through callers:

- write's callers are its direct call sites, and dispatch sites that may call it
  when its code address is released. A released code address that appears only
  inside vtables, at slot k, is called only by a CALLX whose target is an 8-byte
  load at offset 8k (premise of slot_bounds.py; checked on traces by
  slot_reach_check.py); any other released address may be called by any CALLX,
  and then the proof fails;
- at a call site, the argument register is traced back within the caller
  (moves, frame-pointer arithmetic, and parameters that reach the call unchanged);
  a pointer into the caller's own frame names a stack cell, whose reaching stores
  must all store 0 with no call in between that could write the cell (premise P3:
  a call can reach the caller's frame only through a frame pointer it is given or
  that escaped earlier); a parameter turns into the same question at each caller
  of the caller.

Anything else (a load, an unknown value, a cycle) fails the proof. Callers in
code the relocated closure finds unreachable are skipped.
Usage: specdead.py <program>... (writes out7/specdead.json)"""
import collections, json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry, repair  # noqa: E402
from placeholder_scan import find_write  # noqa: E402
import ipcp_ms  # noqa: E402

MAXDEPTH = 12


class Prover:
    def __init__(self, name):
        self.name = name
        self.im = im = entry.Image(name)
        own0 = repair.owner_index(im)
        import bisect
        cert0 = json.loads((M / 'relocated/out7' / (name + '.json')).read_text())
        ents = sorted(set(im.calls.values()) | set(cert0['released_slots']) | {im.entry} |
                      {own0(p) for p in im.starts})
        self.entries = set(ents)

        def owner(pc, _e=ents):
            i = bisect.bisect_right(_e, pc) - 1
            return _e[i] if i >= 0 else 0
        self.owner = owner
        cert = json.loads((M / 'relocated/out7' / (name + '.json')).read_text())
        self.reach = cert['reachable_ranges']
        self.sinks = self.never_returning()
        self.released = set(cert['released_slots'])
        self.callers = collections.defaultdict(list)
        for c, f in im.calls.items():
            self.callers[f].append(c)
        self.vt_slot = self.vtable_slots()
        self.vt_bases = set(self.vt_base_list)
        self.loose = self.loose_code()
        self.memo = {}
        self.trail = []
        self.reasons = []
        self.tables = {}
        self.table_sites = set()
        self.arg_sites = set()        # (function, call passing the Arguments on, fmt cell)
        self.layout = None
        # write summaries of every analysed function (ipcp_ms.py, frame discipline P3)
        ms = ipcp_ms.MS(name, self.released)
        ms.run()
        self.summ = ms.summ
        hosts = entry.image.hosts
        self.memsys = {pc for pc in im.starts if im.op[im.ins[pc][0]][1] == 'Call' and pc not in im.calls
                       and hosts.get(im.ins[pc][4] & 0xffffffff) in (b'sol_memcpy_', b'sol_memmove_')}
        # helpers that copy r3 bytes from r2 to r1 and hand large copies to the syscall
        self.memcpy_fns = set()
        for pc in self.memsys:
            g = self.owner(pc)
            if len(self.function_pcs(g)) <= 160:
                self.memcpy_fns.add(g)
        self.fail_reason = None

    def placeholder_layout(self, W, stride):
        """Field offsets of a format spec entry, read from write's own spec loop: the cursor is
        the register write advances by the stride; the entry starts at the lowest offset loaded
        through it; the two count tags are the 8-byte loads compared with 0 or 1; the flags are
        the 4-byte field write stores into its Formatter's flags cell. None if any is unclear."""
        im = self.im
        pcs = sorted(self.function_pcs(W))
        cursors = set()
        for pc in pcs:
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Add' and form == 'DstImm' and w == 64 and imm == stride:
                cursors.add(d)
        best = None
        for b in sorted(cursors):
            loads = []
            indexed = []
            for pc in pcs:
                op, d, s_, off, imm = im.ins[pc]
                mn, kind, form, w, eff = im.op[op]
                if kind != 'Load':
                    continue
                if s_ == b:
                    loads.append((pc, off, w, d))
                    continue
                # the cursor may be a byte offset: loads through `rX += cursor`
                ds = self.defs_of(W, pc, s_)
                if ds and all(x[0] == 'def' and im.op[im.ins[x[1]][0]][1] == 'Add' and
                              im.op[im.ins[x[1]][0]][2] == 'DstSrc' and im.ins[x[1]][2] == b for x in ds):
                    indexed.append((pc, off, w, d))
            if len(indexed) > len(loads):
                loads = indexed
            if not loads:
                continue
            lo = min(o for _, o, _, _ in loads)
            hi = max(o + w // 8 for _, o, w, _ in loads)
            if hi - lo > stride:
                continue
            if best is None or len(loads) > len(best[1]):
                best = (b, loads, lo)
        if best is None:
            return None
        b, loads, lo = best
        tags, u32 = set(), {}
        tag_widths = set()
        for pc, o, w, d in loads:
            if w in (16, 64):
                q = pc + 1
                for _ in range(4):
                    if q not in im.starts:
                        break
                    op2, d2, s2, off2, imm2 = im.ins[q]
                    k2 = im.op[op2]
                    if k2[2] == 'BranchImm' and d2 == d and imm2 in (0, 1) and k2[1] in ('Eq', 'Ne'):
                        tags.add(o - lo)
                        tag_widths.add(w // 8)
                        break
                    if d in self.writes_reg(q):
                        break
                    q += 2 if op2 == 0x18 else 1
            elif w == 32:
                u32[o - lo] = (pc, d)
        if len(tags) != 2 or len(tag_widths) != 1:
            return None
        # the flags field: the 4-byte field stored into the Formatter's flags cell
        from fmtguard import formatter_layout
        lay = formatter_layout(im, W)
        if lay is None:
            return None
        dfl = lay['defaults']
        if (16, 8) in dfl and (dfl[(16, 8)] & 0xffffffff) in (0xe0000020, 0x60000020):
            flags_at = 16
        elif (48, 8) in dfl:
            flags_at = 52 if (dfl[(48, 8)] & 0xffffffff) == 0x20 else 48
        else:
            return None
        cell = lay['base'] + flags_at
        flags = set()
        for o, (pc, d) in u32.items():
            q = pc + 1
            for _ in range(4):
                if q not in im.starts:
                    break
                op2, d2, s2, off2, imm2 = im.ins[q]
                k2 = im.op[op2]
                if k2[1] == 'Store' and k2[2] == 'StoreReg' and d2 == 10 and s2 == d and off2 == cell:
                    flags.add(o)
                    break
                if d in self.writes_reg(q):
                    break
                q += 2 if op2 == 0x18 else 1
        if len(flags) != 1:
            return None
        return (stride, tuple(sorted(tags)), flags.pop(), tag_widths.pop())

    def allowed(self, c, n=None):
        """A value the fmt field may hold: 0 (no specs), or the address of a read-only spec table
        of n entries (n: the slice length stored beside the pointer) in which no entry sets a
        width or a precision (both Count tags Implied, 2). Without a known length, only 0."""
        c &= 0xffffffffffffffff
        if c == 0:
            return True
        if self.layout is None or c >> 32 != 1 or n is None or not 0 < n <= 64:
            return False
        stride, tags, flags_off, tw = self.layout
        flags = set()
        counts = False
        for i in range(n):
            a = c + i * stride
            for t in tags:
                tg = self.im.ro(a + t, tw)
                if tg not in (0, 1, 2):
                    return False                    # not a spec table of this layout
                if tg != 2:
                    counts = True                   # this entry gives a width or a precision
            fl = self.im.ro(a + flags_off, 4)
            if fl is None:
                return False
            flags.add(fl)
        old = self.tables.get(c)
        if old is not None and old['entries'] != n:
            n = max(n, old['entries'])
        self.tables[c] = dict(entries=n, flags=sorted(flags | set(old['flags'] if old else ())),
                              counts=counts or bool(old and old.get('counts')))
        return True

    def table_len(self, f, at, cell, store=None):
        """The fmt slice length stored beside the pointer at frame cell `cell` (single constant)."""
        if store is not None:
            v = self.const_cell_via(f, at, store, cell + 8, 8)
        else:
            v = self.const_cell(f, at, cell + 8, 8)
        if not v or len(v) != 1:
            return None
        return next(iter(v))

    def copy_source(self, f, pc, cell, w):
        """For a memcpy at pc (the syscall or a copy helper): ('src', source cell) when it copies
        f's frame bytes [cell, cell + w) from another frame region, 'apart' when it does not touch
        them, None when unclear (unknown destination, length or source, or partial overlap)."""
        if not (pc in self.memsys or self.im.calls.get(pc) in self.memcpy_fns):
            return None
        dst, src, ln = self.reg_value(f, pc, 1), self.reg_value(f, pc, 2), self.reg_value(f, pc, 3)
        if not dst or len(dst) != 1 or next(iter(dst))[0] != 'fp' or not ln or len(ln) != 1 \
                or next(iter(ln))[0] != 'const':
            return None
        d0, n0 = next(iter(dst))[1], next(iter(ln))[1]
        if d0 + n0 <= cell or cell + w <= d0:
            return 'apart'
        if not (d0 <= cell and cell + w <= d0 + n0) or not src or len(src) != 1 or next(iter(src))[0] != 'fp':
            return None
        return ('src', next(iter(src))[1] + (cell - d0))

    def const_cell(self, f, at, cell, w):
        """Constants the stores reaching `at` put into f's own-frame bytes [cell, cell + w), when
        every such store writes exactly those bytes with a constant (and no call in between may
        write them); None otherwise. Paths that never write them contribute nothing (premise U)."""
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
                elif any(x[0] == 'fp' and x[1] + off < cell + w and cell < x[1] + off + ww // 8 for x in base):
                    if len(base) != 1 or next(iter(base))[1] + off != cell or ww // 8 != w:
                        return None
                    if form == 'StoreImm':
                        out.add(imm & ((1 << (8 * w)) - 1))
                    else:
                        v = self.reg_value(f, pc, s_)
                        if not v or any(x[0] != 'const' for x in v):
                            return None
                        out |= {x[1] & ((1 << (8 * w)) - 1) for x in v}
                    continue
            elif kind == 'Call' and (pc in self.memsys or self.im.calls.get(pc) in self.memcpy_fns):
                cs = self.copy_source(f, pc, cell, w)
                if cs is None:
                    return None
                if cs != 'apart':
                    v = self.const_cell(f, pc, cs[1], w)          # the bytes the copy reads
                    if v is None:
                        return None
                    out |= v
                    continue
            elif kind in ('Call', 'CallX') and self.call_may_write(f, pc, cell) or \
                    (kind in ('Call', 'CallX') and w < 8 and self.call_may_write(f, pc, cell - cell % 8)):
                return None
            if pc == f:
                continue
            if pc in self.entries:
                return None
            ps = self.preds(pc)
            if not ps:
                return None
            todo.extend(ps)
            if len(seen) > 20000:
                return None
        return out if out else None

    def forward_set(self, f, start):
        im = self.im
        seen, todo = set(), [start]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in im.starts:
                continue
            seen.add(pc)
            op, d, s_, off, imm = im.ins[pc]
            kind = im.op[op]
            if kind[1] == 'Exit':
                continue
            if kind[1] == 'Call' and (im.calls.get(pc) in self.sinks or (pc not in im.calls and
                    entry.image.hosts.get(imm & 0xffffffff) in (b'abort', b'sol_panic_'))):
                continue
            if kind[1] == 'Jump':
                todo.append(pc + 1 + off)
            elif kind[2] in ('BranchImm', 'BranchReg'):
                todo += [pc + 1 + off, pc + 1]
            else:
                todo.append(pc + (2 if op == 0x18 else 1))
        return seen

    def region_unwritten(self, f, start, at, lo, hi):
        """No store and no call that may write it touches f's frame bytes [lo, hi) on any path
        from `start` (exclusive) to `at`."""
        fw = self.forward_set(f, start)
        im = self.im
        seen, todo = set(), [p for p in self.preds(at) if p in fw]
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc == start:
                continue
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(f, pc, d)
                if base is None:
                    if self.maybe_frame(f, pc, d):
                        return False
                elif any(x[0] == 'fp' and x[1] + off < hi and lo < x[1] + off + w // 8 for x in base):
                    return False
            elif kind in ('Call', 'CallX'):
                for c in range(lo - lo % 8, hi, 8):
                    if self.call_may_write(f, pc, c):
                        return False
            todo.extend(p for p in self.preds(pc) if p in fw)
        return True

    def const_cell_via(self, f, at, start, cell, w):
        """const_cell restricted to the paths from `start` to `at`: stores on those paths define
        the bytes; where a path reaches `start` without one, the values reaching `start` apply."""
        fw = self.forward_set(f, start)
        im = self.im
        out, seen, todo, reached_start = set(), set(), [p for p in self.preds(at) if p in fw], False
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc == start:
                reached_start = True
                continue
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, ww, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(f, pc, d)
                if base is None:
                    if self.maybe_frame(f, pc, d):
                        return None
                elif any(x[0] == 'fp' and x[1] + off < cell + w and cell < x[1] + off + ww // 8 for x in base):
                    if len(base) != 1 or next(iter(base))[1] + off != cell or ww // 8 != w:
                        return None
                    if form == 'StoreImm':
                        out.add(imm & ((1 << (8 * w)) - 1))
                    else:
                        v = self.reg_value(f, pc, s_)
                        if not v or any(x[0] != 'const' for x in v):
                            return None
                        out |= {x[1] & ((1 << (8 * w)) - 1) for x in v}
                    continue
            elif kind == 'Call' and (pc in self.memsys or self.im.calls.get(pc) in self.memcpy_fns):
                cs = self.copy_source(f, pc, cell, w)
                if cs is None:
                    return None
                if cs != 'apart':
                    v = self.const_cell(f, pc, cs[1], w)
                    if v is None:
                        return None
                    out |= v
                    continue
            elif kind in ('Call', 'CallX') and self.call_may_write(f, pc, cell - cell % 8):
                return None
            todo.extend(p for p in self.preds(pc) if p in fw or p == start)
        if reached_start:
            before = self.const_cell(f, start, cell, w)
            if before is None:
                return None
            out |= before
        return out if out else None

    def stack_table_ok(self, f, at, table, len_cell, start=None):
        """A spec table built in f's frame at `table`: every entry leaves width and precision
        Implied. Its words are read where the table pointer is stored (`start`), and nothing may
        write the table between there and the call `at`. Records the table and its flags."""
        if self.layout is None:
            return False
        stride, tags, flags_off, tw = self.layout
        n = self.const_cell(f, at, len_cell, 8)
        if not n or len(n) != 1:
            return False
        n = next(iter(n))
        if not 0 < n <= 32:
            return False
        flags = set()
        counts = False
        if start is not None:
            cc = lambda c, w: self.const_cell_via(f, at, start, c, w)
        else:
            cc = lambda c, w: self.const_cell(f, at, c, w)
        for i in range(n):
            e = table + i * stride
            for t in tags:
                v = cc(e + t, tw)
                if v is None and tw == 2:
                    v8 = cc(e + t, 8)                     # a whole-word store of the u16 tag
                    v = {x & 0xffff for x in v8} if v8 is not None else None
                if v is None or not v <= {0, 1, 2}:
                    return False
                if v != {2}:
                    counts = True
            fl = cc(e + flags_off, 4)
            if fl is None:
                fl8 = cc(e + flags_off - flags_off % 8, 8)
                if fl8 is None:
                    return False
                sh = 8 * (flags_off % 8)
                fl = {(x >> sh) & 0xffffffff for x in fl8}
            flags |= fl
        self.tables[('stack', f, at, table)] = dict(entries=n, flags=sorted(flags), counts=counts)
        return True

    def never_returning(self):
        """Direct-call targets that never return (least fixpoint, as certify.py computes it):
        no path from the entry reaches an exit when calls of never-returning functions and the
        abort/sol_panic_ syscalls end their path."""
        im = self.im
        hosts = entry.image.hosts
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
                    elif hosts.get(imm & 0xffffffff) in (b'abort', b'sol_panic_'):
                        continue
                    todo.append(pc + 1)
                elif kind == 'Jump':
                    todo.append(pc + 1 + off)
                elif form in ('BranchImm', 'BranchReg'):
                    todo += [pc + 1 + off, pc + 1]
                else:
                    todo.append(pc + (2 if op == 0x18 else 1))
            return False

        targets = sorted(set(im.calls.values()))
        changed = True
        while changed:
            changed = False
            for f in targets:
                if f not in noret and not may_return(f):
                    noret.add(f)
                    changed = True
        return noret

    def reachable(self, pc):
        return any(lo <= pc < hi for lo, hi in self.reach)

    def vtable_slots(self):
        """code slot -> set of vtable slot indices it appears at."""
        import struct
        im = self.im
        words = []
        base, N = im.base, len(im.ins)
        for lo, hi, immutable, data in im.regions:
            for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
                a = lo + o
                if not (base <= a < base + 8 * N):
                    words.append((a, struct.unpack_from('<Q', data, o)[0]))
        words.sort()
        self.in_vtable = set()
        self.vt_base_list = []
        out = collections.defaultdict(set)
        for i in range(len(words) - 3):
            b = words[i][0]
            if words[i + 3][0] != b + 24:
                continue
            drop, size, align = words[i][1], words[i + 1][1], words[i + 2][1]
            if (drop and im.slot(drop) is None) or not align or align & (align - 1) or align > 4096 \
                    or size > (1 << 32) or size % align or im.slot(words[i + 3][1]) is None:
                continue
            self.vt_base_list.append(b)
            if drop:
                out[im.slot(drop)].add(0)
                self.in_vtable.add(words[i][0])
            j = i + 3
            while j < len(words) and words[j][0] == b + 8 * (j - i) and im.slot(words[j][1]) is not None:
                out[im.slot(words[j][1])].add(j - i)
                self.in_vtable.add(words[j][0])
                j += 1
        return out

    def loose_code(self):
        """Code slots named outside vtables: LDDW immediates and data words not in a vtable.
        Also indexes them: self.lddw_of[slot] = [LDDW pcs], self.loose_data = slots named by
        data words outside vtables."""
        import struct
        im = self.im
        out = set()
        self.lddw_of = collections.defaultdict(list)
        self.loose_data = set()
        for pc in im.starts:
            if im.ins[pc][0] == 0x18:
                v = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (im.ins[pc][4] & 0xffffffff)
                s = im.slot(v)
                if s is not None:
                    out.add(s)
                    self.lddw_of[s].append(pc)
        base, N = im.base, len(im.ins)
        for lo, hi, immutable, data in im.regions:
            for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
                a = lo + o
                if base <= a < base + 8 * N or a in self.in_vtable:
                    continue
                s = im.slot(struct.unpack_from('<Q', data, o)[0])
                if s is not None:
                    out.add(s)
                    self.loose_data.add(s)
        return out

    # ------------------------------------------------------------ intraprocedural
    def preds(self, pc):
        out = []
        for p in self.im.pred.get(pc, []):
            if p == pc - 1 and p in self.im.starts:
                op = self.im.ins[p][0]
                k = self.im.op[op][1]
                if k == 'Call' and self.im.calls.get(p) in self.sinks:
                    continue                     # the callee never returns
                if k == 'Call' and p not in self.im.calls and \
                        entry.image.hosts.get(self.im.ins[p][4] & 0xffffffff) in (b'abort', b'sol_panic_'):
                    continue
            out.append(p)
        return out

    def kind(self, pc):
        op, d, s, off, imm = self.im.ins[pc]
        return self.im.op[op]

    def defs_of(self, f, at, reg):
        """Instructions defining reg that reach `at` inside f; ('entry',) if the entry value
        reaches; ('call', pc) if a call clobbers it (r0-r5) on the way."""
        im = self.im
        out, seen, todo = set(), set(), list(self.preds(at))
        if at == f and not todo:
            return {('entry',)}
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc not in im.starts:
                return None
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind in ('Call', 'CallX'):
                if reg <= 5:
                    out.add(('call', pc))
                    continue
            elif d == reg and kind not in ('Store', 'Jump', 'Exit') and form not in ('BranchImm', 'BranchReg'):
                out.add(('def', pc))
                continue
            if pc == f:
                out.add(('entry',))
                continue
            if pc in self.entries:
                return None                      # ran into another function: give up
            preds = self.preds(pc)
            if not preds:
                out.add(('entry',) if pc == f else ('nopred', pc))
                continue
            todo.extend(preds)
            if len(seen) > 50000:
                return None
        if at == f:
            out.add(('entry',))
        return out

    def reg_value(self, f, at, reg, depth=0):
        """Symbolic value of reg just before `at`: set of ('fp', off), ('arg', k, off), ('const', v),
        or None if unknown (also when the question depends on itself through a loop)."""
        key = ('rv', f, at, reg)
        if key in self.memo:
            r = self.memo[key]
            return None if r is self.INPROGRESS else r
        self.memo[key] = self.INPROGRESS
        r = self._reg_value(f, at, reg, depth)
        self.memo[key] = r
        return r

    INPROGRESS = object()

    def _reg_value(self, f, at, reg, depth=0):
        if depth > 40:
            return None
        ds = self.defs_of(f, at, reg)
        if ds is None:
            return None
        out = set()
        for d in ds:
            v = self.def_value(f, d, reg, depth)
            if v is None:
                return None
            out |= v
        return out

    def value_groups(self, f, at, reg):
        """[(definition pc or None, values)]: the values of reg before `at`, split by the
        definition that reaches `at` when every reaching definition is an instruction of f, so
        that a caller can follow each value along the paths through its own definition."""
        ds = self.defs_of(f, at, reg)
        whole = self.reg_value(f, at, reg)
        if ds is None or whole is None or len(ds) < 2 or any(d[0] != 'def' for d in ds):
            return [(None, whole)]
        out = []
        for d in sorted(ds):
            v = self.def_value(f, d, reg, 0)
            if v is None:
                return [(None, whole)]
            out.append((d[1], v))
        return out

    def def_value(self, f, d, reg, depth):
        """Values one reaching definition d (from defs_of) gives reg; None if unknown."""
        out = set()
        if True:
            if d[0] == 'entry':
                if reg == 10:
                    out.add(('fp', 0))
                elif 1 <= reg <= 5:
                    out.add(('arg', reg, 0))
                else:
                    return None
                return out
            if d[0] != 'def':
                return None
            pc = d[1]
            op, dd, s, off, imm = self.im.ins[pc]
            mn, kind, form, w, eff = self.im.op[op]
            if op == 0x18:
                v = ((self.im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)
                out.add(('const', v))
            elif kind == 'Mov' and form == 'DstSrc' and w == 64:
                if s == 10:
                    out.add(('fp', 0))
                else:
                    sub = self.reg_value(f, pc, s, depth + 1)
                    if sub is None:
                        return None
                    out |= sub
            elif kind == 'Mov' and form == 'DstImm':
                out.add(('const', imm & 0xffffffffffffffff if imm >= 0 else (imm + (1 << 64)) & 0xffffffffffffffff))
            elif kind in ('Add', 'Sub') and form == 'DstImm' and w == 64:
                sub = self.reg_value(f, pc, dd, depth + 1)
                if sub is None:
                    return None
                delta = imm if kind == 'Add' else -imm
                for x in sub:
                    if x[0] == 'fp':
                        out.add(('fp', x[1] + delta))
                    elif x[0] == 'arg':
                        out.add(('arg', x[1], x[2] + delta))
                    else:
                        return None
            elif kind == 'Load' and w == 64:
                base = self.reg_value(f, pc, s, depth + 1)
                if base is not None and len(base) == 1 and next(iter(base))[0] == 'arg':
                    b = next(iter(base))
                    out.add(('ld', b[1], b[2] + off, pc))   # the word at [r_k + off] when loaded at pc
                    return out
                if base is None or len(base) != 1 or next(iter(base))[0] != 'fp':
                    return None
                vals = self.spill_values(f, pc, next(iter(base))[1] + off, depth + 1)
                if vals is None:
                    return None
                out |= vals
            else:
                return None
        return out

    def spill_values(self, f, at, cell, depth):
        """Values the stores reaching `at` put into own-frame cell `cell`, when every such store
        is a full 8-byte store and no call in between may write the cell; else None."""
        key = ('sv', f, at, cell)
        if key in self.memo:
            r = self.memo[key]
            return None if r is self.INPROGRESS else r
        self.memo[key] = self.INPROGRESS
        r = self._spill_values(f, at, cell, depth)
        self.memo[key] = r
        return r

    def _spill_values(self, f, at, cell, depth):
        if depth > 40:
            return None
        im = self.im
        out, seen, todo = set(), set(), list(self.preds(at))
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc not in im.starts:
                return None
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(f, pc, d, depth + 1)
                if base is None:
                    if self.maybe_frame(f, pc, d):
                        return None
                elif any(x[0] == 'fp' and x[1] + off < cell + 8 and cell < x[1] + off + w // 8 for x in base):
                    if len(base) != 1 or w != 64 or next(iter(base))[1] + off != cell:
                        return None
                    if form == 'StoreImm':
                        out.add(('const', imm & 0xffffffffffffffff))
                    else:
                        v = self.reg_value(f, pc, s, depth + 1)
                        if v is None:
                            return None
                        out |= v
                    continue
            elif kind in ('Call', 'CallX') and self.call_may_write(f, pc, cell):
                return None
            if pc == f:
                continue          # premise U: the frame is never read before this activation writes it
            if pc in self.entries:
                return None
            preds = self.preds(pc)
            if not preds:
                return None
            todo.extend(preds)
            if len(seen) > 20000:
                return None
        return out if out else None

    def succs(self, pc):
        op, d, s, off, imm = self.im.ins[pc]
        mn, kind, form, w, eff = self.im.op[op]
        if kind == 'Exit':
            return []
        if kind == 'Call' and (self.im.calls.get(pc) in self.sinks or (pc not in self.im.calls and
                entry.image.hosts.get(imm & 0xffffffff) in (b'abort', b'sol_panic_'))):
            return []
        if kind == 'Jump':
            return [pc + 1 + off]
        if form in ('BranchImm', 'BranchReg'):
            return [pc + 1 + off, pc + 1]
        return [pc + (2 if op == 0x18 else 1)]

    def between(self, f, via, at):
        """Instructions of f on some path from `via` to `at` (both excluded)."""
        key = ('btw', f, via, at)
        if key in self.memo:
            return self.memo[key]
        body = self.function_pcs(f)
        fwd, todo = set(), list(self.succs(via))
        while todo:
            pc = todo.pop()
            if pc in fwd or pc not in body or pc == at:
                continue
            fwd.add(pc)
            todo.extend(self.succs(pc))
        back = self.before(f, at)
        out = fwd & back
        self.memo[key] = out
        return out

    def spill_values_via(self, f, at, cell, via):
        """Like spill_values, but only along paths from `via` to `at` until they reach `via`
        (then along every path before it): the value an entry holds when its formatter slot
        holds what `via` stored."""
        key = ('svv', f, at, cell, via)
        if key in self.memo:
            r = self.memo[key]
            return None if r is self.INPROGRESS else r
        self.memo[key] = self.INPROGRESS
        im = self.im
        btw = self.between(f, via, at)
        out, seen, todo = set(), set(), [(p, True) for p in self.preds(at)]
        res = None
        while todo:
            pc, restricted = todo.pop()
            if restricted and pc != via and pc not in btw:
                continue
            if (pc, restricted) in seen:
                continue
            seen.add((pc, restricted))
            if pc == via:
                restricted = False
            if pc not in im.starts:
                out = None
                break
            op, d, s_, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(f, pc, d)
                if base is None:
                    if self.maybe_frame(f, pc, d):
                        out = None
                        break
                elif any(x[0] == 'fp' and x[1] + off < cell + 8 and cell < x[1] + off + w // 8 for x in base):
                    if len(base) != 1 or w != 64 or next(iter(base))[1] + off != cell:
                        out = None
                        break
                    if form == 'StoreImm':
                        out.add(('const', imm & 0xffffffffffffffff))
                    else:
                        v = self.reg_value(f, pc, s_)
                        if v is None:
                            out = None
                            break
                        out |= v
                    continue
            elif kind in ('Call', 'CallX') and self.call_may_write(f, pc, cell):
                out = None
                break
            if pc == f:
                continue
            if pc in self.entries:
                out = None
                break
            preds = self.preds(pc)
            if not preds:
                out = None
                break
            todo.extend((p, restricted) for p in preds)
            if len(seen) > 20000:
                out = None
                break
        res = out if out else None
        self.memo[key] = res
        return res

    def frame_cell_zero(self, f, at, cell, via=None):
        """Every store reaching `at` that writes the 8-byte frame cell `cell` (offset from r10)
        stores 0, and no call in between can write it. With `via`, only the paths from `via`
        to `at` are followed until they reach `via` (the definition of the register that names
        the cell), and every path before it."""
        im = self.im
        btw = self.between(f, via, at) if via is not None else None
        seen, todo = set(), [(p, False, via is not None) for p in self.preds(at)]
        found = False
        while todo:
            pc, after_call, restricted = todo.pop()
            if restricted and pc != via and pc not in btw:
                continue
            if (pc, after_call, restricted) in seen:
                continue
            seen.add((pc, after_call, restricted))
            if pc == via:
                restricted = False
            if pc not in im.starts:
                return False, 'bad slot'
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Call' and (pc in self.memsys or self.im.calls.get(pc) in self.memcpy_fns):
                dst, src, ln = (self.reg_value(f, pc, 1), self.reg_value(f, pc, 2), self.reg_value(f, pc, 3))
                if dst and len(dst) == 1 and next(iter(dst))[0] == 'fp' and ln and len(ln) == 1 \
                        and next(iter(ln))[0] == 'const':
                    d0, n0 = next(iter(dst))[1], next(iter(ln))[1]
                    if d0 + n0 <= cell or cell + 8 <= d0:
                        pass                                     # copies elsewhere in this frame
                    elif d0 <= cell and cell + 8 <= d0 + n0 and src:
                        for x in sorted(src):
                            good, why = self.value_ok(f, pc, x, cell - d0, None, 1)
                            if not good:
                                return False, 'memcpy %d source %s: %s' % (pc, x[:3], why)
                        found = True
                        continue
                    elif d0 <= cell and cell + 8 <= d0 + n0:
                        # the source pointer is loaded: the copied object is [[loc] + rel]
                        rel = cell - d0
                        lf = self.loaded_from(f, pc, 2)
                        if not lf:
                            return False, 'memcpy %d from an unknown source' % pc
                        for (lp, loc) in lf:
                            if loc[0] == 'arg':
                                if not self.arg_unchanged(f, lp, loc[1], loc[2]):
                                    return False, 'memcpy %d: pointer [r%d+%d] may change' % (pc, loc[1], loc[2])
                                # the copied object is an fmt::Arguments behind a shared
                                # reference: never written while referenced (premise T)
                                if not self.zero_at2(f, loc[1], loc[2], rel, 1):
                                    return False, 'memcpy %d from [[r%d+%d]+%d] <- %s' % (pc, loc[1], loc[2], rel, self.fail_reason)
                            elif loc[0] == 'fp':
                                ptrs = self.spill_values(f, lp, loc[1], 0)
                                if not ptrs:
                                    return False, 'memcpy %d: pointer cell %d unknown' % (pc, loc[1])
                                for p_ in sorted(ptrs):
                                    good, why = self.value_ok(f, pc, p_, rel, None, 1)
                                    if not good:
                                        return False, 'memcpy %d source: %s' % (pc, why)
                            else:
                                P = self.im.ro(loc[1] & 0xffffffffffffffff, 8)
                                w_ = self.im.ro((P + rel) & 0xffffffffffffffff, 8) if P is not None else None
                                n_ = self.im.ro((P + rel + 8) & 0xffffffffffffffff, 8) if P is not None else None
                                if w_ is None or not self.allowed(w_, n_):
                                    return False, 'memcpy %d from image pointer %#x' % (pc, loc[1])
                        found = True
                        continue
                    else:
                        return False, 'memcpy %d partly covers the cell' % pc
                elif self.frame_exposed_at(f, pc):
                    return False, 'memcpy %d with unknown destination or length' % pc
            elif kind in ('Call', 'CallX'):
                # P3: the callee reaches this frame only through a frame pointer it gets
                if self.call_may_write(f, pc, cell):
                    # an out-of-line constructor (Arguments::new_v1) that always writes exactly this
                    # cell, with 0, is the defining write
                    if kind == 'Call' and self.call_writes_zero(f, pc, cell):
                        self.arg_sites.add((f, at, cell))
                        found = True
                        continue
                    return False, 'call %d may write the cell' % pc
            elif kind == 'Store':
                base = self.reg_value(f, pc, d)
                if base is None:
                    # an unknown base is not a frame pointer of this frame unless derived from r10;
                    # reg_value returns None for unknown: be conservative only if it may be r10-derived
                    if self.maybe_frame(f, pc, d):
                        return False, 'store %d through an unknown frame pointer' % pc
                else:
                    n = w // 8
                    hits = [x for x in base if x[0] == 'fp' and x[1] + off < cell + 8 and cell < x[1] + off + n]
                    if hits:
                        exact = all(x[1] + off == cell for x in base if x[0] == 'fp') and n == 8 and len(base) == 1
                        if not exact:
                            return False, 'partial store %d' % pc
                        if form == 'StoreImm':
                            if imm != 0:
                                return False, 'store %d writes %d' % (pc, imm)
                            self.arg_sites.add((f, at, cell))
                        else:
                            v = self.reg_value(f, pc, s)
                            if v is not None and len(v) == 1 and next(iter(v))[0] == 'fp' and \
                                    self.stack_table_ok(f, at, next(iter(v))[1], cell + 8, start=pc):
                                self.table_sites.add((f, at, cell, ('stack', f, at, next(iter(v))[1]), pc))
                                self.arg_sites.add((f, at, cell))
                                found = True
                                continue
                            if v is not None and v and all(x[0] == 'const' and (x[1] == 0 or self.allowed(
                                    x[1], self.table_len(f, at, cell, store=pc))) for x in v):
                                for x in v:
                                    if x[1] != 0:
                                        # at: the call passing it on; pc: the store of the table
                                        self.table_sites.add((f, at, cell, x[1], pc))
                                self.arg_sites.add((f, at, cell))
                                found = True
                                continue
                            if v != {('const', 0)}:
                                src = self.loaded_from(f, pc, s)
                                if src is None:
                                    return False, 'store %d writes a non-zero or unknown value' % pc
                                for (lp, sx) in src:
                                    if sx[0] == 'fp':
                                        good, why = self.frame_cell_zero(f, lp, sx[1])
                                        if not good:
                                            return False, 'copy at %d: %s' % (pc, why)
                                    elif sx[0] == 'arg':
                                        if not (self.arg_unchanged(f, lp, sx[1], sx[2]) and self.zero_at(f, sx[1], sx[2], 1)):
                                            return False, 'copy at %d from param r%d <- %s' % (pc, sx[1], self.fail_reason)
                                    elif sx[0] == 'const':
                                        w_ = self.im.ro(sx[1] & 0xffffffffffffffff, 8)
                                        n_ = self.im.ro((sx[1] + 8) & 0xffffffffffffffff, 8)
                                        if w_ is None or not self.allowed(w_, n_):
                                            return False, 'copy at %d from image word %#x' % (pc, sx[1])
                                    else:
                                        return False, 'copy at %d from %s' % (pc, sx)
                        found = True
                        continue
            if pc == f:
                continue          # premise U: this path never wrote the cell, so it never reads it
            preds = self.preds(pc)
            if not preds:
                return False, 'no predecessor at %d' % pc
            for p in preds:
                todo.append((p, after_call, restricted))
            if len(seen) > 50000:
                return False, 'search too large'
        # no path writes the cell (and no call on them may): under premise U it is never read
        return True, 'ok' if found else 'never written (premise U)'

    def loaded_from(self, f, pc, reg):
        """If every definition of reg reaching pc is an 8-byte load (through moves) from a
        known location, return [(load pc, location)], location being ('fp', cell),
        ('arg', k, off) or ('const', address); else None."""
        out = []
        seen, todo = set(), [(pc, reg)]
        while todo:
            at, r = todo.pop()
            if (at, r) in seen:
                continue
            seen.add((at, r))
            ds = self.defs_of(f, at, r)
            if ds is None:
                return None
            for d in ds:
                if d[0] != 'def':
                    return None
                p = d[1]
                op, dd, s_, off, imm = self.im.ins[p]
                mn, kind, form, w, eff = self.im.op[op]
                if kind == 'Mov' and form == 'DstSrc' and w == 64:
                    todo.append((p, s_))
                    continue
                if kind == 'Mov' and form == 'DstImm' and imm == 0:
                    continue
                if kind != 'Load' or w != 64:
                    return None
                base = self.reg_value(f, p, s_)
                if base is None or len(base) != 1:
                    return None
                x = next(iter(base))
                if x[0] == 'fp':
                    out.append((p, ('fp', x[1] + off)))
                elif x[0] == 'arg':
                    out.append((p, ('arg', x[1], x[2] + off)))
                elif x[0] == 'const':
                    out.append((p, ('const', x[1] + off)))
                else:
                    return None
        return out

    def maybe_frame(self, f, pc, reg):
        """Could reg at pc hold a pointer into f's own frame? (P3: a frame pointer comes from
        r10 arithmetic, or from memory where f put one.)"""
        key = ('mf', f, pc, reg)
        if key in self.memo:
            return self.memo[key]
        seen, todo, res = set(), [(pc, reg)], False
        while todo and not res:
            at, r = todo.pop()
            if (at, r) in seen:
                continue
            seen.add((at, r))
            if r == 10:
                res = True
                break
            ds = self.defs_of(f, at, r)
            if ds is None:
                res = True
                break
            for d in ds:
                if d[0] in ('entry', 'call'):
                    continue             # a parameter or a return value never points into f's frame
                if d[0] != 'def':
                    res = True
                    break
                p = d[1]
                op, dd, s_, off, imm = self.im.ins[p]
                mn, kind, form, w, eff = self.im.op[op]
                if kind == 'Load':
                    base = self.reg_value(f, p, s_)
                    if base is not None and len(base) == 1 and next(iter(base))[0] == 'fp':
                        if self.own_cell_holds_fp(f, next(iter(base))[1] + off):
                            res = True
                            break
                    elif self.frame_pointer_leaked(f):
                        res = True
                        break
                    continue
                if op == 0x18 or (form == 'DstImm' and kind == 'Mov'):
                    continue
                if kind == 'Mov' and form == 'DstSrc':
                    todo.append((p, s_))
                    continue
                if form in ('DstImm', 'DstSrc', 'Dst'):
                    todo.append((p, dd))
                    if form == 'DstSrc':
                        todo.append((p, s_))
                    continue
                res = True
                break
        self.memo[key] = res
        return res

    def fp_stores(self, f):
        """Stores in f of a value that may point into f's frame: [(pc, base value, offset)]."""
        key = ('fpst', f)
        if key in self.memo:
            return self.memo[key]
        self.memo[key] = []
        out = []
        for pc in self.function_pcs(f):
            op, d, s, off, imm = self.im.ins[pc]
            mn, kind, form, w, eff = self.im.op[op]
            if kind == 'Store' and form != 'StoreImm' and w == 64:
                v = self.reg_value(f, pc, s)
                if (v is not None and any(x[0] == 'fp' for x in v)) or (v is None and self.maybe_frame(f, pc, s)):
                    out.append((pc, self.reg_value(f, pc, d), off))
        self.memo[key] = out
        return out

    def frame_pointer_leaked(self, f):
        """Does f store a pointer into its frame anywhere outside its own frame?"""
        for pc, base, off in self.fp_stores(f):
            if base is None or not all(x[0] == 'fp' for x in base):
                return True
        return False

    def own_cell_holds_fp(self, f, cell):
        for pc, base, off in self.fp_stores(f):
            if base is None or any(x[0] == 'fp' and x[1] + off == cell for x in base):
                return True
        return False

    def frame_pointer_spilled(self, f):
        return self.frame_pointer_leaked(f)

    def call_may_write(self, f, pc, cell):
        """Could the call at pc write f's 8-byte frame cell `cell`? A callee reaches f's frame only
        through a frame pointer it is given (P3, and no frame pointer of f leaked). Through such a
        pointer it writes, by its summary (direct calls, ipcp_ms.py), or anywhere at non-negative
        offsets from it (premise O: Rust objects are accessed from their start; the frame-top
        pointer of the stack-argument convention covers at most the 8 words below it)."""
        if self.frame_pointer_leaked(f):
            return True
        op, d, s, off, imm = self.im.ins[pc]
        kind = self.im.op[op][1]
        g = self.im.calls.get(pc) if kind == 'Call' else None
        sm = self.summ.get(g) if g is not None else None
        logs = (b'sol_log_', b'sol_log_64_', b'sol_log_compute_units_', b'sol_log_pubkey', b'sol_log_data')
        if kind == 'Call' and g is None and entry.image.hosts.get(imm & 0xffffffff) in logs:
            return False
        for k in range(1, 6):
            if kind == 'CallX' and k == (imm & 0xf):
                continue                         # the target register is not an argument
            v = self.reg_value(f, pc, k)
            if v is None:
                if self.maybe_frame(f, pc, k):
                    return True
                continue
            for x in v:
                if x[0] != 'fp':
                    continue
                below = (cell + 8 <= x[1]) if x[1] != 0 else (cell + 8 <= -64)
                if sm is None or sm.abs or k in sm.argx:
                    if not below:
                        return True
                    continue
                rel = cell - x[1]
                for (kk, o, n) in sm.may:
                    if kk == k and o < rel + 8 and rel < o + n:
                        return True
                for (kk, lo, hi) in sm.ranges:
                    if kk == k and lo < rel + 8 and rel < hi:
                        return True
        return False

    def frame_exposed_at(self, f, pc):
        """Could the call at pc reach f's frame: a frame pointer in r1-r5, or any frame pointer
        of f stored to memory before (it may be found there)."""
        for r in range(1, 6):
            v = self.reg_value(f, pc, r)
            if v is None:
                if self.maybe_frame(f, pc, r):
                    return True
            elif any(x[0] == 'fp' for x in v):
                return True
        return self.frame_pointer_spilled(f)

    def function_pcs(self, f):
        key = ('pcs', f)
        if key in self.memo:
            return self.memo[key]
        im = self.im
        seen, todo = set(), [f]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in im.starts:
                continue
            seen.add(pc)
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Exit':
                continue
            if kind == 'Call' and (im.calls.get(pc) in self.sinks or (pc not in im.calls and
                    entry.image.hosts.get(imm & 0xffffffff) in (b'abort', b'sol_panic_'))):
                continue                         # never returns: what follows is another function
            if kind == 'Jump':
                todo.append(pc + 1 + off)
            elif form in ('BranchImm', 'BranchReg'):
                todo += [pc + 1 + off, pc + 1]
            else:
                todo.append(pc + (2 if op == 0x18 else 1))
        self.memo[key] = seen
        return seen

    # --------------------------------------------------------------- the query
    def arg_unchanged(self, f, at, k, word=None):
        """Nothing in f writes the 8-byte word at [r_k + word] (entry value of r_k) before the
        call at `at`: no store through a value derived from r_k overlaps it, and no call that
        receives such a value may write it (direct calls by their write summary, ipcp_ms.py;
        any other call may)."""
        before = self.before(f, at)
        for pc in before:
            op, d, s, off, imm = self.im.ins[pc]
            mn, kind, form, w, eff = self.im.op[op]
            if kind == 'Store':
                v = self.reg_value(f, pc, d)
                if v is None:
                    if self.maybe_arg(f, pc, d, k):
                        return False
                    continue
                for x in v:
                    if x[0] == 'arg' and x[1] == k:
                        if word is None or (x[2] + off < word + 8 and word < x[2] + off + w // 8):
                            return False
            if kind in ('Call', 'CallX'):
                g = self.im.calls.get(pc) if kind == 'Call' else None
                sm = self.summ.get(g) if g is not None else None
                for r in range(1, 6):
                    v = self.reg_value(f, pc, r)
                    if v is None:
                        if self.maybe_arg(f, pc, r, k):
                            return False
                        continue
                    for x in v:
                        if x[0] != 'arg' or x[1] != k:
                            continue
                        if kind == 'Call' and g is None:
                            nm = entry.image.hosts.get(imm & 0xffffffff)
                            if nm in (b'sol_log_', b'sol_log_64_', b'sol_log_compute_units_', b'sol_log_pubkey',
                                      b'sol_log_data'):
                                continue
                            return False
                        if self.is_args_param(g, r):
                            continue                    # a shared &Arguments: never written (premise T)
                        if sm is None or sm.abs or r in sm.argx or word is None:
                            return False
                        rel = word - x[2]
                        if any(kk == r and o < rel + 8 and rel < o + n for (kk, o, n) in sm.may) or \
                                any(kk == r and lo < rel + 8 and rel < hi for (kk, lo, hi) in sm.ranges):
                            return False
        return True

    def before(self, f, at):
        """Instructions of f that may run before `at` in the same activation: those with a path
        to `at` (including `at` itself when it lies on a cycle)."""
        key = ('before', f, at)
        if key in self.memo:
            return self.memo[key]
        body = self.function_pcs(f)
        seen, todo = set(), list(self.preds(at))
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in body:
                continue
            seen.add(pc)
            todo.extend(self.preds(pc))      # the body filter keeps the walk inside f
        self.memo[key] = seen
        return seen

    def is_args_param(self, g, j, depth=0):
        """Does function g pass its parameter r_j unchanged as the Arguments of core::fmt::write
        (r3), directly or through direct callees? Then r_j is a shared reference to an
        fmt::Arguments, which nothing writes while it is referenced (premise T); the call writes
        nothing through it (and, by object bounds, nothing beyond it)."""
        if g is None or depth > 6:
            return False
        key = ('argsp', g, j)
        if key in self.memo:
            r = self.memo[key]
            return False if r is self.INPROGRESS else r
        self.memo[key] = self.INPROGRESS
        if not hasattr(self, '_write_fns'):
            from placeholder_scan import find_write
            self._write_fns = {w for w, K in find_write(self.im, self.owner)}
        res = False
        for pc in self.function_pcs(g):
            if pc not in self.im.calls:
                continue
            h = self.im.calls[pc]
            for m in range(1, 6):
                if self.reg_value(g, pc, m) != {('arg', j, 0)}:
                    continue
                if (h in self._write_fns and m == 3) or self.is_args_param(h, m, depth + 1):
                    res = True
                    break
            if res:
                break
        self.memo[key] = res
        return res

    def maybe_arg(self, f, pc, reg, k):
        """Could reg at pc hold a value derived from parameter r_k?"""
        key = ('ma', f, pc, reg, k)
        if key in self.memo:
            return self.memo[key]
        seen, todo, res = set(), [(pc, reg)], False
        while todo and not res:
            at, r = todo.pop()
            if (at, r) in seen:
                continue
            seen.add((at, r))
            ds = self.defs_of(f, at, r)
            if ds is None:
                res = True
                break
            for d in ds:
                if d[0] == 'entry':
                    if r == k:
                        res = True
                        break
                    continue
                if d[0] == 'call':
                    continue
                if d[0] != 'def':
                    res = True
                    break
                p = d[1]
                op, dd, s_, off, imm = self.im.ins[p]
                mn, kind, form, w, eff = self.im.op[op]
                if kind == 'Load' or op == 0x18 or (kind == 'Mov' and form == 'DstImm'):
                    continue
                if kind == 'Mov' and form == 'DstSrc':
                    todo.append((p, s_))
                    continue
                if form in ('DstImm', 'DstSrc', 'Dst'):
                    todo.append((p, dd))
                    if form == 'DstSrc':
                        todo.append((p, s_))
                    continue
                res = True
                break
        self.memo[key] = res
        return res

    # ------------------------------------------------------------ vtable origins
    def vtables_at(self, pc):
        """Vtable base addresses the method load feeding the CALLX at pc may read, or None if
        some origin is unknown. The target register's definitions (through moves and own-frame
        spills) must all be 8-byte loads [R + off]; R's values must all be vtable constants."""
        key = ('vt', pc)
        if key in self.memo:
            r = self.memo[key]
            return None if r is self.INPROGRESS else r
        self.memo[key] = self.INPROGRESS
        f = self.owner(pc)
        reg = self.im.ins[pc][4] & 0xf
        res = None
        loads = self._method_loads(f, pc, reg, 0)
        if loads is not None:
            out = set()
            for (lp, br, off) in loads:
                vals = self.val(f, lp, br, 0)
                if vals is None or not all(v[0] == 'const' and v[1] in self.vt_bases for v in vals):
                    out = None
                    break
                out |= {v[1] for v in vals}
            res = out
        self.memo[key] = res
        return res

    def _method_loads(self, f, at, reg, depth):
        if depth > 12:
            return None
        ds = self.defs_of(f, at, reg)
        if ds is None:
            return None
        out = []
        for d in ds:
            if d[0] != 'def':
                return None
            p = d[1]
            op, dd, s_, off, imm = self.im.ins[p]
            mn, kind, form, w, eff = self.im.op[op]
            if kind == 'Mov' and form == 'DstSrc' and w == 64:
                sub = self._method_loads(f, p, s_, depth + 1)
                if sub is None:
                    return None
                out += sub
            elif kind == 'Load' and w == 64:
                base = self.reg_value(f, p, s_)
                if base is not None and len(base) == 1 and next(iter(base))[0] == 'fp':
                    # a reload of a spilled method pointer: follow the stores to that cell
                    cell = next(iter(base))[1] + off
                    st = self._cell_stores(f, p, cell)
                    if st is None:
                        return None
                    for (sp, sreg) in st:
                        if sp in ('val', 'vals'):
                            return None
                        sub = self._method_loads(f, sp, sreg, depth + 1)
                        if sub is None:
                            return None
                        out += sub
                else:
                    out.append((p, s_, off))
            else:
                return None
        return out

    # ------------------------------------------------------------------ heap objects
    def allocators(self):
        """Functions that reference the heap start (the bump allocator keeps its position there):
        a call of one returns a fresh heap object, named by the call site."""
        if not hasattr(self, '_allocators'):
            out = set()
            for pc in self.im.starts:
                if self.im.ins[pc][0] == 0x18:
                    v = ((self.im.ins[pc + 1][4] & 0xffffffff) << 32) | (self.im.ins[pc][4] & 0xffffffff)
                    if v == 0x300000000:
                        out.add(self.owner(pc))
            self._allocators = out
        return self._allocators

    def call_result(self, c, depth):
        """Values r0 holds after the call at c: a fresh heap object for an allocator, or the
        values the callee returns (an object it allocated without storing into it is renamed
        after this call, where it gets initialized)."""
        g = self.im.calls.get(c)
        if g is None or depth > 24:
            return None
        if g in self.allocators():
            return {('heap', c, 0)}
        rv = self.ret_val(g, depth + 1)
        if rv is None:
            return None
        out = set()
        for x in rv:
            if x[0] == 'heap' and not self.heap_stores_any(x[1]):
                out.add(('heap', c, x[2]))
            else:
                out.add(x)
        return out

    def ret_val(self, g, depth):
        key = ('retv', g)
        if key in self.memo:
            r = self.memo[key]
            return None if r is self.INPROGRESS else r
        self.memo[key] = self.INPROGRESS
        out = set()
        for pc in self.function_pcs(g):
            if self.im.op[self.im.ins[pc][0]][1] == 'Exit':
                v = self.val(g, pc, 0, depth + 1)
                if v is None or any(x[0] == 'frame' for x in v):
                    out = None
                    break
                out |= v
        self.memo[key] = out
        return out

    def heap_window(self, A):
        """Stores of the allocating function from the allocation at A up to the first call or exit
        on each path: [(store pc, base values, offset, width, value register or immediate)], or None
        if a store there has an unknown base."""
        key = ('hwin', A)
        if key in self.memo:
            return self.memo[key]
        f = self.owner(A)
        body = self.function_pcs(f)
        out, seen, todo = [], set(), list(self.succs(A))
        bad = False
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in body:
                continue
            seen.add(pc)
            op, d, s_, off, imm = self.im.ins[pc]
            mn, kind, form, w, eff = self.im.op[op]
            if kind in ('Call', 'CallX', 'Exit'):
                continue
            if kind == 'Store':
                bv = self.val(f, pc, d, 0)
                if bv is None:
                    if d != 10:
                        bad = True
                        break
                else:
                    out.append((pc, bv, off, w, imm if form == 'StoreImm' else ('reg', s_)))
            todo.extend(self.succs(pc))
        res = None if bad else out
        self.memo[key] = res
        return res

    def heap_stores_any(self, A):
        win = self.heap_window(A)
        return bool(win) and any(any(x[0] == 'heap' and x[1] == A for x in bv) for (pc, bv, off, w, v) in win)

    def heap_field_stores(self, A, field, depth):
        """Premise H: a heap object's pointer-sized fields that hold vtables or code addresses are
        written while the allocating function initializes it, before the object is handed to any
        call or returned (Box::new, io::Error::_new). The values of field `field` of the object
        allocated at A are those such stores put there; None if there is none or one is unclear."""
        win = self.heap_window(A)
        if win is None:
            return None
        f = self.owner(A)
        out = set()
        for (pc, bv, off, w, v) in win:
            hits = [x for x in bv if x[0] == 'heap' and x[1] == A and x[2] + off < field + 8 and field < x[2] + off + w // 8]
            if not hits:
                continue
            if len(bv) != 1 or w != 64 or hits[0][2] + off != field:
                return None
            if isinstance(v, tuple):
                sub = self.val(f, pc, v[1], depth + 1)
                if sub is None:
                    return None
                out |= sub
            else:
                out.add(('const', v & 0xffffffffffffffff))
        return out or None

    def call_writes_zero(self, f, pc, cell):
        """Does the direct call at pc always write the 8-byte frame cell `cell` with 0, through a
        single frame-pointer argument, and nothing else overlapping it (by its write summary)?"""
        g = self.im.calls.get(pc)
        sm = self.summ.get(g) if g is not None else None
        if sm is None or sm.abs:
            return False
        hits = []
        for k in range(1, 6):
            v = self.reg_value(f, pc, k)
            if v is None:
                if self.maybe_frame(f, pc, k):
                    return False
                continue
            for x in v:
                if x[0] != 'fp':
                    continue
                if len(v) != 1 or k in sm.argx:
                    return False
                rel = cell - x[1]
                for (kk, o, n) in sm.may:
                    if kk == k and o < rel + 8 and rel < o + n:
                        hits.append((k, o, n))
                for (kk, lo, hi) in sm.ranges:
                    if kk == k and lo < rel + 8 and rel < hi:
                        return False
        if len(hits) != 1:
            return False
        k, o, n = hits[0]
        x = next(iter(self.reg_value(f, pc, k)))
        if o != cell - x[1] or n != 8 or (k, o, n) not in sm.must:
            return False
        vals = sm.may[(k, o, n)]
        if not isinstance(vals, frozenset):
            vals = self.arg_out_values(g, k, o, 0)
        return vals is not None and set(vals) == {0}

    def call_writes_cell(self, f, pc, cell):
        """For a direct call that writes exactly the 8-byte cell through a frame-pointer argument:
        (constant values it may store there, whether it always does); else None."""
        g = self.im.calls.get(pc)
        sm = self.summ.get(g) if g is not None else None
        if sm is None:
            return None
        for k in range(1, 6):
            v = self.reg_value(f, pc, k)
            if not v or len(v) != 1:
                continue
            x = next(iter(v))
            if x[0] != 'fp':
                continue
            key = (k, cell - x[1], 8)
            if key not in sm.may:
                continue
            must = key in sm.must
            if isinstance(sm.may[key], frozenset):
                return sm.may[key], must
            vals = self.arg_out_values(g, k, cell - x[1], 0)
            if vals is None:
                return None
            return frozenset(vals), must
        return None

    def arg_out_values(self, g, k, off, depth):
        """Constants function g may store at [r_k + off] (8 bytes) through its parameter r_k,
        directly or through direct callees it hands the pointer to; None if unknown."""
        key = ('out', g, k, off)
        if key in self.memo:
            r = self.memo[key]
            return None if r is self.INPROGRESS else r
        if depth > 12:
            return None
        self.memo[key] = self.INPROGRESS
        res = set()
        sm = self.summ.get(g)
        if sm is None or sm.abs or k in sm.argx:
            self.memo[key] = None
            return None
        for pc in self.function_pcs(g):
            op, d, s_, o2, imm = self.im.ins[pc]
            mn, kind, form, w, eff = self.im.op[op]
            if kind == 'Store':
                base = self.reg_value(g, pc, d)
                if base is None:
                    continue
                for x in base:
                    if x[0] == 'arg' and x[1] == k and x[2] + o2 < off + 8 and off < x[2] + o2 + w // 8:
                        if x[2] + o2 != off or w != 64:
                            self.memo[key] = None
                            return None
                        if form == 'StoreImm':
                            res.add(imm & 0xffffffffffffffff)
                        else:
                            vals = self.val(g, pc, s_, depth + 1)
                            if vals is None or any(v[0] != 'const' for v in vals):
                                self.memo[key] = None
                                return None
                            res |= {v[1] for v in vals}
            elif kind == 'Call' and pc in self.im.calls:
                for j in range(1, 6):
                    v = self.reg_value(g, pc, j)
                    if v and any(x[0] == 'arg' and x[1] == k for x in v):
                        for x in v:
                            if x[0] == 'arg' and x[1] == k:
                                sub = self.arg_out_values(self.im.calls[pc], j, off - x[2], depth + 1)
                                if sub is None:
                                    self.memo[key] = None
                                    return None
                                res |= sub
        self.memo[key] = res
        return res

    def arg_out_vals(self, g, k, off, depth):
        """Like arg_out_values, as value-domain tuples: constants and heap objects that function g
        may store at [r_k + off] (8 bytes) through its parameter r_k, directly or through direct
        callees it hands the pointer to; None if unknown (another value, an escape)."""
        key = ('outv', g, k, off)
        if key in self.memo:
            r = self.memo[key]
            return None if r is self.INPROGRESS else r
        if depth > 12:
            return None
        self.memo[key] = self.INPROGRESS
        res = set()
        sm = self.summ.get(g)
        if sm is None or sm.abs or k in sm.argx:
            self.memo[key] = None
            return None
        for pc in self.function_pcs(g):
            op, d, s_, o2, imm = self.im.ins[pc]
            mn, kind, form, w, eff = self.im.op[op]
            if kind == 'Store':
                base = self.reg_value(g, pc, d)
                if base is None:
                    continue
                for x in base:
                    if x[0] == 'arg' and x[1] == k and x[2] + o2 < off + 8 and off < x[2] + o2 + w // 8:
                        if x[2] + o2 != off or w != 64:
                            self.memo[key] = None
                            return None
                        if form == 'StoreImm':
                            res.add(('const', imm & 0xffffffffffffffff))
                        else:
                            vals = self.val(g, pc, s_, depth + 1)
                            if vals is None or any(v[0] not in ('const', 'heap') for v in vals):
                                self.memo[key] = None
                                return None
                            res |= vals
            elif kind == 'Call' and pc in self.im.calls:
                for j in range(1, 6):
                    v = self.reg_value(g, pc, j)
                    if v and any(x[0] == 'arg' and x[1] == k for x in v):
                        for x in v:
                            if x[0] == 'arg' and x[1] == k:
                                sub = self.arg_out_vals(self.im.calls[pc], j, off - x[2], depth + 1)
                                if sub is None:
                                    self.memo[key] = None
                                    return None
                                res |= sub
        self.memo[key] = res
        return res

    def call_writes_cell_vals(self, f, pc, cell):
        """call_writes_cell in the value domain (constants and heap objects)."""
        g = self.im.calls.get(pc)
        sm = self.summ.get(g) if g is not None else None
        if sm is None:
            return None
        for k in range(1, 6):
            v = self.reg_value(f, pc, k)
            if not v or len(v) != 1:
                continue
            x = next(iter(v))
            if x[0] != 'fp':
                continue
            key = (k, cell - x[1], 8)
            if key not in sm.may:
                continue
            must = key in sm.must
            if isinstance(sm.may[key], frozenset):
                return frozenset(('const', c & 0xffffffffffffffff) for c in sm.may[key]), must
            vals = self.arg_out_vals(g, k, cell - x[1], 0)
            if vals is None:
                return None
            return frozenset(vals), must
        return None

    def _cell_stores(self, f, at, cell):
        """Full 8-byte register stores to own-frame `cell` that reach `at`: [(pc, value reg)], and
        [('val', constants)] for direct calls whose summary writes the cell."""
        im = self.im
        out, seen, todo = [], set(), list(self.preds(at))
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc not in im.starts:
                return None
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(f, pc, d)
                if base is None:
                    if self.maybe_frame(f, pc, d):
                        return None
                elif any(x[0] == 'fp' and x[1] + off < cell + 8 and cell < x[1] + off + w // 8 for x in base):
                    if len(base) != 1 or w != 64 or form == 'StoreImm' or next(iter(base))[1] + off != cell:
                        return None
                    out.append((pc, s))
                    continue
            elif kind in ('Call', 'CallX') and self.call_may_write(f, pc, cell):
                cw = self.call_writes_cell_vals(f, pc, cell) if kind == 'Call' else None
                if cw is None:
                    self.why_unknown = 'call %d may write cell %d' % (pc, cell)
                    return None
                out.append(('vals', frozenset(cw[0])))
                if cw[1]:
                    continue                     # always written by the call: older stores are dead
            if pc == f:
                continue          # premise U: the frame is never read before this activation writes it
            if pc in self.entries:
                return None
            ps = self.preds(pc)
            if not ps:
                return None
            todo.extend(ps)
            if len(seen) > 20000:
                return None
        return out

    def val(self, f, at, reg, depth):
        """Values reg may hold just before `at`, as ('const', c) or ('frame', g, pc, off) (a
        pointer into g's frame, read as g's frame stood at pc), following loads through such
        pointers and parameters to every caller; None if unknown."""
        key = ('val', f, at, reg)
        if key in self.memo:
            r = self.memo[key]
            return None if r is self.INPROGRESS else r
        if depth > 24:
            return None
        self.memo[key] = self.INPROGRESS
        r = self._val(f, at, reg, depth)
        self.memo[key] = r
        return r

    def _val(self, f, at, reg, depth):
        ds = self.defs_of(f, at, reg)
        if ds is None:
            return None
        out = set()
        for d in ds:
            if d[0] == 'entry':
                if reg == 10:
                    out.add(('frame', f, at, 0))
                    continue
                if not 1 <= reg <= 5:
                    return None
                cs = self.callers_of(f)
                if cs is None:
                    # an argument function (premise A): r1 is the value of its entries
                    af = self.argfn_sites(f) if reg == 1 else None
                    if af is None:
                        return None
                    for h, c, E, via in af:
                        vals = self.spill_values_via(h, c, E, via)
                        if not vals:
                            return None
                        for x in vals:
                            if x[0] == 'const':
                                out.add(('const', x[1]))
                            elif x[0] == 'fp':
                                out.add(('frame', h, c, x[1]))
                            else:
                                return None
                    cs = [(c, self.owner(c)) for c in self.callers.get(f, [])]
                for c, g in cs:
                    if not self.reachable(c):
                        continue
                    if self.im.op[self.im.ins[c][0]][1] == 'CallX' and (self.im.ins[c][4] & 0xf) == reg:
                        continue
                    sub = self.val(g, c, reg, depth + 1)
                    if sub is None:
                        return None
                    out |= sub
                continue
            if d[0] == 'call' and reg == 0:
                hv = self.call_result(d[1], depth)
                if hv is None:
                    return None
                out |= hv
                continue
            if d[0] != 'def':
                return None
            p = d[1]
            op, dd, s_, off, imm = self.im.ins[p]
            mn, kind, form, w, eff = self.im.op[op]
            if op == 0x18:
                out.add(('const', ((self.im.ins[p + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)))
            elif kind == 'Mov' and form == 'DstSrc' and w == 64:
                if s_ == 10:
                    out.add(('frame', f, p, 0))
                else:
                    sub = self.val(f, p, s_, depth + 1)
                    if sub is None:
                        return None
                    out |= sub
            elif kind in ('Add', 'Sub') and form == 'DstImm' and w == 64:
                sub = self.val(f, p, dd, depth + 1)
                if sub is None:
                    return None
                delta = imm if kind == 'Add' else -imm
                for x in sub:
                    if x[0] == 'heap':
                        out.add(('heap', x[1], x[2] + delta))
                        continue
                    if x[0] != 'frame':
                        return None
                    out.add(('frame', x[1], x[2], x[3] + delta))
            elif kind == 'And' and form == 'DstImm' and w == 64 and imm < 0 and (-imm) & (-imm - 1) == 0 and -imm <= 16:
                # clearing the low tag bits of a tagged heap pointer
                sub = self.val(f, p, dd, depth + 1)
                if sub is None or any(x[0] != 'heap' for x in sub):
                    return None
                for x in sub:
                    out.add(('heap', x[1], x[2] & imm))
            elif kind == 'Load' and w == 64:
                base = self.val(f, p, s_, depth + 1)
                if base is None:
                    return None
                for b in base:
                    if b[0] == 'const':
                        wv = self.im.ro((b[1] + off) & 0xffffffffffffffff, 8)
                        if wv is None:
                            return None
                        out.add(('const', wv))
                    elif b[0] == 'heap':
                        st = self.heap_field_stores(b[1], b[2] + off, depth)
                        if st is None:
                            return None
                        out |= st
                    else:
                        g, gpc, x = b[1], b[2], b[3] + off
                        if g != f:
                            # read the caller's frame as it stood at the call; nothing in between
                            # may write it (direct calls by their summaries)
                            pass
                        st = self._cell_stores(g, gpc if g != f else p, x)
                        if st is None:
                            return None
                        for (sp, sreg) in st:
                            if sp in ('val', 'vals'):
                                out |= set(sreg) if sp == 'vals' else {('const', c & 0xffffffffffffffff) for c in sreg}
                                continue
                            sub = self.val(g, sp, sreg, depth + 1)
                            if sub is None:
                                return None
                            out |= sub
            else:
                return None
        return out

    def callers_of(self, f):
        """(call site, caller function) pairs, or None if dispatch callers cannot be bounded."""
        out = [(c, self.owner(c)) for c in self.callers.get(f, [])]
        if f in self.released:
            if f in self.loose:
                return None
            ks = self.vt_slot.get(f, set())
            if not ks or 0 in ks:
                return None
            mine = {b for b in self.vt_base_list if any(self.im.slot(self.im.ro(b + 8 * k, 8) or 0) == f for k in ks)}
            for pc in self.im.starts:
                op, d, s, off, imm = self.im.ins[pc]
                if self.im.op[op][1] != 'CallX' or not self.reachable(pc):
                    continue
                if self.callx_may_load_slot(pc, ks):
                    vts = self.vtables_at(pc)
                    if vts is not None and not (vts & mine):
                        continue                     # its vtables do not hold f
                    out.append((pc, self.owner(pc)))
        return out

    def callx_may_load_slot(self, pc, ks):
        """Could this CALLX's target come from an 8-byte load at offset 8k, k in ks? Follows the
        target register through moves and own-frame spills; anything else counts as possible."""
        f = self.owner(pc)
        reg = self.im.ins[pc][4] & 0xf
        return self._may_slot(f, pc, reg, ks, 0)

    def _may_slot(self, f, at, reg, ks, depth):
        if depth > 20:
            return True
        ds = self.defs_of(f, at, reg)
        if ds is None:
            return True
        for d in ds:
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

    def slot_escapes(self, k):
        """Can a value loaded by an 8-byte load at offset 8k leave the loading function's
        registers and own-frame spills (stored elsewhere, passed to a call, returned)?
        If not, no other code ever holds a slot-k method, so no call can put one into a frame
        cell (P1 and premise S': such a method is obtained only by that load)."""
        key = ('esc', k)
        if key in self.memo:
            return self.memo[key]
        self.memo[key] = True
        im = self.im
        for pc in im.starts:
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind != 'Load' or w != 64 or off != 8 * k or not self.reachable(pc):
                continue
            if self.load_escapes(self.owner(pc), pc, d):
                self.memo[key] = True
                self.escape_at = pc
                return True
        self.memo[key] = False
        return False

    def load_escapes(self, f, pc0, reg0):
        im = self.im
        start = pc0 + 1
        state = {start: (frozenset([reg0]), frozenset())}
        work = [start]
        visits = collections.Counter()
        while work:
            pc = work.pop()
            regs, cells = state[pc]
            while True:
                if pc not in im.starts:
                    return True
                visits[pc] += 1
                if visits[pc] > 200:
                    return True
                op, d, s, off, imm = im.ins[pc]
                mn, kind, form, w, eff = im.op[op]
                regs, cells = set(regs), set(cells)
                succ = None
                # Premise T1: a load instruction reads one static type. A value used as an
                # integer (arithmetic, comparison, byte swap) or as a data pointer is not a
                # code address, so this load never yields a method.
                if (kind == 'Load' and s in regs) or (kind == 'Store' and d in regs) \
                        or (form in ('BranchImm', 'BranchReg') and (d in regs or (form == 'BranchReg' and s in regs))) \
                        or (kind not in ('Mov', 'Load', 'Store', 'Call', 'CallX', 'Exit', 'Jump') and op != 0x18
                            and form in ('DstImm', 'DstSrc', 'Dst') and (d in regs or (form == 'DstSrc' and s in regs))) \
                        or (kind in ('EndianLE', 'EndianBE') and d in regs):
                    return False
                if kind == 'Store':
                    base = self.reg_value(f, pc, d)
                    n = w // 8
                    own = base is not None and len(base) == 1 and next(iter(base))[0] == 'fp'
                    tgt = (next(iter(base))[1] + off) if own else None
                    if own:
                        cells = {c for c in cells if not (c < tgt + n and tgt < c + 8)}
                    if form != 'StoreImm' and s in regs:
                        if not own or n != 8:
                            return True
                        cells.add(tgt)
                elif kind == 'Load':
                    base = self.reg_value(f, pc, s)
                    own = base is not None and len(base) == 1 and next(iter(base))[0] == 'fp'
                    regs.discard(d)
                    if own and (next(iter(base))[1] + off) in cells and w == 64:
                        regs.add(d)
                elif kind in ('Call', 'CallX'):
                    tgt_reg = (imm & 0xf) if kind == 'CallX' else None
                    if any(r in regs for r in range(1, 6) if r != tgt_reg):
                        return True
                    if cells:
                        for r in range(1, 6):
                            v = self.reg_value(f, pc, r)
                            if (v is None and self.maybe_frame(f, pc, r)) or (v and any(x[0] == 'fp' for x in v)):
                                return True     # a callee may read the spilled method
                    for r in range(0, 6):
                        regs.discard(r)
                    if kind == 'Call' and pc not in im.calls:
                        nm = entry.image.hosts.get(imm & 0xffffffff)
                        if nm in (b'abort', b'sol_panic_'):
                            succ = []
                elif kind == 'Exit':
                    if 0 in regs:
                        return True
                    succ = []
                elif kind == 'Mov' and form == 'DstSrc':
                    if s in regs:
                        regs.add(d)
                    else:
                        regs.discard(d)
                elif kind == 'Jump':
                    succ = [pc + 1 + off]
                elif form in ('BranchImm', 'BranchReg'):
                    succ = [pc + 1 + off, pc + 1]
                elif op == 0x18 or form in ('DstImm', 'DstSrc', 'Dst'):
                    regs.discard(d)              # P1: arithmetic never yields a code address
                if succ is None:
                    succ = [pc + (2 if op == 0x18 else 1)]
                if not regs and not cells:
                    break
                fr = (frozenset(regs), frozenset(cells))
                nxt = []
                for v in succ:
                    old = state.get(v)
                    new = fr if old is None else (old[0] | fr[0], old[1] | fr[1])
                    if old != new:
                        state[v] = new
                        nxt.append(v)
                if len(nxt) == 1 and len(succ) == 1:
                    pc = nxt[0]
                    regs, cells = state[pc]
                    continue
                work.extend(nxt)
                break
        return False

    def _spill_may_slot(self, f, at, cell, ks, depth):
        im = self.im
        seen, todo = set(), list(self.preds(at))
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if kind == 'Store':
                base = self.reg_value(f, pc, d)
                if base is None:
                    if self.maybe_frame(f, pc, d) and form != 'StoreImm' and self._may_slot(f, pc, s, ks, depth + 1):
                        return True
                elif any(x[0] == 'fp' and x[1] + off < cell + 8 and cell < x[1] + off + w // 8 for x in base):
                    if form == 'StoreImm':
                        continue
                    if self._may_slot(f, pc, s, ks, depth + 1):
                        return True
                    continue
            # Premise S'' (slot_reach_check.py): a vtable method address is loaded from its slot
            # for an immediate dynamic call and stays in the caller's registers and own spills,
            # so no call can leave one in this cell.
            if pc == f:
                return True
            todo.extend(self.preds(pc))
            if len(seen) > 50000:
                return True
        return False

    # ------------------------------------------------ argument functions (premise A)
    def reads_regs(self, pc):
        op, d, s_, off, imm = self.im.ins[pc]
        mn, kind, form, w, eff = self.im.op[op]
        if kind == 'Exit':
            return {0}
        if kind == 'Call':
            return {1, 2, 3, 4, 5}
        if kind == 'CallX':
            return {1, 2, 3, 4, 5, imm & 0xf, d}
        if kind == 'Store':
            return {d} if form == 'StoreImm' else {d, s_}
        if kind == 'Load':
            return {s_}
        if op == 0x18 or (kind == 'Mov' and form == 'DstImm'):
            return set()
        if kind == 'Mov':
            return {s_}
        if form in ('BranchImm',):
            return {d}
        if form in ('BranchReg',):
            return {d, s_}
        if kind == 'Jump':
            return set()
        return {d, s_} if form == 'DstSrc' else {d}

    def writes_reg(self, pc):
        op, d, s_, off, imm = self.im.ins[pc]
        mn, kind, form, w, eff = self.im.op[op]
        if kind in ('Call', 'CallX'):
            return {0, 1, 2, 3, 4, 5}
        if kind in ('Store', 'Exit', 'Jump') or form in ('BranchImm', 'BranchReg'):
            return set()
        return {d}

    def reg_read_later(self, f, start, reg):
        """Could some path from `start` (excluded) read reg before writing it?"""
        body = self.function_pcs(f)
        seen, todo = set(), list(self.succs(start))
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in body:
                continue
            seen.add(pc)
            if reg in self.reads_regs(pc):
                return True
            if reg in self.writes_reg(pc):
                continue
            todo.extend(self.succs(pc))
        return False

    def argfn_sites(self, f):
        """Premise A: a code address that is materialized only as the formatter of fmt::Argument
        entries (each LDDW of it is stored by an 8-byte store into its function's frame, and
        used for nothing else) is called only by core::fmt::write's argument loop, which passes
        the entry's value (at +0) in r1. The formatting happens inside a later call of the
        materializing function h that can reach h's frame. Returns [(h, call, entry cell)], or
        None when f is also named by data words or vtables, or an LDDW of it has another use."""
        key = ('argfn', f)
        if key in self.memo:
            return self.memo[key]
        self.memo[key] = None
        im = self.im
        if f in self.vt_slot or f in self.loose_data:
            return None
        out = []
        for p in self.lddw_of.get(f, ()):
            if not self.reachable(p):
                continue
            h = self.owner(p)
            d = im.ins[p][1]
            q, store = p + 2, None
            while q in im.starts and q < p + 48:
                op, dd, s_, off, imm = im.ins[q]
                mn, kind, form, w, eff = im.op[op]
                if kind == 'Store' and form != 'StoreImm' and s_ == d:
                    store = q
                    break
                if d in self.reads_regs(q) or d in self.writes_reg(q) or kind in ('Call', 'CallX', 'Exit', 'Jump') \
                        or form in ('BranchImm', 'BranchReg'):
                    return None
                q += 2 if op == 0x18 else 1
            if store is None:
                return None
            op, dd, s_, off, imm = im.ins[store]
            if im.op[op][3] != 64:
                return None
            base = self.reg_value(h, store, dd)
            if base is None or len(base) != 1 or next(iter(base))[0] != 'fp':
                return None
            if self.reg_read_later(h, store, d):
                return None
            E = next(iter(base))[1] + off - 8
            leaked = self.frame_pointer_leaked(h)
            for c in sorted(self.forward_set(h, store)):
                kind = im.op[im.ins[c][0]][1]
                if kind not in ('Call', 'CallX'):
                    continue
                if kind == 'Call' and c not in im.calls:
                    continue                                 # syscalls do not format
                if not (leaked or self.frame_exposed_at(h, c)):
                    continue
                # the entry still names f at this call (the slots may be reused for other entries)
                fv = self.spill_values(h, c, E + 8, 0)
                if fv is not None and not any(x[0] == 'const' and self.im.slot(x[1]) == f for x in fv):
                    continue
                # and lies in an argument array: a frame cell holds a pointer to the array and
                # the next cell its constant length (the args field of an Arguments)
                if not self.in_args_array(h, c, E):
                    return None
                out.append((h, c, E, store))
        self.memo[key] = out
        return out

    def in_args_array(self, h, c, E):
        key = ('inargs', h, c, E)
        if key in self.memo:
            return self.memo[key]
        res = False
        cells = set()
        for pc in self.function_pcs(h):
            op, d, s_, off, imm = self.im.ins[pc]
            mn, kind, form, w, eff = self.im.op[op]
            if kind == 'Store' and w == 64 and d == 10:
                cells.add(off)
        for P in sorted(cells):
            if P + 8 not in cells:
                continue
            v = self.spill_values(h, c, P, 0)
            if not v or len(v) != 1 or next(iter(v))[0] != 'fp':
                continue
            base = next(iter(v))[1]
            n = self.spill_values(h, c, P + 8, 0)
            if not n or len(n) != 1 or next(iter(n))[0] != 'const':
                continue
            n = next(iter(n))[1]
            if base <= E < base + 16 * n and (E - base) % 16 == 0:
                res = True
                break
        self.memo[key] = res
        return res

    def pointee_unchanged(self, g, at):
        """Nothing g runs before `at` can write memory outside g's own frame: stores go to g's
        frame, and calls write only g's frame (by their summaries), or are log syscalls. An
        object g reaches through a parameter lies outside g's frame (frame discipline)."""
        logs = (b'sol_log_', b'sol_log_64_', b'sol_log_compute_units_', b'sol_log_pubkey', b'sol_log_data')
        for pc in self.before(g, at):
            op, d, s_, off, imm = self.im.ins[pc]
            mn, kind, form, w, eff = self.im.op[op]
            if kind == 'Store':
                base = self.reg_value(g, pc, d)
                if base is None or any(x[0] != 'fp' for x in base):
                    return False
            elif kind == 'CallX':
                return False
            elif kind == 'Call':
                if pc not in self.im.calls:
                    nm = entry.image.hosts.get(imm & 0xffffffff)
                    if nm in logs:
                        continue
                    if pc in self.memsys:
                        v = self.reg_value(g, pc, 1)
                        if v is not None and all(x[0] == 'fp' for x in v):
                            continue
                    return False
                sm = self.summ.get(self.im.calls[pc])
                if sm is None or sm.abs:
                    return False
                for j in range(1, 6):
                    v = self.reg_value(g, pc, j)
                    if v is not None and all(x[0] in ('fp', 'const') for x in v):
                        continue
                    if j in sm.argx or any(kk == j for (kk, o, n) in sm.may) or \
                            any(kk == j for (kk, lo, hi) in sm.ranges):
                        return False
        return True

    def value_ok(self, g, c, x, off, via=None, depth=0):
        """The word at [x + off] (x a symbolic value at call c in g) is 0 or allowed."""
        if x[0] == 'const' and x[1] < 0x100000000:
            # a null (or other unmapped low) pointer: reading through it faults, so no
            # execution reaches write with an Arguments read from there (Option<&_> = None)
            return True, None
        if x[0] == 'const':
            w = self.im.ro((x[1] + off) & 0xffffffffffffffff, 8)
            n_ = self.im.ro((x[1] + off + 8) & 0xffffffffffffffff, 8)
            if w is None or not self.allowed(w, n_):
                return False, 'at %d: constant Arguments %#x has %s' % (c, x[1], w)
            return True, None
        if x[0] == 'fp':
            good, why = self.frame_cell_zero(g, c, x[1] + off, via=via)
            return (True, None) if good else (False, 'at %d (f%d): %s' % (c, g, why))
        if x[0] == 'arg':
            if not self.arg_unchanged(g, c, x[1], x[2] + off):
                return False, 'param r%d of f%d may be written before the call at %d' % (x[1], g, c)
            if not self.zero_at(g, x[1], x[2] + off, depth + 1):
                return False, self.fail_reason or 'via param r%d of f%d at call %d' % (x[1], g, c)
            return True, None
        if x[0] == 'ld':
            # [[r_k + o] + off]: the pointer word is unchanged from the entry to its load, and
            # the Arguments behind it is never written while referenced (premise T)
            if not self.arg_unchanged(g, x[3], x[1], x[2]):
                return False, 'param r%d of f%d: word %d may be written before the load at %d' % (x[1], g, x[2], x[3])
            if not self.zero_atn(g, x[1], (x[2], off), depth + 1):
                return False, self.fail_reason or 'via [[r%d+%d]] of f%d' % (x[1], x[2], g)
            return True, None
        return False, 'at %d: %s' % (c, x)

    def path_ok(self, g, c, x, offs, via=None, depth=0):
        """The word reached from value x (at call c in g) along offs is 0 or allowed: for offs
        (o1, ..., on), the word at [...[[x + o1] + o2]... + on]. Objects past the first are
        reached through shared references (PanicInfo, &Arguments cells, Arguments): never
        written while referenced (premise T)."""
        if len(offs) == 1:
            return self.value_ok(g, c, x, offs[0], via, depth)
        if len(offs) > 4:
            return False, 'pointer path too long at %d' % c
        if x[0] == 'const' and x[1] < 0x100000000:
            return True, None                       # dereferencing it faults (see value_ok)
        if x[0] == 'const':
            P = self.im.ro((x[1] + offs[0]) & 0xffffffffffffffff, 8)
            if P is None:
                return False, 'at %d: image pointer at %#x' % (c, x[1] + offs[0])
            return self.path_ok(g, c, ('const', P), offs[1:], None, depth)
        if x[0] == 'fp':
            ptrs = self.spill_values(g, c, x[1] + offs[0], 0)
            if not ptrs:
                return False, 'at %d (f%d): pointer cell %d unknown' % (c, g, x[1] + offs[0])
            for p_ in sorted(ptrs):
                good, why = self.path_ok(g, c, p_, offs[1:], None, depth)
                if not good:
                    return False, why
            return True, None
        if x[0] == 'arg':
            if not self.arg_unchanged(g, c, x[1], x[2] + offs[0]):
                return False, 'param r%d of f%d may be written before the call at %d' % (x[1], g, c)
            if not self.zero_atn(g, x[1], (x[2] + offs[0],) + tuple(offs[1:]), depth + 1):
                return False, self.fail_reason or 'via param r%d of f%d at call %d' % (x[1], g, c)
            return True, None
        if x[0] == 'ld':
            if not self.arg_unchanged(g, x[3], x[1], x[2]):
                return False, 'param r%d of f%d: word %d may be written before the load at %d' % (x[1], g, x[2], x[3])
            if not self.zero_atn(g, x[1], (x[2],) + tuple(offs), depth + 1):
                return False, self.fail_reason or 'via [[r%d+%d]] of f%d' % (x[1], x[2], g)
            return True, None
        return False, 'at %d: %s' % (c, x)

    def zero_at2(self, f, k, off1, off2, depth=0):
        return self.zero_atn(f, k, (off1, off2), depth)

    def zero_atn(self, f, k, offs, depth=0):
        """The word reached from r_k along offs (see path_ok) is 0 or allowed at every reachable
        entry of f."""
        offs = tuple(offs)
        if len(offs) == 1:
            return self.zero_at(f, k, offs[0], depth)
        key = ('qn', f, k, offs)
        if key in self.memo:
            r = self.memo[key]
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
        for c, g in cs:
            if not self.reachable(c):
                continue
            if self.im.op[self.im.ins[c][0]][1] == 'CallX' and (self.im.ins[c][4] & 0xf) == k:
                continue
            groups = self.value_groups(g, c, k)
            if any(v is None or not v for via, v in groups):
                self.fail_reason = 'r%d at %d (in f%d) unknown' % (k, c, g)
                ok = False
                break
            for via, vs in groups:
                for x in sorted(vs):
                    good, why = self.path_ok(g, c, x, offs, via, depth)
                    if not good:
                        self.fail_reason = why
                        ok = False
                        break
                if not ok:
                    break
            if not ok:
                break
            self.trail.append((c, g, 'path r%d %s' % (k, offs)))
        if ok:
            for h, c, E, via in af:
                vals = self.spill_values_via(h, c, E, via)
                if not vals:
                    self.fail_reason = 'argument value cell %d of f%d unknown at %d' % (E, h, c)
                    ok = False
                    break
                for x in sorted(vals):
                    good, why = self.path_ok(h, c, x, offs, None, depth)
                    if not good:
                        self.fail_reason = why
                        ok = False
                        break
                if not ok:
                    break
                self.trail.append((c, h, 'argument entry %d' % E))
        self.memo[key] = ok
        return ok

    def zero_at(self, f, k, off, depth=0):
        """The 8-byte word at [r_k + off] is 0 at every reachable entry of f."""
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
                else:
                    self.fail_reason = 'at %d: %s' % (c, x)
                    ok = False
                    break
            if not ok:
                break
            self.trail.append((c, g, sorted(v)))
        self.memo[key] = ok
        return ok


def prove(name):
    p = Prover(name)
    writes = find_write(p.im, p.owner)
    res = []
    for w, K in writes:
        stride = None
        for pc in sorted(p.function_pcs(w)):
            op, d, s_, off, imm = p.im.ins[pc]
            mn, kind, form, ww, eff = p.im.op[op]
            if kind == 'Mul' and form == 'DstImm' and imm in (48, 56):
                stride = imm
                break
        if stride is not None:
            p.layout = p.placeholder_layout(w, stride)
            if p.layout is None:
                res.append(dict(write=w, field=K, layout=None, tables_known=False, wp_implied=False, dead_spec=False,
                                reason='spec entry layout not derived from write', trail=[]))
                continue
        if not p.reachable(w):
            res.append(dict(write=w, field=K, reachable=False))
            continue
        p.fail_reason = None
        p.trail = []
        ok = p.zero_at(w, 3, K)
        wp = ok and not any(t.get('counts') for t in p.tables.values())
        res.append(dict(write=w, field=K, layout=p.layout, tables_known=ok, wp_implied=wp, dead_spec=ok and not p.tables,
                        table_sites=sorted([list(t) for t in p.table_sites]),
                        arg_sites=sorted([list(t) for t in p.arg_sites]),
                        tables={(hex(a) if isinstance(a, int) else str(a)): t for a, t in p.tables.items()},
                        reason=p.fail_reason if not ok else None,
                        trail=[[c, g, str(v)] for c, g, v in p.trail][:40]))
    return res


def main():
    names = sys.argv[1:]
    out = {}
    for n in names:
        out[n] = prove(n)
        print(n, [(r['write'], 'wp' if r.get('wp_implied') else ('known' if r.get('tables_known') else '-'),
                   'dead' if r.get('dead_spec') else '',
                   len(r.get('tables') or {}), r.get('reason')) for r in out[n]], flush=True)
        (M / 'relocated/out7/specdead' ).mkdir(exist_ok=True)
        (M / 'relocated/out7/specdead' / (n + '.json')).write_text(json.dumps(out[n], indent=1) + '\n')


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
