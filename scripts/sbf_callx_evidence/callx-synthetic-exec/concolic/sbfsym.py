"""Concolic replay of a recorded SBF trace.

A trace (`.regs`: r0..r10 and pc before every step of the target program) is
replayed against a byte-level memory model of the VM. Registers always come
from the trace. Memory starts from the serialized input of the fixture, the
image and zeroed stack/heap; stores and modeled syscalls update it. A load
that disagrees with the trace (an unmodeled syscall or CPI wrote there) takes
the trace value and drops any symbolic bytes it read ("healing").

Symbolic inputs are the instruction data and the data of every account the
fixture constructs (runtime-provided accounts stay concrete). Each such byte
is an 8-bit z3 variable. Symbolic values flow through registers and memory;
a branch whose operands are symbolic records its condition as taken, and a
symbolic address, length or syscall input that the path depends on is pinned
to its recorded value. Solving the recorded prefix with one condition
negated gives input bytes for a run that takes the other direction.

The engine only proposes inputs. Every proposal is replayed by the unmodified
LiteSVM replayer and checked by the frozen worker before it counts."""
import json, struct, sys, os
from pathlib import Path
import numpy as np
import z3

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
MP = ROOT.parent / 'callx-memory-paths'
_cwd = os.getcwd()
os.chdir(MP); sys.path.append(str(MP))
import entry  # noqa: E402
os.chdir(_cwd)
hosts = {k: v.decode() for k, v in entry.image.hosts.items()}

INPUT = 0x400000000
MAX_PERMITTED_DATA_INCREASE = 10240
MASK = (1 << 64) - 1
ALPHABET = '123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'


def b58(s):
    n = 0
    for c in s:
        n = n * 58 + ALPHABET.index(c)
    return n.to_bytes(32, 'big')


def b58e(b):
    n, out = int.from_bytes(b, 'big'), ''
    while n:
        n, r = divmod(n, 58)
        out = ALPHABET[r] + out
    return '1' * (len(b) - len(b.lstrip(b'\0'))) + out


def sx32(v):
    v &= 0xffffffff
    return (v - (1 << 32) if v >> 31 else v) & MASK


def vars_of(e, memo):
    """Input variables of e. The memo keeps every expression it describes
    alive: z3 reuses the id of a freed AST, so an id alone is not a key."""
    k = e.get_id()
    hit = memo.get(k)
    if hit is not None:
        return hit[1]
    stack = [(e, False)]
    while stack:
        x, done = stack.pop()
        xid = x.get_id()
        if xid in memo:
            continue
        if done:
            if z3.is_const(x) and x.decl().kind() == z3.Z3_OP_UNINTERPRETED:
                memo[xid] = (x, frozenset([x.decl().name()]))
            else:
                acc = frozenset()
                for ch in x.children():
                    acc |= memo[ch.get_id()][1]
                memo[xid] = (x, acc)
        else:
            stack.append((x, True))
            for ch in x.children():
                if ch.get_id() not in memo:
                    stack.append((ch, False))
    return memo[k][1]


def is_length(name):
    return name[0] in 'nq'


def load_trace(regs_path):
    a = np.fromfile(regs_path, dtype='<u8')
    return a.reshape(-1, 12)


class Layout:
    """Serialized parameters (aligned loaders) of one fixture.

    Runtime-provided ("known") accounts keep their real data, which the
    fixture may not hold; their data length is read from the trace, where the
    entrypoint deserializer loads it."""

    def __init__(self, fixture, program_id, trace_loads, runtime=frozenset(), extra=False, lengths=False,
                 privileged=False):
        accts = fixture['accounts']
        signers = {b58(x['key']) for x in accts if x['signer']}
        payer = b58(fixture['payer'])
        self.runtime = set()     # positions whose account the runtime provides
        buf = bytearray(struct.pack('<Q', len(accts)))
        self.symbolic = {}       # address -> (name, region, index, offset)
        self.unknown = []        # (lo, hi) byte ranges whose content we do not know
        self.accounts = []       # per position: dict(start, data, len, dup)
        first = {}
        for i, a in enumerate(accts):
            key = b58(a['key'])
            start = INPUT + len(buf)
            if key in first:
                buf += bytes([first[key]]) + bytes(7)
                self.accounts.append(dict(start=start, dup=first[key]))
                continue
            first[key] = i
            data = bytes.fromhex(a['data'])
            # The replayer keeps the runtime's own account for known and
            # protected keys (builtins, sysvars, the program, the payer, ...).
            # The deserializer's load of the data length tells them apart.
            dlen = trace_loads.get(start + 80, len(data))
            provided = a['known'] or i in runtime or dlen != len(data) or key in (payer, b58(program_id))
            if provided:
                self.runtime.add(i)
            buf += bytes([0xff, int(a['signer']), int(a['writable']), int(a['executable'])]) + bytes(4)
            buf += key + b58(a['owner']) + struct.pack('<QQ', a['lamports'], dlen)
            dstart = INPUT + len(buf)
            # The message merges signer/writable flags per key, newer runtimes
            # store the original data length in the padding, and the fee payer
            # has paid fees: leave those bytes to the trace.
            self.unknown.append((start + 1, start + 8))
            if key == payer:
                self.unknown.append((start + 72, start + 80))
            if provided:
                buf += bytes(dlen)
                self.unknown.append((start, dstart + dlen))
            else:
                buf += data
                for o in range(dlen):
                    self.symbolic[dstart + o] = ('a%d_%d' % (i, o), 'account', i, o)
                if lengths:
                    for o in range(8):
                        self.symbolic[start + 80 + o] = ('n%d_%d' % (i, o), 'length', i, o)
                if extra:
                    # Key (unless it signs), owner and lamports of an account
                    # the fixture constructs.
                    if key not in signers or privileged:
                        # A signer's key only in privileged mode: a run that
                        # needs another key to sign is conditional on it.
                        for o in range(32):
                            self.symbolic[start + 8 + o] = ('k%d_%d' % (i, o), 'key', i, o)
                    for o in range(32):
                        self.symbolic[start + 40 + o] = ('o%d_%d' % (i, o), 'owner', i, o)
                    for o in range(8):
                        self.symbolic[start + 72 + o] = ('l%d_%d' % (i, o), 'lamports', i, o)
            buf += bytes(MAX_PERMITTED_DATA_INCREASE + (-dlen) % 8)
            buf += struct.pack('<Q', 0)        # rent epoch
            self.unknown.append((INPUT + len(buf) - 8, INPUT + len(buf)))
            self.accounts.append(dict(start=start, data=dstart, len=dlen, dup=None, known=provided, key=key))
        ix = bytes.fromhex(fixture['data'])
        if lengths:
            for o in range(8):
                self.symbolic[INPUT + len(buf) + o] = ('q_%d' % o, 'ix_length', None, o)
        buf += struct.pack('<Q', len(ix))
        ixstart = INPUT + len(buf)
        buf += ix
        for o in range(len(ix)):
            self.symbolic[ixstart + o] = ('ix_%d' % o, 'data', None, o)
        buf += b58(program_id)
        self.buffer = bytes(buf)
        self.ix_start = ixstart


class Memory:
    """Byte memory of the regions a program touches. Unknown bytes read as
    whatever the trace says on first load."""

    def __init__(self, im, layout):
        self.pages = {}
        self.known = {}          # page -> bytearray of 0/1 flags (1 = we know the byte)
        for lo, hi, immutable, data in im.regions:
            self._put(lo, data, True)
        self._put(INPUT, layout.buffer, True)
        for lo, hi in layout.unknown:
            self._mark(lo, hi - lo, False)

    PAGE = 1 << 16

    def _page(self, p):
        pg = self.pages.get(p)
        if pg is None:
            pg = self.pages[p] = bytearray(self.PAGE)
            # Stack and heap start zeroed; other regions start unknown.
            region = (p * self.PAGE) >> 32
            self.known[p] = bytearray(b'\x01' * self.PAGE if region in (2, 3) else self.PAGE)
        return pg

    def _put(self, addr, data, known):
        o = 0
        while o < len(data):
            p, off = divmod(addr + o, self.PAGE)
            n = min(len(data) - o, self.PAGE - off)
            self._page(p)[off:off + n] = data[o:o + n]
            self.known[p][off:off + n] = (b'\x01' if known else b'\x00') * n
            o += n

    def _mark(self, addr, n, known):
        o = 0
        while o < n:
            p, off = divmod(addr + o, self.PAGE)
            k = min(n - o, self.PAGE - off)
            self._page(p)
            self.known[p][off:off + k] = (b'\x01' if known else b'\x00') * k
            o += k

    def read(self, addr, n):
        """(bytes, all_known)"""
        out, known = bytearray(), True
        o = 0
        while o < n:
            p, off = divmod(addr + o, self.PAGE)
            k = min(n - o, self.PAGE - off)
            pg = self._page(p)
            out += pg[off:off + k]
            if known and 0 in self.known[p][off:off + k]:
                known = False
            o += k
        return bytes(out), known

    def write(self, addr, data):
        self._put(addr, data, True)

    def forget(self, addr, n):
        self._mark(addr, n, False)


class Concolic:
    def __init__(self, name, fixture, regs, program_id, symbolic=True, limit=None, _image=None, _loads=None, extra=False,
                 lengths=False, privileged=False):
        self.name = name
        self.im = im = _image or entry.Image(name)
        self.v3 = im.v == 3
        self.R = regs
        loads = _loads
        if loads is None:
            loads = {}
            P = regs[:, 11]
            # The first 8-byte load at each input address, which for an
            # account's length field is the deserializer's.
            for t in range(min(len(regs) - 1, 400000)):
                pc = int(P[t])
                op, d, s, off, imm = im.ins[pc]
                if op == 0x79:
                    a = (int(regs[t, s]) + off) & MASK
                    if a >> 32 == 4 and a not in loads:
                        loads[a] = int(regs[t + 1, d])
        self.fixture, self.program_id, self.loads = fixture, program_id, loads
        runtime = set()
        if symbolic:
            # First pass without symbols: an account whose record disagrees
            # with the trace is one the runtime provides.
            probe = Concolic(name, fixture, regs, program_id, symbolic=False, limit=limit, _image=im, _loads=loads)
            probe.run()
            for a_lo, a_hi, pos in probe.account_ranges():
                if any(a_lo <= int(h[2], 16) < a_hi for h in probe.heal_log_all):
                    runtime.add(pos)
        self.layout = Layout(fixture, program_id, loads, frozenset(runtime), extra=extra and symbolic,
                             lengths=lengths and symbolic, privileged=privileged and symbolic)
        self.memo = {}
        self.layout_pins = 0
        self.mem = Memory(im, self.layout)
        self.symbolic = symbolic
        self.vars = {}
        self.shadow = {}         # addr -> (expr, byte index, concrete byte)
        if symbolic:
            for a, (nm, region, idx, o) in self.layout.symbolic.items():
                v = self.vars[nm] = z3.BitVec(nm, 8)
                self.shadow[a] = (v, 0, self.layout.buffer[a - INPUT])
        self.sym = [None] * 11
        self.frames = []
        self.stack = None        # return sites of the live frames, innermost first
        self.branches = []       # (step, pc, condition as taken, other successor)
        self.pins = []           # (step, constraint)
        self.heals = 0
        self.heal_log = []
        self.heal_log_all = []
        self.heal_after_unmodeled = 0
        self.unmodeled = []      # (step, syscall)
        self.semantic_mismatch = []
        self.limit = limit
        self.validate = None
        self.steps = 0
        self.ended = None

    def account_ranges(self):
        """(lo, hi, position) of every non-duplicate account record."""
        out = []
        for i, a in enumerate(self.layout.accounts):
            if a.get('dup') is None:
                out.append((a['start'], a['data'] + a['len'] + MAX_PERMITTED_DATA_INCREASE + 16, i))
        return out

    # ---- helpers -----------------------------------------------------------
    def _pin(self, t, expr, value, width=64):
        if expr is not None:
            # An address or length computed only from data lengths places
            # the serialized input; the runtime recomputes it for any new
            # length, so it is not a condition of the path.
            if all(is_length(v) for v in vars_of(expr, self.memo)):
                self.layout_pins += 1
                return
            self.pins.append((t, expr == z3.BitVecVal(value & ((1 << width) - 1), width)))

    def _sym_bytes(self, addr, n):
        sh = self.shadow
        return [sh.get(addr + i) for i in range(n)]

    def _assemble(self, parts, conc, n):
        """Expression for n little-endian bytes, given shadow entries."""
        e0 = parts[0]
        if e0 is not None and e0[1] == 0 and all(parts[i] is not None and parts[i][0] is e0[0] and parts[i][1] == i for i in range(n)):
            w = e0[0].size()
            if w == 8 * n:
                return e0[0]
            if w > 8 * n:
                return z3.Extract(8 * n - 1, 0, e0[0])
        pieces = []
        for i in range(n - 1, -1, -1):
            p = parts[i]
            if p is None:
                pieces.append(z3.BitVecVal((conc >> (8 * i)) & 0xff, 8))
            else:
                e, k, _ = p
                pieces.append(e if e.size() == 8 and k == 0 else z3.Extract(8 * k + 7, 8 * k, e))
        return pieces[0] if n == 1 else z3.Concat(*pieces)

    def _store_sym(self, addr, n, expr, conc):
        sh = self.shadow
        if expr is None:
            for i in range(n):
                sh.pop(addr + i, None)
        else:
            for i in range(n):
                sh[addr + i] = (expr, i, (conc >> (8 * i)) & 0xff)

    def _pin_range(self, t, addr, n):
        for i in range(n):
            p = self.shadow.get(addr + i)
            if p is not None:
                e, k, c = p
                b = e if e.size() == 8 and k == 0 else z3.Extract(8 * k + 7, 8 * k, e)
                self.pins.append((t, b == c))

    def _u64(self, addr):
        b, _ = self.mem.read(addr, 8)
        return struct.unpack('<Q', b)[0]

    # ---- main loop -----------------------------------------------------------
    def run(self):
        im, R = self.im, self.R
        N = len(R) if self.limit is None else min(len(R), self.limit)
        ins, opt = im.ins, im.op
        sym = self.sym
        for t in range(N):
            pc = int(R[t, 11])
            op, d, s, off, imm = ins[pc]
            name, kind, form, w, eff = opt[op]
            r = R[t]
            nr = R[t + 1] if t + 1 < len(R) else None
            if kind == 'Load':
                n = w // 8
                addr = (int(r[s]) + off) & MASK
                if sym[s] is not None:
                    self._pin(t, sym[s], int(r[s]))
                if nr is None:
                    break
                conc = int(nr[d]) & ((1 << w) - 1)
                have, known = self.mem.read(addr, n)
                model = int.from_bytes(have, 'little')
                if model != conc:
                    if known:
                        self.heals += 1
                        if self.unmodeled:
                            self.heal_after_unmodeled += 1
                        h = (t, pc, hex(addr), n, hex(model), hex(conc))
                        if len(self.heal_log) < 40:
                            self.heal_log.append(h)
                        if not self.symbolic and len(self.heal_log_all) < 100000:
                            self.heal_log_all.append(h)
                    self.mem.write(addr, conc.to_bytes(n, 'little'))
                    for i in range(n):
                        p = self.shadow.get(addr + i)
                        if p is not None and p[2] != (conc >> (8 * i)) & 0xff:
                            del self.shadow[addr + i]
                elif not known:
                    self.mem.write(addr, have)
                parts = self._sym_bytes(addr, n) if self.symbolic else [None]
                if any(p is not None for p in parts):
                    e = self._assemble(parts, conc, n)
                    sym[d] = e if n == 8 else z3.ZeroExt(64 - 8 * n, e)
                else:
                    sym[d] = None
            elif kind == 'Store':
                n = w // 8
                addr = (int(r[d]) + off) & MASK
                if sym[d] is not None:
                    self._pin(t, sym[d], int(r[d]))
                if form == 'StoreImm':
                    val, e = sx32(imm) & ((1 << w) - 1), None
                else:
                    val = int(r[s]) & ((1 << w) - 1)
                    e = sym[s]
                    if e is not None and n < 8:
                        e = z3.Extract(8 * n - 1, 0, e)
                self.mem.write(addr, val.to_bytes(n, 'little'))
                self._store_sym(addr, n, e, val)
            elif kind == 'LoadImm':
                sym[d] = None
            elif form in ('BranchImm', 'BranchReg'):
                a = sym[d]
                b = sym[s] if form == 'BranchReg' else None
                if a is None and b is None:
                    continue
                if nr is None:
                    break
                taken = int(nr[11]) == pc + 1 + off
                other = pc + 1 if taken else pc + 1 + off
                ca = a if a is not None else z3.BitVecVal(int(r[d]), 64)
                if form == 'BranchReg':
                    cb = b if b is not None else z3.BitVecVal(int(r[s]), 64)
                else:
                    cb = z3.BitVecVal(sx32(imm), 64)
                if w == 32:
                    ca, cb = z3.Extract(31, 0, ca), z3.Extract(31, 0, cb)
                cond = {
                    'Eq': lambda: ca == cb, 'Ne': lambda: ca != cb,
                    'UGt': lambda: z3.UGT(ca, cb), 'UGe': lambda: z3.UGE(ca, cb),
                    'ULt': lambda: z3.ULT(ca, cb), 'ULe': lambda: z3.ULE(ca, cb),
                    'SGt': lambda: ca > cb, 'SGe': lambda: ca >= cb,
                    'SLt': lambda: ca < cb, 'SLe': lambda: ca <= cb,
                    'Set': lambda: (ca & cb) != 0,
                }[kind]()
                self.branches.append((t, pc, cond if taken else z3.Not(cond), other, self.stack))
            elif kind == 'Jump':
                pass
            elif kind == 'Call':
                if pc in im.calls:
                    self.frames.append(sym[6:10])
                    self.stack = (pc + 1, self.stack)
                    continue
                nmn = hosts.get(imm & 0xffffffff)
                if nmn is None:
                    # A v3 internal call not in the table would be a bug.
                    raise RuntimeError('unresolved call at %d' % pc)
                if nmn in ('abort', 'sol_panic_'):
                    self.ended = nmn
                    break
                self._syscall(t, nmn, r)
                sym[0] = None
                if nmn == 'sol_memcmp_':
                    pass
                # r1-r5 are caller-saved; their values after the call come from the trace.
                for k in range(1, 6):
                    sym[k] = None
            elif kind == 'CallX':
                reg = d if self.v3 else (imm & 0xf)
                if sym[reg] is not None:
                    self._pin(t, sym[reg], int(r[reg]))
                self.frames.append(sym[6:10])
                self.stack = (pc + 1, self.stack)
            elif kind == 'Exit':
                if not self.frames:
                    self.ended = 'exit'
                    break
                sym[6:10] = self.frames.pop()
                self.stack = self.stack[1]
                for k in range(1, 6):
                    sym[k] = None
            else:
                self._alu(t, kind, form, w, d, s, imm, r, nr)
                if self.validate is not None and sym[d] is not None and nr is not None:
                    self.validate.append((t, d, sym[d]))
            if self.validate is not None and kind == 'Load' and sym[d] is not None and nr is not None:
                self.validate.append((t, d, sym[d]))
            self.steps = t + 1
        self.steps = max(self.steps, t + 1)
        return self

    def original_values(self):
        """Recorded value of every input variable."""
        if getattr(self, '_orig', None) is None:
            self._orig = {nm: self.layout.buffer[a - INPUT] for a, (nm, region, idx, o) in self.layout.symbolic.items()
                          if nm in self.vars}
        return self._orig

    def original_model(self):
        """A z3 model assigning every input byte its recorded value."""
        sv = z3.Solver()
        for a, (nm, region, idx, o) in self.layout.symbolic.items():
            if nm in self.vars:
                sv.add(self.vars[nm] == self.layout.buffer[a - INPUT])
        assert sv.check() == z3.sat
        return sv.model()

    def check_against_trace(self):
        """Evaluate recorded symbolic values and branch conditions under the
        original input; every one must agree with the trace."""
        m = self.original_model()
        bad_values = [(t, d) for t, d, e in self.validate
                      if m.eval(e, model_completion=True).as_long() != int(self.R[t + 1][d])]
        bad_branches = [(t, pc) for t, pc, c, o, _ in self.branches if not z3.is_true(m.eval(c, model_completion=True))]
        bad_pins = [t for t, c in self.pins if not z3.is_true(m.eval(c, model_completion=True))]
        return dict(values=len(self.validate), bad_values=bad_values[:10], n_bad_values=len(bad_values),
                    branches=len(self.branches), bad_branches=bad_branches[:10], pins=len(self.pins), bad_pins=bad_pins[:10])

    def _alu(self, t, kind, form, w, d, s, imm, r, nr):
        sym = self.sym
        a = sym[d]
        if form == 'DstSrc':
            b, bv = sym[s], int(r[s])
        elif form == 'DstImm':
            b, bv = None, sx32(imm)
        elif form in ('Dst', 'Endian'):
            b, bv = None, None
        else:
            raise RuntimeError('form %s' % form)
        if kind == 'Mov':
            if b is None:
                sym[d] = None
            else:
                sym[d] = b if w == 64 else z3.ZeroExt(32, z3.Extract(31, 0, b))
            return
        if a is None and b is None:
            sym[d] = None
            return
        A = a if a is not None else z3.BitVecVal(int(r[d]), 64)
        if kind in ('EndianLE', 'EndianBE'):
            width = imm
            x = z3.Extract(width - 1, 0, A)
            if kind == 'EndianBE' and width > 8:
                x = z3.Concat(*[z3.Extract(8 * i + 7, 8 * i, x) for i in range(width // 8)])
            sym[d] = z3.ZeroExt(64 - width, x) if width < 64 else x
            return
        B = None
        if bv is not None:
            B = b if b is not None else z3.BitVecVal(bv & MASK, 64)
        if w == 32:
            A = z3.Extract(31, 0, A)
            B = z3.Extract(31, 0, B) if B is not None else None
        m = w - 1
        if kind == 'Add':
            x = A + B
        elif kind == 'Sub':
            x = A - B
        elif kind == 'Mul':
            x = A * B
        elif kind in ('UDiv', 'URem'):
            if b is not None:
                self.pins.append((t, B != 0))
            x = z3.UDiv(A, B) if kind == 'UDiv' else z3.URem(A, B)
        elif kind == 'Or':
            x = A | B
        elif kind == 'And':
            x = A & B
        elif kind == 'Xor':
            x = A ^ B
        elif kind == 'LSh':
            x = A << (B & m)
        elif kind == 'RSh':
            x = z3.LShR(A, B & m)
        elif kind == 'ARSh':
            x = A >> (B & m)
        elif kind == 'Neg':
            x = -A
        else:
            raise RuntimeError('kind %s' % kind)
        if w == 32:
            x = z3.SignExt(32, x) if kind in ('Add', 'Sub', 'Mul') else z3.ZeroExt(32, x)
        sym[d] = x

    def _syscall(self, t, nm, r):
        mem, sym = self.mem, self.sym
        r1, r2, r3, r4, r5 = (int(r[k]) for k in range(1, 6))
        if nm in ('sol_log_', 'sol_log_64_', 'sol_log_compute_units_', 'sol_log_pubkey', 'sol_log_data',
                  'sol_remaining_compute_units', 'sol_get_stack_height', 'sol_set_return_data', 'sol_alloc_free_'):
            return
        if nm in ('sol_memcpy_', 'sol_memmove_'):
            for k in (1, 2, 3):
                if sym[k] is not None:
                    self._pin(t, sym[k], int(r[k]))
            data, known = mem.read(r2, r3)
            parts = [self.shadow.get(r2 + i) for i in range(r3)]
            mem.write(r1, data)
            if not known:
                mem.forget(r1, r3)
            for i, p in enumerate(parts):
                if p is None:
                    self.shadow.pop(r1 + i, None)
                else:
                    self.shadow[r1 + i] = p
            return
        if nm == 'sol_memset_':
            for k in (1, 3):
                if sym[k] is not None:
                    self._pin(t, sym[k], int(r[k]))
            mem.write(r1, bytes([r2 & 0xff]) * r3)
            if sym[2] is not None:
                e = z3.Extract(7, 0, sym[2])
                for i in range(r3):
                    self.shadow[r1 + i] = (e, 0, r2 & 0xff)
            else:
                for i in range(r3):
                    self.shadow.pop(r1 + i, None)
            return
        if nm == 'sol_memcmp_':
            for k in (1, 2, 3, 4):
                if sym[k] is not None:
                    self._pin(t, sym[k], int(r[k]))
            a, ka = mem.read(r1, r3)
            b, kb = mem.read(r2, r3)
            res = 0
            for i in range(r3):
                if a[i] != b[i]:
                    res = a[i] - b[i]
                    break
            mem.write(r4, (res & 0xffffffff).to_bytes(4, 'little'))
            if not (ka and kb):
                mem.forget(r4, 4)
            pa = [self.shadow.get(r1 + i) for i in range(r3)]
            pb = [self.shadow.get(r2 + i) for i in range(r3)]
            if any(p is not None for p in pa + pb):
                def byte(p, c):
                    if p is None:
                        return z3.BitVecVal(c, 8)
                    e, k, _ = p
                    return e if e.size() == 8 and k == 0 else z3.Extract(8 * k + 7, 8 * k, e)
                expr = z3.BitVecVal(0, 32)
                for i in range(r3 - 1, -1, -1):
                    x, y = byte(pa[i], a[i]), byte(pb[i], b[i])
                    expr = z3.If(x != y, z3.ZeroExt(24, x) - z3.ZeroExt(24, y), expr)
                for i in range(4):
                    self.shadow[r4 + i] = (expr, i, ((res & 0xffffffff) >> (8 * i)) & 0xff)
            else:
                for i in range(4):
                    self.shadow.pop(r4 + i, None)
            return
        if nm in ('sol_sha256', 'sol_keccak256', 'sol_blake3', 'sol_sha512', 'sol_poseidon'):
            vals, count, out = (r1, r2, r3) if nm != 'sol_poseidon' else (r3, r4, r5)
            for k in range(count):
                p, n = self._u64(vals + 16 * k), self._u64(vals + 16 * k + 8)
                self._pin_range(t, p, n)
            width = 64 if nm == 'sol_sha512' else 32
            mem.forget(out, width)
            for i in range(width):
                self.shadow.pop(out + i, None)
            return
        if nm in ('sol_create_program_address', 'sol_try_find_program_address'):
            for k in range(r2):
                p, n = self._u64(r1 + 16 * k), self._u64(r1 + 16 * k + 8)
                self._pin_range(t, p, n)
            self._pin_range(t, r3, 32)
            n = 33 if nm == 'sol_try_find_program_address' else 32
            mem.forget(r4, 32)
            for i in range(32):
                self.shadow.pop(r4 + i, None)
            if nm == 'sol_try_find_program_address':
                mem.forget(r5, 1)
                self.shadow.pop(r5, None)
            return
        sizes = dict(sol_get_clock_sysvar=40, sol_get_rent_sysvar=24, sol_get_epoch_schedule_sysvar=40,
                     sol_get_fees_sysvar=8, sol_get_epoch_rewards_sysvar=96, sol_get_last_restart_slot=8)
        if nm in sizes:
            mem.forget(r1, sizes[nm])
            for i in range(sizes[nm]):
                self.shadow.pop(r1 + i, None)
            return
        if nm == 'sol_get_sysvar':
            mem.forget(r2, r4)
            for i in range(r4):
                self.shadow.pop(r2 + i, None)
            return
        if nm in ('sol_invoke_signed_c', 'sol_invoke_signed_rust'):
            self._pin_cpi(t, nm, r1, r2, r3)
            self.unmodeled.append((t, nm))
            return
        self.unmodeled.append((t, nm))

    def _pin_cpi(self, t, nm, ix, infos, ninfos):
        """Keep what the callee reads: the instruction (program id, metas,
        data) and the data of every account the instruction names."""
        keys = []
        if nm == 'sol_invoke_signed_rust':
            # StableInstruction: accounts (ptr, cap, len), data (ptr, cap, len), program_id
            ap, alen = self._u64(ix), self._u64(ix + 16)
            dp, dlen = self._u64(ix + 24), self._u64(ix + 40)
            if alen > 256 or dlen > 1 << 20:
                return
            self._pin_range(t, ix + 48, 32)
            self._pin_range(t, ap, 34 * alen)
            self._pin_range(t, dp, dlen)
            keys = [self.mem.read(ap + 34 * k, 32)[0] for k in range(alen)]
        else:
            # SolInstruction: program_id*, accounts*, account_len, data*, data_len
            pid, ap, alen, dp, dlen = (self._u64(ix + 8 * k) for k in range(5))
            if alen > 256 or dlen > 1 << 20:
                return
            self._pin_range(t, pid, 32)
            for k in range(alen):
                kp = self._u64(ap + 16 * k)
                self._pin_range(t, kp, 32)
                keys.append(self.mem.read(kp, 32)[0])
            self._pin_range(t, dp, dlen)
        named = set(keys)
        for a in self.layout.accounts:
            if a.get('dup') is None and not a.get('known') and a['key'] in named:
                self._pin_range(t, a['data'], a['len'])
