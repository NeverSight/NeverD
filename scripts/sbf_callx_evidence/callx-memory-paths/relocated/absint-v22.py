"""Context-sensitive forward abstract interpretation of an SBF program from its loader entry.

Every function activation is analysed in its calling context. Frame addresses are concrete (one
frame per call depth, laid out as the VM does); a callee reads its callers' frames through their
state at the call (the cells it reads form its readset) and its writes to them come back as
effects. A callee analysis is reused when the same function is entered at the same depth with
the same argument registers and cursor state and its readset still holds; at depth AIRELMIN or
deeper (default 24, deeper than any trace goes) also when it was entered at a shallower depth with
the same arguments and caller cells up to a shift of every stack address by whole frames (premise
F). Calls return one state per exit group (cursor state, r0, small or niche discriminants written
through out-parameters); past AIEXITS groups, exits are kept apart by the out-parameter cells
(and the returned r0) whose discriminant-like values split them into the fewest groups (narrowly
stored tags first), chosen greedily within AIEXITS2 groups, and joined only if even that leaves
too many.

Values are sets of atoms: exact 64-bit integers (stack, rodata, input and code addresses are
plain integers), heap pointers ('h', object, offset) with an object named by the bump-cursor
load and the last four call sites and an offset that is exact or congruent ('s', m, r), region
pointers with unknown offsets ('i',) input, ('k', frame, lowest[, highest]) stack, ('r',) rodata,
partially known values ('b', mask, value), small-magnitude integers ('z', m, r) and integers
congruent r mod m ('s', m, r), optionally within an unsigned range ('s', m, r, lo, hi)
(('s', 1, 0) is unknown). Ranges come from comparisons (both outcomes of a branch narrow an
unknown integer against the other side's exact values or ranges), zero-extending narrow loads
and 32-bit operations, shifts, masks, divisions and remainders, and follow exact arithmetic while
it cannot wrap; or/xor with a constant keep the known low bits of a power-of-two congruence or of
a partially known value. Up to 12 states per block are kept apart (48 at blocks running straight to an
exit); past that they are partitioned by the small integers in registers, then by the registers
and frame cells with the fewest distinct discriminant-like values (narrowly stored tags first;
a cell holding only non-null pointers and one holding zero count as two values, the niche of
a pointer-encoded enum; values agreeing on their low byte count as that tag), when those keys
keep overflowing by those tag cells alone, and only then joined (AIPARTMAX, AISMALLMAX and
AITAGMAX bound the groups; AIPRECISE lists functions that keep the full budgets when these are
lowered to save steps); a branch on a register derived from another by constant operations
narrows the source too.

Heap: flow-insensitive, fresh memory reads as zero, the cursor cell at 0x300000000 is modelled by
whether it has been initialised; a fresh cursor value minus a size (downward allocator) or
aligned (upward) is offset 0 of the new object, whose size is recorded; the default heap end
minus a size (the first allocation) is a new object named by the subtraction and its call sites.

Premises (REPORT.md lists them with their checks):
- frame discipline: a callee writes its callers' frames only through pointers it receives;
- premise U: a frame cell is not read before this activation writes it;
- typed memory: an access stays inside its object's allocation; a cell written with a whole
  aligned pointer is not partially overwritten, and data written at an unknown offset does not
  land in it; a store through an address the analysis cannot bound changes only heap cells
  holding values of the same kind (data / heap-stack-input pointer / code-rodata address);
- an unknown offset added to a stack pointer is non-negative and keeps the pointer inside its
  frame; a mask applied to a pointer keeps it inside its object or region;
- a function handing r1-r3 unchanged to sol_memcpy_/memmove_/memset_/memcmp_ has that
  syscall's semantics;
- premise F (frame shift): a function behaves the same wherever its frames lie, so a result
  computed at a shallower depth (which may call deeper before reaching the VM's 64-frame limit)
  covers the same call made deeper once every stack address is shifted; used only at depth
  AIRELMIN or deeper and only for activations that stored no stack address into the heap;
- nesting: from the AIREC-th activation of a function on the call stack on (nested formatting,
  recursion), a call is analysed with its integer arguments reduced to their magnitude (a range
  [0, 2^k - 1]) and its pointer arguments kept; from the AIREC2-th on (default: never, so the
  VM's limit of 64 frames bounds the nesting, and a call past it ends the path as the VM does)
  it is analysed once with unknown arguments and its writes through the pointer arguments of
  the call havoc what they point to.
Register values are recorded per (pc, call depth) for the trace validation (AIVALS=1), together
with the (pc, depth) pairs of stores through unbounded addresses; past 96 atoms the recorded
values are their widening (a superset).
v22: the v18 distance is unknown when the stack atom's bounds are empty.
Partition keys (v21): frame cells holding different exact stack addresses are chosen first.
Partial writes (v20): a write of unknown bytes into an 8-byte cell keeps the cell's known bytes
outside the write.
Cross-program invocations (v19): sol_invoke_signed_* returns 0 when it returns (a failed
invocation ends the calling instruction).
Pointer differences (v18): a stack (heap) pointer at an unknown offset minus an exact stack (heap)
address is an integer distance, not a pointer.
Calls that fault (v17): a target atom no concretization of which is a text address (heap, input
or stack pointer; a range or known bits missing the text segment) ends that path, as the VM does.
Typed dispatch (AITYPED=<dir>, v16): <dir>/<program>.json (iotyped.py) lists io::Error Custom
payload dispatch sites with their premise-C targets (the methods at the loaded slot of every vtable
the Custom constructor's callers pass); where such a site's target register holds a value that is
not an exact code address, those targets are explored and the site is counted as typed, not
unresolved.
A CALLX whose target register can hold a value that is not an exact code address is unresolved;
the analysis records it and (AIFALLBACK=1) explores the slot bound or the released set, or
(AIFALLBACK=0) does not; only results without unresolved CALLX are used as evidence.
"""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import collections, json, math, os, struct, sys, time
from pathlib import Path

M = Path((_SBF_EVIDENCE + '/callx-memory-paths'))
sys.path.insert(0, str(M))
_cwd = os.getcwd(); os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)
hosts = {k: v.decode() for k, v in entry.image.hosts.items()}

MASK = (1 << 64) - 1
T = ('s', 1, 0)
TOPV = frozenset([T])
KMAX = 24
HEAP_LO, HEAP_HI = 0x300000000, 0x400000000
ZERO = frozenset([0])
FRAME = 0x1000
MAXDEPTH = 64
NEVER = {'abort', 'sol_panic_'}
DISJ = int(os.environ.get('AIDISJ', '12'))
FALLBACK = os.environ.get('AIFALLBACK', '1') == '1'
EXITS = int(os.environ.get('AIEXITS', '8'))
EXITS2 = int(os.environ.get('AIEXITS2', '16'))
BUDGET = int(os.environ.get('AIBUDGET', '32'))
DX = int(os.environ.get('AIDX', '48'))
HARD = int(os.environ.get('AIHARD', '32'))
BOUNDS = os.environ.get('AIBOUNDS', '1') == '1'
REC = int(os.environ.get('AIREC', '2'))
REC2 = int(os.environ.get('AIREC2', '1000'))
RECSITE = os.environ.get('AIRECSITE', '0') == '1'
JOIN = os.environ.get('AIJOIN', 'part')
PARTMAX = int(os.environ.get('AIPARTMAX', '32'))
SMALLMAX = int(os.environ.get('AISMALLMAX', str(PARTMAX)))
TAGMAX = int(os.environ.get('AITAGMAX', str(max(8, PARTMAX // 4))))
# functions given the full budgets when the defaults are lowered (demand-driven precision)
PRECISE = {int(x) for x in os.environ.get('AIPRECISE', '').split(',') if x}
PARTHI = int(os.environ.get('AIPARTHI', '32'))
RELMIN = int(os.environ.get('AIRELMIN', '24'))
PREMU = os.environ.get('AIPREMU', '1') == '1'
DHW = os.environ.get('DHW', '')
DCOL = int(os.environ.get('DCOL', '0'))
DHARD = int(os.environ.get('DHARD', '0'))
DSMASH = int(os.environ.get('DSMASH', '-1'))
DWILD = os.environ.get('DWILD', '')
DCHAIN = os.environ.get('DCHAIN') == '1'
DONLYT = int(os.environ.get('DONLYT', '-1'))
DDEPTH = int(os.environ.get('DDEPTH', '-1'))
CTXK = int(os.environ.get('AICTX', '4'))
DBGREF = os.environ.get('DBGREF') == '1'
DRES = {int(x): int(os.environ.get('DRESN', '4')) for x in os.environ.get('DRES', '').split(',') if x}
DPTR = [(int(x.split(':')[0]), [int(y) for y in x.split(':')[1].split('/')]) for x in os.environ.get('DPTR', '').split(',') if x]
DMEM = [int(x) for x in os.environ.get('DMEM', '').split(',') if x]
DEBUG = {int(x): 3 for x in os.environ.get('AIDEBUG', '').split(',') if x}


def sgn(c):
    return c - (1 << 64) if c >> 63 else c


def s_atom(m, r):
    if m <= 1:
        return T
    return ('s', m, r % m)


ANCHOR = ('E', 0)   # offset of a fresh bump-cursor value: the end (downward) or start (upward)


U31 = (1 << 31) - 1
NEGOP = {'Eq': 'Ne', 'Ne': 'Eq', 'UGt': 'ULe', 'ULe': 'UGt', 'UGe': 'ULt', 'ULt': 'UGe',
         'SGt': 'SLe', 'SLe': 'SGt', 'SGe': 'SLt', 'SLt': 'SGe'}
SWAPOP = {'Eq': 'Eq', 'Ne': 'Ne', 'UGt': 'ULt', 'ULt': 'UGt', 'UGe': 'ULe', 'ULe': 'UGe',
          'SGt': 'SLt', 'SLt': 'SGt', 'SGe': 'SLe', 'SLe': 'SGe'}


def sb(m, r, lo, hi):
    """an unknown integer congruent r mod m within the unsigned range [lo, hi]: ('s', m, r, lo,
    hi), or ('s', m, r) when the range says nothing; an exact integer for a single value; None
    for no value"""
    m = max(m, 1)
    r %= m
    lo, hi = max(lo, 0), min(hi, MASK)
    if m > 1:
        lo += (r - lo) % m
        hi -= (hi - r) % m
    if lo > hi:
        return None
    if lo == hi:
        return lo
    if lo == r and hi == MASK - (MASK - r) % m:
        return ('s', m, r) if m > 1 else T
    return ('s', m, r, lo, hi)


def s_bounds(a):
    """the unsigned range of an 's' atom"""
    return (a[3], a[4]) if len(a) == 5 else (0, MASK)


def refine_atom(op, a, ylo, yhi, outcome):
    """atom a restricted to the values x for which `x op y` has `outcome` for some y in
    [ylo, yhi] (64-bit comparison); None if no value of a qualifies. Narrows unknown integers
    ('s'), and small-magnitude ones ('z') below an unsigned bound"""
    if type(a) is int:
        return a
    o = op if outcome else NEGOP.get(op)
    if o is None:
        return a
    if a[0] == 'z':
        if o in ('ULt', 'ULe') and yhi < (1 << 63):
            # small magnitude: below 2^32 or above 2^64 - 2^32; under an unsigned bound below
            # 2^63 only the low part remains
            return sb(a[1], a[2], 0, min(0xffffffff, yhi - 1 if o == 'ULt' else yhi))
        return a
    if a[0] != 's':
        return a
    m, r = a[1], a[2]
    lo, hi = s_bounds(a)
    if o in ('SGt', 'SGe', 'SLt', 'SLe'):
        if ylo >> 63 or yhi >> 63:
            return a
        if o in ('SGt', 'SGe'):
            # x > y >= 0 as signed: x is non-negative, so below 2^63 as unsigned
            nlo, nhi = (ylo + 1 if o == 'SGt' else ylo), (1 << 63) - 1
        else:
            if hi >> 63:
                return a        # x could be negative: two ranges
            nlo, nhi = 0, (yhi - 1 if o == 'SLt' else yhi)
    elif o == 'Eq':
        nlo, nhi = ylo, yhi
    elif o == 'Ne':
        if ylo != yhi:
            return a
        if lo == ylo:
            nlo, nhi = lo + 1, hi
        elif hi == ylo:
            nlo, nhi = lo, hi - 1
        else:
            return a
    elif o == 'UGt':
        nlo, nhi = ylo + 1, MASK
    elif o == 'UGe':
        nlo, nhi = ylo, MASK
    elif o == 'ULt':
        nlo, nhi = 0, yhi - 1
    elif o == 'ULe':
        nlo, nhi = 0, yhi
    else:
        return a
    return sb(m, r, max(lo, nlo), min(hi, nhi))


def off_add(off, c):
    """heap offset plus an exact (signed) delta"""
    if type(off) is int:
        return off + c
    if off == ANCHOR:
        # a downward allocator subtracts the size: the result is the new object's start; an
        # upward allocator adds an alignment slack: still the anchor
        return ANCHOR if 0 <= c < 4096 else 0 if c < 0 else ('s', 1, 0)
    return ('s', off[1], (off[2] + c) % off[1])


def off_join(a, b):
    """offset a plus a strided offset b"""
    if a == ANCHOR:
        return ('s', 1, 0)
    if type(a) is int:
        return ('s', b[1], (b[2] + a) % b[1]) if b[1] > 1 else ('s', 1, 0)
    g = math.gcd(a[1], b[1])
    return ('s', g, (a[2] + b[2]) % g) if g > 1 else ('s', 1, 0)


class AI:
    def __init__(self, name, log=None):
        self.name = name
        self.im = im = entry.Image(name)
        self.v = im.v
        self.stride = 0x2000 if im.v == 0 else 0x1000
        self.log = log or (lambda *a: None)
        self.kind = {}
        self.text_lo = im.base
        self.text_hi = im.base + 8 * len(im.ins)
        self.ro_regions = [(a, b, buf) for a, b, ok, buf in im.regions if ok]
        self.blocks_end = {}
        bset = set(im.blocks)
        # block of every start: run until the next block boundary
        starts_sorted = sorted(im.starts)
        self.block_pcs = {}
        cur = None
        for pc in starts_sorted:
            if pc in bset:
                cur = pc
                self.block_pcs[cur] = []
            if cur is not None:
                self.block_pcs[cur].append(pc)
        # memcpy-like helpers: short functions that hand big copies to the syscalls
        self.helpers = {}
        own = sorted(set(im.calls.values()) | {im.entry})
        import bisect
        def owner(pc):
            i = bisect.bisect_right(own, pc) - 1
            return own[i] if i >= 0 else None
        self.owner = owner
        for pc in im.starts:
            if im.ins[pc][0] == 0x85 and pc not in im.calls:
                h = hosts.get(im.ins[pc][4] & 0xffffffff)
                if h in ('sol_memcpy_', 'sol_memmove_', 'sol_memset_', 'sol_memcmp_'):
                    g = owner(pc)
                    if g is not None and self.fn_size(g) <= 160:
                        self.helpers.setdefault(g, set()).add(h)
        self.helpers = {g: next(iter(hs)) for g, hs in self.helpers.items()
                        if len(hs) == 1 and self.passes_args_through(g)}
        self._kset = {}
        self._dhw = set()
        self._dhard = 0
        self._dsm = 0
        self._dwild = 0
        self._exitb = {}
        self.reset_results()
        self.wild_in = (frozenset(), frozenset(), frozenset())   # data, pointer, code atoms stored through unbounded addresses
        self.objsize_in = {}    # object -> largest allocation size seen (None: unknown)
        self.ptrcells_in = set()  # (object, aligned offset) cells written with a whole pointer
        self.heap_in = {}       # (obj, off8) -> value
        self.hclass_in = {}     # (obj, m, r) -> value written at offsets congruent r mod m
        self.objcells_in = collections.defaultdict(set)

    def callx_bound(self, pc):
        """targets an unresolved CALLX may take: the slot bound (premise of slot_bounds.py) when
        every reaching definition of its register is an 8-byte load at offset 24, 32 or 40,
        else the relocated closure's released set"""
        if not hasattr(self, '_bounds'):
            self._bounds = {}
            im = self.im
            cert = json.loads((M / 'relocated/out7' / (self.name + '.json')).read_text())
            self.released = set(cert['released_slots'])
            N, base = len(im.ins), im.base
            words = []
            for lo, hi, immutable, data in im.regions:
                for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
                    a = lo + o
                    if not (base <= a < base + 8 * N):
                        words.append((a, struct.unpack_from('<Q', data, o)[0]))
            words.sort()
            self.vtables = []
            for i in range(len(words) - 3):
                b = words[i][0]
                if words[i + 3][0] != b + 24:
                    continue
                drop, size, align = words[i][1], words[i + 1][1], words[i + 2][1]
                if (drop and im.slot(drop) is None) or not align or align & (align - 1) or align > 4096 \
                        or size > (1 << 32) or size % align or im.slot(words[i + 3][1]) is None:
                    continue
                j, ms = i + 3, []
                while j < len(words) and words[j][0] == b + 8 * (j - i) and im.slot(words[j][1]) is not None:
                    ms.append(im.slot(words[j][1]))
                    j += 1
                self.vtables.append(ms)
        if pc in self._bounds:
            return self._bounds[pc]
        im = self.im
        reg = im.ins[pc][1] if self.v == 3 else (im.ins[pc][4] & 0xf)
        offs, ok = set(), True
        seen, todo = set(), [(p, reg) for p in im.pred.get(pc, [])]
        while todo and ok:
            p, rg = todo.pop()
            if (p, rg) in seen:
                continue
            seen.add((p, rg))
            if p not in im.starts:
                ok = False
                break
            op, d, s_, off, imm = im.ins[p]
            kind, form, w = im.op[op][1], im.op[op][2], im.op[op][3]
            if kind in ('Call', 'CallX'):
                if rg <= 5:
                    ok = False
                    break
            elif d == rg and kind not in ('Store', 'Jump', 'Exit') and form not in ('BranchImm', 'BranchReg', 'Branch'):
                if kind == 'Load' and w == 64 and off in (24, 32, 40):
                    offs.add(off)
                    continue
                if kind == 'Mov' and form == 'DstSrc' and w == 64:
                    todo.extend((q, s_) for q in im.pred.get(p, []))
                    continue
                ok = False
                break
            if p in im.entries:
                ok = False
                break
            todo.extend((q, rg) for q in im.pred.get(p, []))
        if ok and offs:
            b = set()
            for ms in self.vtables:
                for off in offs:
                    k = off // 8 - 3
                    if k < len(ms):
                        b.add(ms[k])
            b &= self.released
        else:
            b = set(self.released)
        self._bounds[pc] = b
        return b

    def passes_args_through(self, g):
        """does every path from g's entry to its mem syscall hand the syscall the entry values of
        r1, r2, r3 (moves tracked), with no other call on the way?  (the compiler-builtins
        memcpy/memmove/memset/memcmp shape)"""
        im = self.im
        init = (('a', 1), ('a', 2), ('a', 3), None, None, None, None, None, None, None)
        state = {g: (None,) + init}
        todo = [g]
        found = False
        visits = collections.Counter()
        while todo:
            pc = todo.pop()
            visits[pc] += 1
            if visits[pc] > 20 or pc not in im.starts:
                return False
            regs = list(state[pc])
            op, d, s_, off, imm = im.ins[pc]
            kind, form = im.op[op][1], im.op[op][2]
            if op == 0x85 and pc not in im.calls:
                h = hosts.get(imm & 0xffffffff)
                if h in ('sol_memcpy_', 'sol_memmove_', 'sol_memset_', 'sol_memcmp_'):
                    if regs[1] != ('a', 1) or regs[2] != ('a', 2) or regs[3] != ('a', 3):
                        return False
                    found = True
                    continue
                return False
            if kind in ('Call', 'CallX'):
                return False
            if kind == 'Exit':
                continue
            if d <= 9 and kind not in ('Store', 'Jump') and form not in ('BranchImm', 'BranchReg', 'Branch'):
                regs[d] = regs[s_] if (kind == 'Mov' and form == 'DstSrc' and im.op[op][3] == 64) else None
            for nx in im.after[pc]:
                old = state.get(nx)
                new_ = tuple(regs) if old is None else tuple(a if a == b else None for a, b in zip(old, regs))
                if old != new_:
                    state[nx] = new_
                    todo.append(nx)
        return found

    def exit_block(self, b):
        """does the block at b reach a return without another branch (so that states merged
        there would be merged into the function's exit)?"""
        r = self._exitb.get(b)
        if r is not None:
            return r
        im = self.im
        pc, n, r = b, 0, False
        while pc in im.starts and n < 40:
            op = im.ins[pc][0]
            kind, form = im.op[op][1], im.op[op][2]
            if kind == 'Exit':
                r = True
                break
            if form in ('BranchImm', 'BranchReg') or kind in ('Call', 'CallX'):
                break
            pc = pc + 1 + im.ins[pc][3] if kind == 'Jump' else pc + (2 if op == 0x18 else 1)
            n += 1
        self._exitb[b] = r
        return r

    def fn_size(self, g):
        im = self.im
        seen, todo = set(), [g]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in im.starts:
                continue
            seen.add(pc)
            if len(seen) > 400:
                break
            if im.op[im.ins[pc][0]][1] == 'Exit':
                continue
            todo.extend(im.after[pc])
        return len(seen)

    def kset(self, c):
        v = self._kset.get(c)
        if v is None:
            v = self._kset[c] = frozenset((c,))
        return v

    def never_code(self, a):
        """v17: can no concretization of atom a be a text-segment address? Heap ('h'), input ('i')
        and stack ('k') pointers lie in other regions; a ranged congruence or a partially known
        value whose possible values all miss [text start, text end) cannot either."""
        lo = self.im.base
        hi = self.im.base + 8 * len(self.im.ins)
        k = a[0]
        if k in ('h', 'i', 'k'):
            return True
        if k == 's' and len(a) == 5:
            return a[4] < lo or a[3] >= hi
        if k == 'b':
            mn, mx = a[2], a[2] | (~a[1] & MASK)
            return mx < lo or mn >= hi
        return False

    def reset_results(self):
        self.reached = set()
        self.callx = collections.defaultdict(set)        # pc -> target slots
        self.callx_vals = collections.defaultdict(set)   # pc -> atoms seen in the target register
        self.unresolved = collections.Counter()          # pc -> count
        self.typed, self.typed_hits, self.typed_doc = {}, collections.Counter(), None
        self.callx_faults = collections.Counter()
        if os.environ.get('AITYPED'):
            tp = Path(os.environ['AITYPED']) / (self.name + '.json')
            if tp.exists():
                td = json.loads(tp.read_text())
                if not td.get('skipped') and not td.get('trace_bad_count'):
                    self.typed = {int(k): set(v['targets']) for k, v in td['sites'].items()}
                    import hashlib as _h
                    self.typed_doc = dict(path=str(tp), sha256=_h.sha256(tp.read_bytes()).hexdigest(),
                                          code_sha256=td.get('code_sha256'))
        self.w_events = set()                            # stores/copies through unbounded addresses
        self.w_events_depth = set()                      # the same as (pc, call depth)
        self.cur_depth = 0
        self.cur_ctx = ()
        self.faults = collections.Counter()
        self.memo = {}
        self.rmemo = {}                                  # depth-relative results
        self.rmemo_hits = 0
        self.stack_escapes = 0                           # stack addresses stored into the heap
        self.steps = 0
        self.heap_out = {}
        self.hclass_out = {}
        self.wild_out = (set(), set(), set())
        self.objsize_out = {}
        self.ptrcells_out = set()
        self.objcells_out = collections.defaultdict(set)
        self.activations = 0
        self.memo_hits = 0
        self.depth_cut = 0
        self.dead = {}
        self.w_samples = {}
        self.fsteps = collections.Counter()
        self.nctx = collections.Counter()
        self.pcvals = {} if os.environ.get('AIVALS') == '1' else None
        self.rec_cut = 0
        self.oob_writes = 0
        self.typed_drops = 0
        self.rec_unbounded = 0
        self.facts = collections.Counter()

    # ------------------------------------------------------------------ values
    def norm(self, atoms):
        if T in atoms:
            return TOPV
        if len(atoms) <= KMAX:
            return frozenset(atoms)
        return self.widen(atoms)

    def widen(self, atoms):
        if T in atoms:
            return TOPV
        ints = [a for a in atoms if type(a) is int]
        out = set(a for a in atoms if type(a) is not int and a[0] != 'h')
        heaps = collections.defaultdict(list)
        for a in atoms:
            if type(a) is not int and a[0] == 'h':
                heaps[a[1]].append(0 if a[2] == ANCHOR else a[2])
        if ints:
            groups = collections.defaultdict(list)
            for a in ints:
                groups[self.region(a)].append(a)
            for rg, vals in groups.items():
                if rg == 'k':
                    perf = collections.defaultdict(list)
                    for a in vals:
                        perf[(a - 0x200000000) // self.stride].append(a)
                    for fi, vs in perf.items():
                        if len(vs) <= 4:
                            out.update(vs)          # a few exact stack addresses stay exact
                        else:
                            out.add(self.k_atom(fi, min(vs), max(vs)))
                elif rg == 'i':
                    out.add(('i',))
                elif rg == 'r':
                    out.add(('r',))
                elif rg == 'h':
                    heaps['H0'].extend(a - HEAP_LO for a in vals)
                elif len(vals) <= 6:
                    out.update(vals)
                else:
                    g = 0
                    b = vals[0]
                    for a in vals:
                        g = math.gcd(g, (a - b) & MASK)
                    # below 2^31 in magnitude: with at most 1.4M instructions per transaction,
                    # adding constants under 1024 cannot carry such a value to 2^32 (the program
                    # region), so on v0 it is never a valid address
                    small = all(a < (1 << 31) or a >= MASK - (1 << 31) for a in vals)
                    if g & (g - 1) or g > (1 << 32):
                        g = 1
                    if small:
                        out.add(('z', max(g, 1), b % max(g, 1)))
                    elif g <= 1:
                        return TOPV
                    else:
                        out.add(('s', g, b % g))
        for o, offs in heaps.items():
            exact = [x for x in offs if type(x) is int]
            strided = [x for x in offs if type(x) is not int]
            if not strided and len(exact) <= 4:
                out.update(('h', o, x) for x in exact)   # a few exact offsets stay exact
                continue
            g, b = 0, None
            for x in exact:
                if b is None:
                    b = x
                g = math.gcd(g, abs(x - b))
            res = None
            if exact:
                res = ('s', g, b % g) if g > 1 else (b if len(exact) == 1 else ('s', 1, 0))
            for x in strided:
                if res is None:
                    res = x
                elif type(res) is int:
                    res = off_join(res, ('s', x[1], x[2]))
                else:
                    gg = math.gcd(math.gcd(res[1], x[1]), abs(res[2] - x[2]))
                    res = ('s', gg, res[2] % gg) if gg > 1 else ('s', 1, 0)
            out.add(('h', o, res))
        # stack pointers at unknown offsets: one range per frame
        kk = collections.defaultdict(list)
        for a in out:
            if type(a) is not int and a[0] == 'k':
                kk[a[1]].append(a)
        for fi, lk in kk.items():
            if len(lk) > 1:
                out.difference_update(lk)
                hi = None if any(len(a) == 3 for a in lk) else max(a[3] for a in lk)
                out.add(self.k_atom(fi, min(a[2] for a in lk), hi))
        bnd = [a for a in out if type(a) is not int and a[0] == 's' and len(a) == 5]
        if len(bnd) > 1:
            out.difference_update(bnd)
            g, r0 = 0, bnd[0][2]
            for a in bnd:
                g = math.gcd(math.gcd(g, a[1]), abs(a[2] - r0))
            h = sb(g, r0, min(a[3] for a in bnd), max(a[4] for a in bnd))
            out.add(h)
        if len(out) > KMAX:
            return TOPV
        return frozenset(out)

    def widen_bounds(self, old, new):
        """loop widening of ranges: a bound that moved since the previous visit is dropped"""
        if any(type(a) is not int and a[0] == 'k' and len(a) == 4 for a in new):
            okh = {}
            for a in old:
                if type(a) is not int and a[0] == 'k':
                    okh[a[1]] = max(okh.get(a[1], 0), a[3]) if len(a) == 4 and okh.get(a[1], 0) is not None else None
            nn = set()
            for a in new:
                if type(a) is not int and a[0] == 'k' and len(a) == 4:
                    oh = okh.get(a[1], 0)
                    if oh is None or oh < a[3]:
                        a = ('k', a[1], a[2])
                nn.add(a)
            new = frozenset(nn)
        if not any(type(a) is not int and a[0] == 's' and len(a) == 5 for a in new):
            return new
        ol = [a for a in old if type(a) is not int and a[0] == 's' and len(a) == 5]
        olo = min((a[3] for a in ol), default=None)
        ohi = max((a[4] for a in ol), default=None)
        out = set()
        for a in new:
            if type(a) is not int and a[0] == 's' and len(a) == 5:
                lo = a[3] if olo is not None and a[3] >= olo else 0
                hi = a[4] if ohi is not None and a[4] <= ohi else MASK
                a = sb(a[1], a[2], lo, hi)
            out.add(a)
        return self.norm(out)

    def join(self, a, b):
        if a is b or a == b:
            return a
        if a is TOPV or b is TOPV:
            return TOPV
        u = a | b
        if len(u) > KMAX:
            return self.widen(u)
        return u

    def region(self, v):
        hi = v >> 32
        if hi == 2:
            return 'k'
        if hi == 3:
            return 'h'
        if hi == 4:
            return 'i'
        if self.text_lo <= v < self.text_hi or self.ro(v, 1) is not None:
            return 'r'
        return None

    def ro(self, addr, w):
        for a, b, buf in self.ro_regions:
            if a <= addr and addr + w <= b:
                return int.from_bytes(buf[addr - a:addr - a + w], 'little')
        return None

    # ---- atom arithmetic
    def add_a(self, x, y):
        tx, ty = type(x) is int, type(y) is int
        if tx and ty:
            return (x + y) & MASK
        if tx:
            x, y, tx, ty = y, x, ty, tx
        k = x[0]
        if k == 'b':
            return T
        if k == 'z':
            if ty and abs(sgn(y)) < 1024:
                return ('z', x[1], (x[2] + y) % x[1])
            if not ty and y[0] in ('h', 'k', 'i', 'r'):
                return self.add_a(y, ('s', 1, 0))
            return T
        if not ty and y[0] == 'z':
            if k in ('h', 'k', 'i', 'r'):
                return self.add_a(x, ('s', 1, 0))
            return T
        if ty:
            if k == 's':
                return s_atom(x[1], x[2] + y) if x[1] > 1 else T
            if k == 'h':
                return ('h', x[1], off_add(x[2], sgn(y)))
            if k == 'k':
                return self.k_atom(x[1], x[2] + sgn(y), x[3] + sgn(y) if len(x) == 4 else None)
            return x
        # both tuples
        if k == 's' and y[0] == 's':
            if len(x) == 5 and len(y) == 5 and x[4] + y[4] <= MASK:
                return sb(math.gcd(x[1], y[1]), x[2] + y[2], x[3] + y[3], x[4] + y[4])
            return s_atom(math.gcd(x[1], y[1]), x[2] + y[2])
        if k == 's':
            x, y = y, x
            k = x[0]
        if y[0] != 's':
            return T
        if k == 'h':
            return ('h', x[1], off_join(x[2], y) if y[1] > 1 else ('s', 1, 0))
        if k == 'k' and len(y) == 5 and y[4] < (1 << 16):
            return self.k_atom(x[1], x[2] + y[3], x[3] + y[4] if len(x) == 4 else None)
        return x

    def k_atom(self, fi, lo, hi=None):
        """a pointer into frame fi at an unknown offset from lo (up to hi, inclusive, when known;
        premise: it stays inside the frame)"""
        fb = 0x200000000 + fi * self.stride
        lo = max(fb, lo)
        if hi is None or hi >= fb + FRAME - 1:
            return ('k', fi, lo)
        if hi < lo:
            return ('k', fi, lo)
        if hi == lo:
            return lo
        return ('k', fi, lo, hi)

    def heap_end(self, x):
        """is x the end of a power-of-two heap (the default bump allocator's initial position)?"""
        d = x - HEAP_LO
        return 4096 <= d <= (1 << 30) and d & (d - 1) == 0

    def int_plus_s(self, c, s):
        """integer c plus unknown s: keeps the region of c"""
        rg = self.region(c)
        if rg is None and s[0] == 's' and len(s) == 5:
            lo, hi = s[3] + c, s[4] + c
            if hi <= MASK:
                return sb(s[1], s[2] + c, lo, hi)
            if lo > MASK:
                return sb(s[1], s[2] + c, lo - (1 << 64), hi - (1 << 64))
            return s_atom(s[1], s[2] + c) if s[1] > 1 else T
        if s[0] == 'z' and rg is None:
            return ('z', s[1], (s[2] + c) % s[1]) if abs(sgn(c)) < 1024 else T
        if s[0] == 'z':
            s = ('s', 1, 0)
        if rg == 'k':
            fi = (c - 0x200000000) // self.stride
            if s[0] == 's' and len(s) == 5 and s[4] < (1 << 16):
                return self.k_atom(fi, c + s[3], c + s[4])
            return ('k', fi, c)
        if rg == 'i':
            return ('i',)
        if rg == 'r':
            return ('r',)
        if rg == 'h':
            return ('h', 'H0', off_join(c - HEAP_LO, s) if s[1] > 1 else ('s', 1, 0))
        return s_atom(s[1], s[2] + c) if s[1] > 1 else T

    def add(self, X, Y):
        if len(X) == 1 and len(Y) == 1:
            x = next(iter(X))
            y = next(iter(Y))
            if type(x) is int and type(y) is int:
                return frozenset(((x + y) & MASK,))
        out = set()
        for x in X:
            for y in Y:
                if type(x) is int and type(y) is not int and y[0] in ('s', 'z'):
                    out.add(self.int_plus_s(x, y))
                elif type(y) is int and type(x) is not int and x[0] in ('s', 'z'):
                    out.add(self.int_plus_s(y, x))
                else:
                    out.add(self.add_a(x, y))
                if T in out:
                    return TOPV
        return self.norm(out)

    def neg_a(self, x):
        if type(x) is int:
            return (-x) & MASK
        if x[0] == 's':
            return s_atom(x[1], -x[2])
        return T

    def sub(self, X, Y):
        out = set()
        for x in X:
            for y in Y:
                if type(x) is not int and x[0] == 'h' and x[2] == ANCHOR:
                    out.add(('h', x[1], 0))
                    if type(y) is not int and y[0] == 's' and len(y) == 5 and y[4] < (1 << 32):
                        self.note_size(x[1], y[4])      # at most the size's upper bound
                    else:
                        self.note_size(x[1], y if type(y) is int and y < (1 << 32) else None)
                    continue
                if type(x) is int and type(y) is not int and y[0] == 's' and self.heap_end(x):
                    # the default allocator's first allocation: heap end minus an unknown size
                    # named like other allocations: by the instruction and the last call sites
                    o_ = ('H0end', x, self.cur_pc, self.cur_ctx)
                    out.add(('h', o_, 0))
                    self.note_size(o_, y[4] if len(y) == 5 and y[4] < (1 << 32) else None)
                    continue
                if type(x) is int and type(y) is int and self.heap_end(x) and 0 < y < (1 << 20):
                    # the same with a known size: an object of its own, not raw heap memory
                    o_ = ('H0end', x, self.cur_pc, self.cur_ctx)
                    out.add(('h', o_, 0))
                    self.note_size(o_, y)
                    continue
                if type(y) is int:
                    if type(x) is int:
                        out.add((x - y) & MASK)
                    elif x[0] == 'h':
                        if y >> 32 == 3:
                            # v18: a heap pointer minus a heap address is a distance, not a pointer
                            out.add(T)
                        else:
                            out.add(('h', x[1], off_add(x[2], -sgn(y))))
                    elif x[0] == 's':
                        if len(x) == 5 and x[3] >= y:
                            out.add(sb(x[1], x[2] - y, x[3] - y, x[4] - y))
                        else:
                            out.add(s_atom(x[1], x[2] - y) if x[1] > 1 else T)
                    elif x[0] == 'k':
                        if y >> 32 == 2:
                            # v18: a stack pointer minus a stack address is a distance (an integer
                            # in [lo - y, hi - y]), not a pointer
                            fb_ = 0x200000000 + x[1] * self.stride
                            lo_, hi_ = x[2], (x[3] if len(x) == 4 else fb_ + FRAME - 1)
                            d_ = sb(1, 0, lo_ - y, hi_ - y) if y <= lo_ <= hi_ else None
                            out.add(T if d_ is None else d_)
                        else:
                            out.add(self.k_atom(x[1], x[2] - sgn(y), x[3] - sgn(y) if len(x) == 4 else None))
                    elif x[0] == 'b':
                        out.add(T)
                    elif x[0] == 'z':
                        out.add(('z', x[1], (x[2] - y) % x[1]) if abs(sgn(y)) < 1024 else T)
                    else:
                        out.add(x)
                elif type(x) is not int and x[0] == 'h' and y[0] == 'h' and x[1] == y[1] \
                        and type(x[2]) is int and type(y[2]) is int:
                    # two pointers into one abstract object may be into different allocations
                    out.add(T)
                elif y[0] == 's' and len(y) == 5 and type(x) is int and self.region(x) is None and x >= y[4]:
                    out.add(sb(y[1], x - y[2], x - y[4], x - y[3]))
                elif y[0] == 's' and len(y) == 5 and type(x) is not int and x[0] == 's' and len(x) == 5 \
                        and x[3] >= y[4]:
                    out.add(sb(math.gcd(x[1], y[1]), x[2] - y[2], x[3] - y[4], x[4] - y[3]))
                elif y[0] == 's':
                    if type(x) is int:
                        if self.region(x) == 'k':
                            fi = (x - 0x200000000) // self.stride
                            out.add(('k', fi, 0x200000000 + fi * self.stride))
                        else:
                            out.add(self.int_plus_s(x, s_atom(y[1], -y[2]) if y[1] > 1 else T))
                    elif x[0] == 'h':
                        out.add(('h', x[1], off_join(x[2], y) if y[1] > 1 else ('s', 1, 0)))
                    elif x[0] == 's':
                        out.add(s_atom(math.gcd(x[1], y[1]), x[2] - y[2]))
                    elif x[0] == 'k':
                        out.add(('k', x[1], 0x200000000 + x[1] * self.stride))
                    else:
                        out.add(x)
                else:
                    out.add(T)
                if T in out:
                    return TOPV
        return self.norm(out)

    def mul(self, X, Y):
        out = set()
        for x in X:
            for y in Y:
                if type(x) is int and type(y) is int:
                    out.add((x * y) & MASK)
                    continue
                if type(x) is int:
                    x, y = y, x
                if type(y) is int and x[0] == 'z':
                    # small magnitude times a constant: at least the stride survives
                    out.add(s_atom(x[1] * y, x[2] * y) if 0 < y < (1 << 32) and x[1] * y <= (1 << 40)
                            else ('s', y, 0) if 0 < y < (1 << 32) else T)
                    if T in out:
                        return TOPV
                    continue
                if type(y) is int and x[0] == 's':
                    c = y
                    if c == 0:
                        out.add(0)
                    elif c >> 63:
                        out.add(T)
                    elif len(x) == 5 and x[4] * c <= MASK:
                        m = x[1] * c if x[1] * c <= (1 << 40) else c
                        out.add(sb(m, x[2] * c, x[3] * c, x[4] * c))
                    else:
                        m = x[1] * c
                        if m > (1 << 40):
                            out.add(T)
                        else:
                            out.add(s_atom(m, x[2] * c) if x[1] > 1 else ('s', c, 0) if c > 1 else T)
                else:
                    out.add(T)
                if T in out:
                    return TOPV
        return self.norm(out)

    def lsh(self, X, Y):
        out = set()
        for x in X:
            for y in Y:
                if type(y) is not int:
                    out.add(T)
                    continue
                k = y & 63
                if type(x) is int:
                    out.add((x << k) & MASK)
                elif x[0] == 's' and len(x) == 5 and (x[4] << k) <= MASK:
                    m = x[1] << k if (x[1] << k) <= (1 << 40) else 1 << k
                    out.add(sb(m, x[2] << k, x[3] << k, x[4] << k))
                elif x[0] == 's':
                    m = x[1] << k
                    if m > (1 << 40) or k == 0:
                        out.add(T if k else x)
                    else:
                        out.add(('s', m, (x[2] << k) % m) if x[1] > 1 else ('s', 1 << k, 0) if k else T)
                else:
                    out.add(T)
                if T in out:
                    return TOPV
        return self.norm(out)

    def and_(self, X, Y):
        out = set()
        for x in X:
            for y in Y:
                if type(x) is int and type(y) is int:
                    out.add(x & y)
                    continue
                if type(x) is int:
                    x, y = y, x
                if type(y) is not int:
                    # premise M: a mask applied to a pointer is an alignment mask (the result
                    # stays inside the same object or region)
                    if type(x) is not int and x[0] == 'h':
                        out.add(('h', x[1], 0 if x[2] == ANCHOR else ('s', 1, 0)))
                    elif type(x) is not int and x[0] in ('i', 'r'):
                        out.add(x)
                    elif type(x) is not int and x[0] == 'k':
                        out.add(('k', x[1], 0x200000000 + x[1] * self.stride))
                    elif type(x) is int and self.region(x) == 'k':
                        fi = (x - 0x200000000) // self.stride
                        out.add(('k', fi, 0x200000000 + fi * self.stride))
                    elif type(x) is int and self.region(x) in ('i', 'h', 'r'):
                        out.add(self.int_plus_s(x, ('s', 1, 0)) if self.region(x) != 'h' else ('h', 'H0', ('s', 1, 0)))
                    else:
                        out.add(T)
                    continue
                c = y
                if c == 0:
                    out.add(0)
                    continue
                if c == MASK:
                    out.add(x)
                    continue
                if x[0] == 's' and not c >> 63:
                    # x & c lies in [0, min(x, c)]; the low-mask congruence case stays exact
                    low = c + 1
                    if low & (low - 1) == 0 and x[1] % low == 0:
                        out.add(x[2] & c)
                    else:
                        hi = min(s_bounds(x)[1], c)
                        if low & (low - 1) == 0 and s_bounds(x)[1] <= c:
                            out.add(x)
                        else:
                            out.add(sb(1, 0, 0, hi))
                    continue
                if x[0] == 's' and len(x) == 5:
                    neg = (-c) & MASK
                    if neg & (neg - 1) == 0:
                        # clearing low bits is monotonic: [lo & c, hi & c], a multiple of neg
                        m_ = x[1] if x[1] % neg == 0 else neg
                        r_ = (x[2] - x[2] % neg) if x[1] % neg == 0 else 0
                        out.add(sb(m_, r_, x[3] & c, x[4] & c))
                        continue
                if x[0] == 'b':
                    m2 = x[1] | (~c & MASK)
                    out.add((x[2] & c) if m2 == MASK else ('b', m2, x[2] & c))
                    continue
                if x[0] == 'z':
                    low_ = c + 1
                    if low_ & (low_ - 1) == 0 and x[1] % low_ == 0:
                        out.add(x[2] & c)
                    elif c < (1 << 32):
                        out.add(('z', 1, 0))
                    else:
                        out.add(T)
                    continue
                low = c + 1
                if low & (low - 1) == 0 and low > 1:          # c = 2^j - 1
                    if x[0] == 's' and x[1] % low == 0:
                        out.add(x[2] & c)
                    elif x[0] == 'h' and low <= 4096 and type(x[2]) is int:
                        out.add(x[2] & c)                     # object bases are 4096-aligned
                    elif x[0] == 'h' and low <= 4096 and x[2][0] == 's' and x[2][1] % low == 0:
                        out.add(x[2][2] & c)
                    else:
                        out.add(T)
                    continue
                neg = (-c) & MASK                               # c = -2^j
                if neg and neg & (neg - 1) == 0:
                    j = neg
                    if x[0] == 's':
                        if x[1] % j == 0:
                            out.add(('s', x[1], x[2] - x[2] % j))
                        else:
                            out.add(('s', j, 0) if j > 1 else T)
                    elif x[0] == 'h':
                        if x[2] == ANCHOR:
                            out.add(('h', x[1], 0))
                        elif type(x[2]) is int and j <= 4096:
                            out.add(('h', x[1], x[2] - (x[2] % j)))
                        elif type(x[2]) is not int and x[2][1] % j == 0:
                            out.add(('h', x[1], ('s', x[2][1], x[2][2] - x[2][2] % j)))
                        else:
                            out.add(('h', x[1], ('s', j, 0)) if j > 1 else ('h', x[1], ('s', 1, 0)))
                    elif x[0] == 'k':
                        out.add(self.k_atom(x[1], x[2] - j + 1, x[3] if len(x) == 4 else None))
                    else:
                        out.add(x)
                    continue
                out.add(T)
                if T in out:
                    return TOPV
        return self.norm(out)

    def bitop(self, X, Y, f):
        """or/xor: exact on integers; on a heap pointer with a small constant the low bits of
        its 4096-aligned object base are zero, so the operation applies to the offset"""
        out = set()
        for x in X:
            for y in Y:
                if type(x) is int and type(y) is int:
                    out.add(f(x, y) & MASK)
                    continue
                if type(x) is int:
                    x, y = y, x
                if type(y) is int and y < 4096 and x[0] == 'h':
                    if type(x[2]) is int and 0 <= x[2] < 4096:
                        out.add(('h', x[1], f(x[2], y)))
                    else:
                        out.add(('h', x[1], ('s', 1, 0)))
                    continue
                if type(y) is int and x[0] == 's' and x[1] > 1 and x[1] & (x[1] - 1) == 0:
                    # the low bits of x are known (x = r mod 2^j): they combine with the constant's
                    out.add(('s', x[1], f(x[2], y) % x[1]))
                    continue
                if type(y) is int and x[0] == 'b':
                    if f(1, 1) == 1:        # or: the constant's set bits become known ones
                        m2 = x[1] | y
                        v2 = (x[2] | y) & m2
                    else:                   # xor: the known bits flip where the constant has ones
                        m2 = x[1]
                        v2 = (x[2] ^ y) & m2
                    out.add(v2 if m2 == MASK else ('b', m2, v2))
                    continue
                return TOPV
        return self.norm(out) if out else TOPV

    def urange_op(self, X, Y, kind):
        """x >> y, x / y, x % y: exact on integers; an unknown integer with an exact operand
        gets the resulting range"""
        out = set()
        for x in X:
            for y in Y:
                if type(x) is int and type(y) is int:
                    if kind == 'RSh':
                        out.add(x >> (y & 63))
                    elif y:
                        out.add(x // y if kind == 'UDiv' else x % y)
                    continue
                if type(y) is int and type(x) is not int and x[0] == 's':
                    lo, hi = s_bounds(x)
                    if kind == 'RSh':
                        k = y & 63
                        if x[1] % (1 << k) == 0 and x[1] > 1:
                            a = sb(x[1] >> k, x[2] >> k, lo >> k, hi >> k)
                        else:
                            a = sb(1, 0, lo >> k, hi >> k)
                        out.add(a)
                        continue
                    if y == 0:
                        continue
                    if kind == 'UDiv':
                        out.add(sb(1, 0, lo // y, hi // y))
                    else:
                        out.add(x if hi < y else sb(1, 0, 0, y - 1))
                    continue
                if type(y) is int and y and kind == 'URem':
                    out.add(sb(1, 0, 0, y - 1))
                    continue
                if type(y) is int and kind == 'RSh' and (y & 63):
                    out.add(sb(1, 0, 0, MASK >> (y & 63)))
                    continue
                if type(y) is int and y and kind == 'UDiv':
                    out.add(sb(1, 0, 0, MASK // y))
                    continue
                return TOPV
        return self.norm(out) if out else TOPV

    def ints_op(self, X, Y, f):
        out = set()
        for x in X:
            for y in Y:
                if type(x) is int and type(y) is int:
                    r = f(x, y)
                    if r is None:
                        continue          # faults for this pair
                    out.add(r & MASK)
                else:
                    return TOPV
        return self.norm(out) if out else None

    # ------------------------------------------------------------------ comparisons
    def bounds(self, a):
        if type(a) is int:
            return a, a
        k = a[0]
        if k == 'h':
            return HEAP_LO, HEAP_HI - 1
        if k == 'i':
            return 0x400000000, 0x4ffffffff
        if k == 'k':
            fb = 0x200000000 + a[1] * self.stride
            return a[2], (a[3] if len(a) == 4 else fb + FRAME - 1)
        if k == 'r':
            return 0, 0x1ffffffff
        if k == 's' and len(a) == 5:
            return a[3], a[4]
        return 0, MASK

    def cmp_pair(self, op, x, y, w):
        """set of possible outcomes of `x op y`"""
        if w == 32:
            if type(x) is int and type(y) is int:
                x &= 0xffffffff
                y &= 0xffffffff
            else:
                return (True, False)
        if type(x) is int and type(y) is int:
            return (self.cmp_exact(op, x, y, w),)
        if op in ('Eq', 'Ne'):
            if type(y) is not int:
                x, y = y, x
            if type(y) is int and type(x) is not int and x[0] == 'b':
                return (op == 'Ne',) if (y & x[1]) != x[2] else (True, False)
            if type(y) is int and type(x) is not int and x[0] == 's':
                m = x[1]
                if m > 1 and m & (m - 1) == 0 and y % m != x[2]:
                    return (op == 'Ne',)
                lx, hx = s_bounds(x)
                if y < lx or y > hx:
                    return (op == 'Ne',)
                return (True, False)
            lx, hx = self.bounds(x)
            ly, hy = self.bounds(y)
            if hx < ly or hy < lx:
                return (op == 'Ne',)
            return (True, False)
        if op == 'Set':
            return (True, False)
        lx, hx = self.bounds(x)
        ly, hy = self.bounds(y)
        if op in ('SGt', 'SGe', 'SLt', 'SLe'):
            if (lx >> 63) != (hx >> 63) or (ly >> 63) != (hy >> 63):
                return (True, False)
            lx, hx, ly, hy = sgn(lx), sgn(hx), sgn(ly), sgn(hy)
            op = op[1:]
        else:
            op = op[1:]
        if op == 'Gt':
            if lx > hy: return (True,)
            if hx <= ly: return (False,)
        elif op == 'Ge':
            if lx >= hy: return (True,)
            if hx < ly: return (False,)
        elif op == 'Lt':
            if hx < ly: return (True,)
            if lx >= hy: return (False,)
        elif op == 'Le':
            if hx <= ly: return (True,)
            if lx > hy: return (False,)
        return (True, False)

    @staticmethod
    def cmp_exact(op, x, y, w):
        if op == 'Eq': return x == y
        if op == 'Ne': return x != y
        if op == 'Set': return (x & y) != 0
        if op in ('SGt', 'SGe', 'SLt', 'SLe'):
            if w == 32:
                x = x - (1 << 32) if x >> 31 else x
                y = y - (1 << 32) if y >> 31 else y
            else:
                x, y = sgn(x), sgn(y)
            op = op[1:]
        else:
            op = op[1:]
        if op == 'Gt': return x > y
        if op == 'Ge': return x >= y
        if op == 'Lt': return x < y
        if op == 'Le': return x <= y
        raise ValueError(op)

    @staticmethod
    def int_hull(V):
        """the unsigned range covering a value made of exact integers and bounded unknown
        integers; None if it holds anything else"""
        lo, hi = None, None
        for a in V:
            if type(a) is int:
                l, h = a, a
            elif a[0] == 's' and len(a) == 5:
                l, h = a[3], a[4]
            else:
                return None
            lo = l if lo is None or l < lo else lo
            hi = h if hi is None or h > hi else hi
        return None if lo is None else (lo, hi)

    def branch(self, op, X, Y, w):
        """(feasible taken?, refined X, refined Y), (feasible fallthrough?, X', Y')"""
        tx, ty, fx, fy = set(), set(), set(), set()
        for x in X:
            for y in Y:
                r = self.cmp_pair(op, x, y, w)
                if True in r:
                    tx.add(x); ty.add(y)
                if False in r:
                    fx.add(x); fy.add(y)
        if w == 64 and op in NEGOP:
            # narrow unknown integers to the range where the outcome holds against the other
            # side's possible values
            def nar(o, A, B, outcome):
                h = self.int_hull(B)
                if h is None or all(type(a) is int or a[0] not in ('s', 'z') for a in A):
                    return A
                return {b for b in (refine_atom(o, a, h[0], h[1], outcome) for a in A) if b is not None}
            tx, ty = nar(op, tx, ty, True), nar(SWAPOP[op], ty, tx, True)
            fx, fy = nar(op, fx, fy, False), nar(SWAPOP[op], fy, fx, False)
            if not tx or not ty:
                tx, ty = set(), set()
            if not fx or not fy:
                fx, fy = set(), set()
        taken = (bool(tx), frozenset(tx), frozenset(ty))
        fall = (bool(fx), frozenset(fx), frozenset(fy))
        # equality with one exact value pins the other side
        if op == 'Eq' and w == 64:
            if len(Y) == 1 and type(next(iter(Y))) is int and tx:
                taken = (True, frozenset(Y), taken[2])
            elif len(X) == 1 and type(next(iter(X))) is int and ty:
                taken = (True, taken[1], frozenset(X))
        if op == 'Ne' and w == 64:
            if len(Y) == 1 and type(next(iter(Y))) is int and fx:
                fall = (True, frozenset(Y), fall[2])
            elif len(X) == 1 and type(next(iter(X))) is int and fy:
                fall = (True, fall[1], frozenset(X))
        return taken, fall

    # ------------------------------------------------------------------ heap
    def heap_read8(self, obj, off):
        """values of the 8 bytes at an exact offset of an object (flow-insensitive)"""
        base = off & ~7 if type(off) is int else None
        vals = set()
        v = self.heap_in.get((obj, base))
        if v is not None:
            vals |= v
        v = self.heap_out.get((obj, base))
        if v is not None:
            vals |= v
        vals.add(0)
        ptrcell = BOUNDS and ((obj, base) in self.ptrcells_in or (obj, base) in self.ptrcells_out)
        for (o, m, r), v in list(self.hclass_in.items()) + list(self.hclass_out.items()):
            if o == obj and (off - r) % m == 0:
                if ptrcell:
                    # typed memory: data written at an unknown offset cannot land in a cell that
                    # holds a whole pointer
                    vals |= {a for a in v if a == 0 or self.kind_of(a) != 0}
                else:
                    vals |= v
        return self.norm(self.with_wild(vals))

    def with_wild(self, vals):
        if not any(self.wild_in) and not any(self.wild_out):
            return vals
        kinds = {self.kind_of(a) for a in vals if a != 0}
        if not kinds:
            kinds = {0, 1, 2}          # a cell never written precisely: any kind
        out = set(vals)
        for k in kinds:
            out |= self.wild_in[k]
            out |= self.wild_out[k]
        return out

    def heap_read_any(self, obj, sm):
        """values of any 8 bytes at offsets congruent sm[2] mod sm[1] (sm[1] == 1: anywhere).
        A read that can straddle a cell (its offset not a multiple of 8 away from the cell's)
        mixes bytes of neighbouring cells: unknown, unless the cell holds whole pointers, which
        typed memory never reads in part"""
        vals = {0}
        m0, r0 = sm[1], sm[2]
        mixed = False
        for src, cells, ptrs in ((self.heap_in, self.objcells_in, self.ptrcells_in),
                                 (self.heap_out, self.objcells_out, self.ptrcells_out)):
            g = m0 if m0 > 1 else 1
            for off in cells.get(obj, ()):
                d = (off - r0) % g
                partial = g < 8 or 0 < d < 8 or 0 < g - d < 8
                if d == 0 or partial:
                    vals |= src.get((obj, off), ZERO)
                    if partial and not ((obj, off) in self.ptrcells_in or (obj, off) in self.ptrcells_out):
                        mixed = True
        for (o, m, r), v in list(self.hclass_in.items()) + list(self.hclass_out.items()):
            if o == obj:
                # the class's 8-byte cells (offsets r mod m) meet a read at offsets r0 mod m0
                # only if some combination of the strides brings them within 8 bytes
                g = math.gcd(m, m0) if m > 1 and m0 > 1 else 1
                d = (r - r0) % g
                partial = g < 8 or 0 < d < 8 or 0 < g - d < 8
                if d == 0 or partial:
                    vals |= v
                    if partial and not (all(a == 0 or self.kind_of(a) != 0 for a in v)
                                        and any(a != 0 for a in v)):
                        mixed = True
        if mixed:
            return TOPV
        return self.norm(self.with_wild(vals))

    def nonnull_ptr(self, a):
        if type(a) is int:
            return a != 0 and self.region(a) in ('k', 'h', 'i', 'r')
        return a[0] in ('h', 'k', 'i', 'r')

    def has_stack(self, val):
        for a in val:
            if type(a) is int:
                if a >> 32 == 2:
                    return True
            elif a[0] == 'k' or (a[0] == 'b' and (a[1] >> 32) and ((a[2] >> 32) & (a[1] >> 32)) == 2 & (a[1] >> 32)):
                return True
        return False

    def heap_write(self, obj, off, w, val):
        if off == ANCHOR:
            off = 0
        if self.has_stack(val):
            self.stack_escapes += 1
        if type(off) is int and BOUNDS:
            sz = self.obj_size(obj)
            if sz is not None and (off < 0 or off + w > sz):
                self.oob_writes += 1
                return
            base_ = off & ~7
            if w == 8 and off == base_:
                if any(self.kind_of(a) != 0 for a in val if a != 0):
                    self.ptrcells_out.add((obj, base_))
            else:
                # a partial or unaligned write over a cell that holds a whole pointer does not
                # happen (typed memory: pointer fields are written as aligned 8-byte values)
                hit = [(obj, base_)] + ([(obj, base_ + 8)] if off - base_ + w > 8 else [])
                if any(c in self.ptrcells_in or c in self.ptrcells_out for c in hit):
                    self.typed_drops += 1
                    return
        elif type(off) is not int and BOUNDS and off[0] == 's' and off[1] > 1:
            sz = self.obj_size(obj)
            if sz is not None and off[2] % off[1] + w > sz:
                self.oob_writes += 1          # every offset congruent r mod m lies past the end
                return
        if DHW and DHW in str(obj) and (T in val or w != 8) and (obj, str(off)) not in self._dhw:
            self._dhw.add((obj, str(off)))
            print('HW', obj, off, w, sorted(map(str, val))[:4], 'at', getattr(self, 'cur_pc', None), flush=True)
        if type(off) is int:
            base = off & ~7
            sh = off - base
            if w == 8 and sh == 0:
                nv = val
            else:
                old = self.heap_read8(obj, base)
                nv = self.compose(old, val, sh, w)
            k = (obj, base)
            cur = self.heap_out.get(k)
            self.heap_out[k] = nv if cur is None else self.join(cur, nv)
            self.objcells_out[obj].add(base)
            if sh + w > 8:
                rest = self.shift_out(val, 8 - sh, w)
                self.heap_write(obj, base + 8, sh + w - 8, rest)
        else:
            m, r = off[1], off[2] % off[1] if off[1] > 1 else 0
            if m % 8 == 0 and r % 8 == 0 and w == 8:
                keys = [((obj, m, r), val)]
            elif m % 8 == 0:
                r8 = r - r % 8
                keys = [((obj, m, r8), TOPV)]
                if r % 8 + w > 8:
                    keys.append(((obj, m, (r8 + 8) % m), TOPV))
            else:
                keys = [((obj, 1, 0), TOPV)]
            for k, nv in keys:
                cur = self.hclass_out.get(k)
                self.hclass_out[k] = nv if cur is None else self.join(cur, nv)

    def compose(self, old, val, sh, w):
        """8-byte cell values after writing w bytes of val at byte offset sh; bytes of an unknown
        cell that the write does not cover stay unknown: ('b', known-bit mask, value)"""
        if w == 8 and sh == 0:
            return val
        n = min(w, 8 - sh)
        msk = ((1 << (8 * n)) - 1) << (8 * sh)
        out = set()
        if any(type(v) is not int for v in val):
            # v20: the written bytes are unknown, the bytes outside the write keep what the old
            # value knew of them
            for o in old:
                if type(o) is int:
                    m2 = ~msk & MASK
                    x = o & m2
                elif o[0] == 'b':
                    m2 = o[1] & ~msk & MASK
                    x = o[2] & m2
                else:
                    return TOPV
                if m2 == 0:
                    return TOPV
                out.add(('b', m2, x))
            return self.norm(out)
        for o in old:
            for v in val:
                nv = (v << (8 * sh)) & msk
                if type(o) is int:
                    out.add((o & ~msk & MASK) | nv)
                elif o[0] == 'b':
                    m2 = o[1] | msk
                    x = (o[2] & ~msk & MASK) | nv
                    out.add(x if m2 == MASK else ('b', m2, x))
                elif o[0] == 's' and o[1] == 1:
                    out.add(('b', msk, nv))
                else:
                    return TOPV
        return self.norm(out)

    def shift_out(self, val, nbytes, w):
        out = set()
        for v in val:
            if type(v) is int:
                out.add(v >> (8 * nbytes))
            else:
                return TOPV
        return self.norm(out)

    def extract(self, cell, sh, w):
        if sh == 0 and w == 8:
            return cell
        out = set()
        want = ((1 << (8 * w)) - 1) << (8 * sh)
        for c in cell:
            if type(c) is int:
                out.add((c >> (8 * sh)) & ((1 << (8 * w)) - 1))
            elif c[0] == 'b' and (c[1] & want) == want:
                out.add((c[2] >> (8 * sh)) & ((1 << (8 * w)) - 1))
            else:
                return TOPV
        return self.norm(out)

    # ------------------------------------------------------------------ syscalls
    def syscall(self, act, st, pc, name):
        """effects of a syscall on the state; returns False if the path ends"""
        r = st.regs
        if name in NEVER:
            return False
        if name in ('sol_memcpy_', 'sol_memmove_'):
            act.copy(st, pc, r[1], r[2], r[3])
            r[0] = ZERO
        elif name == 'sol_memset_':
            act.fill(st, pc, r[1], r[2], r[3])
            r[0] = ZERO
        elif name == 'sol_memcmp_':
            act.store(st, pc, r[4], 4, TOPV)
            r[0] = ZERO
        elif name in ('sol_try_find_program_address',):
            act.store_bytes_top(st, pc, r[4], 32)
            act.store(st, pc, r[5], 1, TOPV)
            r[0] = frozenset([0, 1])
        elif name == 'sol_create_program_address':
            act.store_bytes_top(st, pc, r[4], 32)
            r[0] = frozenset([0, 1])
        elif name == 'sol_get_sysvar':
            act.store_bytes_top(st, pc, r[2], None, r[4])
            r[0] = TOPV
        elif name == 'sol_get_rent_sysvar':
            act.store_bytes_top(st, pc, r[1], 24)
            r[0] = ZERO
        elif name == 'sol_get_clock_sysvar':
            act.store_bytes_top(st, pc, r[1], 40)
            r[0] = ZERO
        elif name in ('sol_get_last_restart_slot',):
            act.store_bytes_top(st, pc, r[1], 8)
            r[0] = ZERO
        elif name in ('sol_sha256', 'sol_keccak256', 'sol_blake3'):
            act.store_bytes_top(st, pc, r[3], 32)
            r[0] = ZERO
        elif name == 'sol_secp256k1_recover':
            act.store_bytes_top(st, pc, r[4], 64)
            r[0] = TOPV
        elif name == 'sol_get_return_data':
            act.store_bytes_top(st, pc, r[1], None, r[2])
            act.store_bytes_top(st, pc, r[3], 32)
            r[0] = TOPV
        elif name == 'sol_get_processed_sibling_instruction':
            act.store_bytes_top(st, pc, r[2], 16)
            act.store_bytes_top(st, pc, r[3], 32)
            act.store_bytes_top(st, pc, r[4], None, TOPV)
            act.store_bytes_top(st, pc, r[5], None, TOPV)
            r[0] = TOPV
        elif name == 'sol_curve_multiscalar_mul':
            act.store_bytes_top(st, pc, r[5], 32)
            r[0] = TOPV
        elif name in ('sol_log_', 'sol_log_64_', 'sol_log_pubkey', 'sol_log_data', 'sol_log_compute_units_',
                      'sol_set_return_data'):
            r[0] = ZERO
        elif name in ('sol_invoke_signed_c', 'sol_invoke_signed_rust'):
            # v19: a cross-program invocation returns only on success: when the callee or the
            # runtime's checks fail, the runtime ends the calling instruction, which never sees a
            # nonzero result
            r[0] = ZERO
        elif name in ('sol_get_stack_height', 'sol_curve_validate_point', 'sol_remaining_compute_units'):
            r[0] = TOPV
        else:
            raise NotImplementedError('syscall %s at %d' % (name, pc))
        for i in (1, 2, 3, 4, 5):
            r[i] = TOPV
        return True

    # ------------------------------------------------------------------ driver
    def generalize(self, v):
        """a value with its non-pointer integers (other than small tags) made unknown except for
        their magnitude: they become one range [0, 2^k - 1] (a recursion on a shrinking count
        still reaches its base case)"""
        out = set()
        mag = -1
        for a in v:
            if type(a) is int:
                if a < 256 or self.region(a) in ('k', 'h', 'i', 'r'):
                    out.add(a)
                else:
                    mag = max(mag, a)
            elif a[0] == 's':
                if len(a) != 5:
                    return TOPV
                mag = max(mag, a[4])
            else:
                out.add(a)
        if mag >= 0:
            out.add(sb(1, 0, 0, (1 << mag.bit_length()) - 1))
        return self.norm(out)

    def analyze(self, g, depth, regs, cur, parent, parent_ov, callpc, force_gen=False):
        """result of calling g: [(exit regs r0..r5, cur, effects)] or None if it never returns"""
        gen = force_gen or self.nctx[g] >= BUDGET
        args = tuple(self.generalize(x) for x in regs[1:6]) if gen else tuple(regs[1:6])
        key = (g, depth, args, cur, gen)
        lst = self.memo.get(key)
        if lst:
            for readset, res, esc in lst:
                ok = True
                for a, v in readset.items():
                    cv = parent.read8(parent_ov, a)
                    if gen:
                        cv = self.generalize(cv)
                    if cv != v:
                        ok = False
                        break
                if ok:
                    self.memo_hits += 1
                    if esc:
                        self.stack_escapes += 1
                    return res
        # depth-relative reuse: the same function entered deeper with the same arguments and
        # caller cells up to a shift of every stack address by whole frames behaves the same,
        # except that a deeper activation can call less deep; a result computed at a shallower
        # depth therefore covers it. Only at depth >= RELMIN (deeper than the traces reach, so
        # the per-depth validation never relies on it) and only for activations that left no
        # stack address in the heap or the wild sets.
        rkey = None
        if depth >= RELMIN:
            rargs = self.relv_tuple(args, depth)
            if rargs is not None:
                rkey = (g, rargs, cur, gen)
                for rread, rres, d0 in self.rmemo.get(rkey, ()):
                    if d0 > depth:
                        continue
                    ok = True
                    for (rf, ro), rv in rread:
                        a = 0x200000000 + (rf + depth) * self.stride + ro
                        cv = parent.read8(parent_ov, a)
                        if gen:
                            cv = self.generalize(cv)
                        if self.relv(cv, depth) != rv:
                            ok = False
                            break
                    if ok:
                        self.rmemo_hits += 1
                        return self.absres(rres, depth)
        if not gen:
            self.nctx[g] += 1
        act = Activation(self, g, depth, parent, parent_ov, callpc)
        act.gen = gen
        if g in DRES:
            res0 = None
        r2 = list(regs)
        if gen:
            for i in range(1, 6):
                r2[i] = args[i - 1]
        esc0 = self.stack_escapes
        res = act.run(r2, cur)
        esc = self.stack_escapes != esc0
        if g in DRES and DRES[g] > 0:
            DRES[g] -= 1
            print('DRES g', g, 'depth', depth, 'groups', 0 if not res else len(res))
            for regs_, cur_, eff in (res or []):
                print('   r0', sorted(map(str, regs_[0]))[:4], 'cur', sorted(cur_),
                      [(k - (0x200000000 + (depth - 1) * self.stride + FRAME), may, sorted(map(str, v))[:5])
                       for k, (v, may) in sorted(eff.items(), key=str) if type(k) is int
                       and (k - (0x200000000 + (depth - 1) * self.stride + FRAME)) >= int(os.environ.get('DRESLO', '-100000'))][:int(os.environ.get('DRESK', '8'))])
        self.memo.setdefault(key, []).append((act.readset, res, esc))
        if not esc and depth >= 1 and (rkey is not None or depth < RELMIN):
            rargs = self.relv_tuple(args, depth)
            if rargs is not None:
                rread = []
                for a, v in act.readset.items():
                    fi = (a - 0x200000000) // self.stride
                    rv = self.relv(v, depth)
                    if rv is None:
                        rread = None
                        break
                    rread.append(((fi - depth, a - (0x200000000 + fi * self.stride)), rv))
                rres = self.relres(res, depth) if rread is not None else None
                if rres is not None:
                    self.rmemo.setdefault((g, rargs, cur, gen), []).append((tuple(rread), rres, depth))
        return res

    # ---- depth-relative forms (stack addresses as (frame - depth, offset))
    def relv(self, v, depth):
        """a value with its stack addresses made relative to depth; None if some atom cannot
        be shifted (a partially known value with stack-like bits)"""
        out = []
        for a in v:
            if type(a) is int:
                if a >> 32 == 2:
                    fi = (a - 0x200000000) // self.stride
                    out.append(('@', fi - depth, a - (0x200000000 + fi * self.stride)))
                else:
                    out.append(a)
            elif a[0] == 'k':
                fb = 0x200000000 + a[1] * self.stride
                out.append(('@k', a[1] - depth, a[2] - fb) + ((a[3] - fb,) if len(a) == 4 else ()))
            elif a[0] == 'b' and (a[1] >> 32) and ((a[2] >> 32) & (a[1] >> 32)) == 2 & (a[1] >> 32):
                return None
            else:
                out.append(a)
        return frozenset(out)

    def absv(self, v, depth):
        out = set()
        for a in v:
            if type(a) is not int and a[0] == '@':
                out.add(0x200000000 + (a[1] + depth) * self.stride + a[2])
            elif type(a) is not int and a[0] == '@k':
                fi = a[1] + depth
                fb = 0x200000000 + fi * self.stride
                out.add(('k', fi, fb + a[2]) + ((fb + a[3],) if len(a) == 4 else ()))
            else:
                out.add(a)
        return frozenset(out)

    def relv_tuple(self, vals, depth):
        out = []
        for v in vals:
            r = self.relv(v, depth)
            if r is None:
                return None
            out.append(r)
        return tuple(out)

    def relres(self, res, depth):
        if res is None:
            return ('none',)
        out = []
        for regs_, cur_, eff in res:
            rr = self.relv_tuple(regs_, depth)
            if rr is None:
                return None
            re_ = []
            for k, (v, may) in eff.items():
                if type(k) is int:
                    fi = (k - 0x200000000) // self.stride
                    rv = self.relv(v, depth)
                    if rv is None:
                        return None
                    re_.append((('@', fi - depth, k - (0x200000000 + fi * self.stride)), rv, may))
                else:
                    fi = k[1]
                    fb = 0x200000000 + fi * self.stride
                    re_.append(((k[0], fi - depth), v - fb, may))     # wipe bound as an offset
            out.append((rr, cur_, tuple(re_)))
        return tuple(out)

    def absres(self, rres, depth):
        if rres == ('none',):
            return None
        out = []
        for rr, cur_, re_ in rres:
            regs_ = tuple(self.absv(v, depth) for v in rr)
            eff = {}
            for k, v, may in re_:
                if k[0] == '@':
                    fi = k[1] + depth
                    eff[0x200000000 + fi * self.stride + k[2]] = (self.absv(v, depth), may)
                else:
                    fi = k[1] + depth
                    eff[(k[0], fi)] = (0x200000000 + fi * self.stride + v, may)
            out.append((regs_, cur_, eff))
        return out

    def analyze_rec(self, g, depth, cur, parent, parent_ov, callpc):
        """a deeply recursive call: g analysed once with unknown arguments (its pointer
        arguments are unknown, so by premise W it changes no tracked cell); a call that recurs
        while that analysis runs returns unknown registers"""
        key = ('rec', g, cur)
        if key in self.memo:
            r = self.memo[key]
            if r is None:          # in progress
                self.rec_cut += 1
                return [(tuple([TOPV] * 6), cur | frozenset([1]), {})]
            return r
        self.memo[key] = None
        act = Activation(self, g, depth, parent, parent_ov, callpc)
        act.gen = True
        regs = [TOPV] * 11
        res = act.run(regs, cur)
        # nothing of the caller is known to the analysis: drop effects on its cells
        if res:
            res = [(r, c, {}) for r, c, e in res]
        self.memo[key] = res
        return res

    def run_once(self, limit):
        self.reset_results()
        self.limit = limit
        im = self.im
        regs = [ZERO] * 11
        regs[1] = frozenset([0x400000000])
        regs[2] = frozenset([('i',)])
        root = Activation(self, None, -1, None, None, None)
        root.depth = -1
        res = self.analyze(im.entry, 0, regs, ZERO, root, {}, None)
        return res

    def run(self, limit=int(os.environ.get('AILIMIT', '50000000')), rounds=12):
        hist = []
        for k in range(rounds):
            t0 = time.time()
            self.run_once(limit)
            grew = self.merge_heap()
            hist.append(dict(round=k, steps=self.steps, activations=self.activations, memo_hits=self.memo_hits,
                             rel_hits=self.rmemo_hits, reached=len(self.reached), grew=grew,
                             secs=round(time.time() - t0, 1)))
            self.log(self.name, hist[-1])
            if not grew:
                break
        else:
            raise RuntimeError('heap fixpoint not reached in %d rounds' % rounds)
        return hist

    def kind_of(self, a):
        """0 data, 1 pointer to heap/stack/input, 2 code or rodata address"""
        if type(a) is int:
            rg = self.region(a)
            if rg in ('k', 'h', 'i'):
                return 1
            if rg == 'r':
                return 2
            return 0
        k = a[0]
        if k in ('h', 'k', 'i'):
            return 1
        if k == 'r':
            return 2
        return 0

    def add_wild(self, val, pc):
        """a store through an unbounded address: by type safety it may change any heap cell
        holding values of the same kind (data, pointer, code/rodata address)"""
        if self.has_stack(val):
            self.stack_escapes += 1
        if DWILD and any(str(a) == DWILD for a in val) and self._dwild < 4:
            self._dwild += 1
            print('WILD', DWILD, 'at pc', pc, 'depth', self.cur_depth, flush=True)
        for a in val:
            self.wild_out[self.kind_of(a)].add(a)
        self.w_events.add(pc)
        self.w_events_depth.add((pc, self.cur_depth))

    def note_size(self, obj, size):
        """an allocation of obj with `size` bytes (None: unknown)"""
        old = self.objsize_out.get(obj, -1)
        if old is None:
            return
        if size is None:
            self.objsize_out[obj] = None
        elif size > old:
            self.objsize_out[obj] = size

    def obj_size(self, obj):
        a = self.objsize_in.get(obj, -1)
        b = self.objsize_out.get(obj, -1)
        if a is None or b is None:
            return None
        m = max(a, b)
        return None if m < 0 else m

    def merge_heap(self):
        grew = False
        if not self.ptrcells_out <= self.ptrcells_in:
            self.ptrcells_in |= self.ptrcells_out
            # writes accepted before these cells were known may have been dropped now: restart
            self.heap_in, self.hclass_in = {}, {}
            self.objcells_in = collections.defaultdict(set)
            self.wild_in = (frozenset(), frozenset(), frozenset())
            for o, sz in self.objsize_out.items():
                old = self.objsize_in.get(o, -1)
                self.objsize_in[o] = None if (sz is None or old is None) else max(sz, old)
            return True
        for o, sz in self.objsize_out.items():
            old = self.objsize_in.get(o, -1)
            new = None if (sz is None or old is None) else max(sz, old)
            if new != old:
                self.objsize_in[o] = new
                grew = True
        nw = tuple(self.norm(set(self.wild_in[i]) | self.wild_out[i]) if (self.wild_in[i] or self.wild_out[i])
                   else frozenset() for i in range(3))
        if nw != self.wild_in:
            self.wild_in = nw
            grew = True
        for k, v in self.heap_out.items():
            old = self.heap_in.get(k)
            nv = v if old is None else self.join(old, v)
            if nv != old:
                self.heap_in[k] = nv
                self.objcells_in[k[0]].add(k[1])
                grew = True
        for k, v in self.hclass_out.items():
            old = self.hclass_in.get(k)
            nv = v if old is None else self.join(old, v)
            if nv != old:
                self.hclass_in[k] = nv
                grew = True
        return grew


class State:
    __slots__ = ('regs', 'cur', 'ov', 'der')

    def __init__(self, regs, cur, ov, der=None):
        self.regs = regs
        self.cur = cur
        self.ov = ov
        self.der = der if der is not None else {}

    def copy(self):
        return State(list(self.regs), self.cur, dict(self.ov), dict(self.der))


class Activation:
    def __init__(self, ai, g, depth, parent, parent_ov, callpc):
        self.ai = ai
        self.g = g
        self.depth = depth
        self.parent = parent
        self.parent_ov = parent_ov
        self.readset = {}
        self.gen = False
        self.callpc = callpc
        if parent is not None and parent.g is not None:
            self.ctx = (parent.ctx + (callpc,))[-CTXK:]
        else:
            self.ctx = ()
        if g is not None:
            ai.activations += 1
            ai.facts[g] += 1

    # ---- stack cells (aligned 8-byte keys); ov values are (value, may)
    def frame_of(self, a):
        return (a - 0x200000000) // self.ai.stride

    def read8(self, ov, key):
        fi = (key - 0x200000000) // self.ai.stride
        e = ov.get(key)
        if e is not None:
            v, may = e
            if may:
                return self.ai.join(v, self.ext(key, fi))
            return v
        m = ov.get(('smash', fi))
        if m is not None and key + 8 > m[0]:
            mh = ov.get(('smashhi', fi))
            if mh is None or key < mh[0]:
                return TOPV
        if fi >= self.depth:
            return TOPV
        return self.ext(key, fi)

    def ext(self, key, fi):
        if self.parent is None or self.parent.g is None:
            return TOPV
        v = self.readset.get(key)
        if v is None:
            v = self.parent.read8(self.parent_ov, key)
            if self.gen:
                v = self.ai.generalize(v)
            self.readset[key] = v
        return v

    def write8(self, ov, key, val, strong):
        fi = (key - 0x200000000) // self.ai.stride
        if strong:
            ov[key] = (val, False)
            return
        if PREMU and fi == self.depth and key not in ov:
            m = ov.get(('smash', fi))
            mh = ov.get(('smashhi', fi))
            if m is None or key + 8 <= m[0] or (mh is not None and key >= mh[0]):
                # premise U: a frame cell is never read before this activation writes it, so the
                # paths that leave it unwritten never observe it
                ov[key] = (val, False)
                return
        cur = self.read8(ov, key)
        e = ov.get(key)
        nv = self.ai.join(cur, val)
        ov[key] = (nv, False) if (e is not None and not e[1]) or fi >= self.depth else (nv, True) if e is None else (nv, e[1])

    def smash(self, ov, fi, lo=None, hi=None):
        """every cell of frame fi from lo (default: the frame base) up to hi (exclusive;
        default: the frame top) may have changed"""
        if lo is None:
            lo = 0x200000000 + fi * self.ai.stride
        if DSMASH >= 0 and fi == DSMASH and self.ai._dsm < 8:
            self.ai._dsm += 1
            print('SMASH frame', fi, 'lo %#x' % lo, 'hi', None if hi is None else '%#x' % hi, 'by g', self.g, 'depth', self.depth, 'pc', getattr(self.ai, 'cur_pc', None), flush=True)
        for k in list(ov.keys()):
            if type(k) is int and (k - 0x200000000) // self.ai.stride == fi and k + 8 > lo \
                    and (hi is None or k < hi):
                ov[k] = (TOPV, False)
        m = ov.get(('smash', fi))
        mh = ov.get(('smashhi', fi))
        if m is None:
            ov[('smash', fi)] = (lo, False)
            if hi is not None:
                ov[('smashhi', fi)] = (hi, False)
        else:
            ov[('smash', fi)] = (min(lo, m[0]), False)
            if hi is None or mh is None:
                ov.pop(('smashhi', fi), None)
            else:
                ov[('smashhi', fi)] = (max(hi, mh[0]), False)

    # ---- typed memory access
    def load(self, st, pc, addr, w):
        ai = self.ai
        out = set()
        for a in addr:
            if type(a) is int:
                rg = ai.region(a)
                if rg == 'k':
                    out |= self.stack_load(st.ov, a, w)
                elif rg == 'h':
                    if a == HEAP_LO and w == 64:
                        if 0 in st.cur:
                            out.add(0)
                        if 1 in st.cur:
                            out.add(('h', (pc, self.ctx), ANCHOR))
                    else:
                        out |= self.heap_load('H0', a - HEAP_LO, w)
                elif rg == 'i':
                    return TOPV
                elif rg == 'r':
                    v = ai.ro(a, w // 8)
                    if v is None:
                        return TOPV
                    out.add(v)
                else:
                    ai.faults[pc] += 1
            else:
                k = a[0]
                if k == 'h':
                    out |= self.heap_load(a[1], a[2], w)
                elif k == 'z' and ai.v == 0:
                    ai.faults[pc] += 1      # below the program region (or wrapped): faults on v0
                elif k == 's' and len(a) == 5 and a[4] < 0x100000000 and ai.v == 0:
                    ai.faults[pc] += 1      # an address below the program region faults on v0
                else:
                    return TOPV
            if T in out:
                return TOPV
        if not out:
            return None
        return ai.norm(out)

    def stack_load(self, ov, a, w):
        nb = w // 8 if w >= 8 else w
        nb = {8: 1, 16: 2, 32: 4, 64: 8}[w]
        key = a & ~7
        sh = a - key
        if sh + nb <= 8:
            return self.ai.extract(self.read8(ov, key), sh, nb)
        lo = self.ai.extract(self.read8(ov, key), sh, 8 - sh)
        hi = self.ai.extract(self.read8(ov, key + 8), 0, sh + nb - 8)
        out = set()
        for x in lo:
            for y in hi:
                if type(x) is int and type(y) is int:
                    out.add(x | (y << (8 * (8 - sh))))
                else:
                    return TOPV
        return self.ai.norm(out)

    def heap_load(self, obj, off, w):
        ai = self.ai
        if off == ANCHOR:
            off = 0
        nb = {8: 1, 16: 2, 32: 4, 64: 8}[w]
        if type(off) is int:
            base = off & ~7
            sh = off - base
            if sh + nb <= 8:
                return ai.extract(ai.heap_read8(obj, base), sh, nb)
            return TOPV
        cell = ai.heap_read_any(obj, off)
        return cell if nb == 8 else TOPV

    def store(self, st, pc, addr, w, val):
        ai = self.ai
        nb = {8: 1, 16: 2, 32: 4, 64: 8}[w] if w in (8, 16, 32, 64) else w
        strong = len(addr) == 1
        for a in addr:
            if type(a) is int:
                rg = ai.region(a)
                if rg == 'k':
                    self.stack_store(st.ov, a, nb, val, strong)
                elif rg == 'h':
                    if a == HEAP_LO:
                        st.cur = frozenset([1]) if strong else ai.join(st.cur, frozenset([1]))
                        # an upward allocator stores the new end: the object's size is that offset
                        # (a downward one stores the start; its size is noted at the subtraction)
                        for v in val:
                            if type(v) is not int and v[0] == 'h':
                                off_ = v[2]
                                if type(off_) is int:
                                    if off_ > 0:
                                        ai.note_size(v[1], off_)
                                elif off_ != ANCHOR:
                                    ai.note_size(v[1], None)
                            elif type(v) is int and ai.region(v) == 'h':
                                ai.note_size('H0', None)
                    else:
                        ai.heap_write('H0', a - HEAP_LO, nb, val)
                elif rg == 'i' or rg == 'r':
                    pass
                else:
                    ai.faults[pc] += 1
            else:
                k = a[0]
                if k == 'h':
                    ai.heap_write(a[1], a[2], nb, val)
                elif k == 'k':
                    self.smash(st.ov, a[1], a[2], a[3] + nb if len(a) == 4 else None)
                elif k in ('i', 'r'):
                    pass
                elif k == 'z' and ai.v == 0:
                    ai.faults[pc] += 1
                elif k == 's' and len(a) == 5 and a[4] < 0x100000000 and ai.v == 0:
                    ai.faults[pc] += 1
                else:
                    ai.add_wild(val if nb == 8 else TOPV, pc)
                    if pc not in ai.w_samples:
                        ai.w_samples[pc] = (sorted(map(str, addr))[:5], self.g, self.ctx)

    def stack_store(self, ov, a, nb, val, strong):
        ai = self.ai
        key = a & ~7
        sh = a - key
        if sh == 0 and nb == 8:
            self.write8(ov, key, val, strong)
            return
        n1 = min(nb, 8 - sh)
        old = self.read8(ov, key)
        self.write8(ov, key, ai.compose(old, val, sh, n1), strong)
        if sh + nb > 8:
            old2 = self.read8(ov, key + 8)
            rest = ai.shift_out(val, n1, nb)
            self.write8(ov, key + 8, ai.compose(old2, rest, 0, sh + nb - 8), strong)

    def store_bytes_top(self, st, pc, addr, n, nval=None):
        """a syscall writes n bytes (or an unknown count given by nval) of unknown data at addr"""
        ai = self.ai
        nhi = None
        if n is None:
            if nval is not None and len(nval) == 1 and type(next(iter(nval))) is int and next(iter(nval)) <= 1 << 16:
                n = next(iter(nval))
            else:
                n = None
                h_ = ai.int_hull(nval) if nval is not None else None
                nhi = h_[1] if h_ is not None and h_[1] <= 1 << 16 else None
        for a in addr:
            if type(a) is int:
                rg = ai.region(a)
                if rg == 'k':
                    if n is None:
                        self.smash(st.ov, (a - 0x200000000) // ai.stride, a, a + nhi if nhi is not None else None)
                    else:
                        for x in range(a & ~7, a + n, 8):
                            self.write8(st.ov, x, TOPV, False)
                elif rg == 'h':
                    if n is None:
                        ai.heap_write('H0', ('s', 1, 0), 8, TOPV)
                    else:
                        for x in range(a & ~7, a + n, 8):
                            ai.heap_write('H0', x - HEAP_LO, 8, TOPV)
            elif a[0] == 'h':
                if n is None or type(a[2]) is not int:
                    ai.heap_write(a[1], ('s', 1, 0), 8, TOPV)
                else:
                    for x in range(a[2] & ~7, a[2] + n, 8):
                        ai.heap_write(a[1], x, 8, TOPV)
            elif a[0] == 'k':
                ext_ = n if n is not None else nhi
                self.smash(st.ov, a[1], a[2], a[3] + ext_ if len(a) == 4 and ext_ is not None else None)
            elif a[0] in ('i', 'r'):
                pass
            else:
                ai.add_wild(TOPV, pc)

    def copy(self, st, pc, dst, src, n):
        """memcpy/memmove of n bytes from src to dst"""
        ai = self.ai
        nn = next(iter(n)) if len(n) == 1 and type(next(iter(n))) is int else None
        if nn is not None and nn > 1 << 16:
            nn = None
        if nn is None and len(src) == 1 and len(dst) == 1:
            sa_, da_ = next(iter(src)), next(iter(dst))
            sh = self.heap_obj(sa_)
            dh = self.heap_obj(da_)
            if sh is not None and dh is not None and type(sh[1]) is int and type(dh[1]) is int:
                # a heap-to-heap copy of unknown length (realloc): each cell of the source at or
                # above the source offset lands at the same relative offset of the destination
                self.copy_heap_cells(sh, dh)
                return
        if nn is None:
            # unknown length: everything dst may cover becomes what src may hold; a bounded
            # length bounds the stack range it may cover
            nh_ = ai.int_hull(n)
            nhi = nh_[1] if nh_ is not None and nh_[1] <= 1 << 16 else None
            srcv = set()
            for s in src:
                if type(s) is not int and s[0] == 'h':
                    srcv |= ai.heap_read_any(s[1], ('s', 1, 0))
                else:
                    srcv.add(T)
            srcv = ai.norm(srcv)
            for a in dst:
                if type(a) is int and ai.region(a) == 'k':
                    self.smash(st.ov, (a - 0x200000000) // ai.stride, a, a + nhi if nhi is not None else None)
                elif type(a) is int and ai.region(a) == 'h':
                    ai.heap_write('H0', ('s', 1, 0), 8, srcv)
                elif type(a) is not int and a[0] == 'h':
                    ai.heap_write(a[1], ('s', 1, 0), 8, srcv)
                elif type(a) is not int and a[0] == 'k':
                    self.smash(st.ov, a[1], a[2], a[3] + nhi if len(a) == 4 and nhi is not None else None)
                elif (type(a) is int and ai.region(a) in ('i', 'r')) or (type(a) is not int and a[0] in ('i', 'r')):
                    pass
                else:
                    ai.add_wild(srcv, pc)
            return
        if nn == 0:
            return
        # exact length: copy in 8-byte chunks (the tail by bytes)
        o = 0
        while o < nn:
            w = 8 if nn - o >= 8 else 1
            sa = ai.add(src, frozenset([o]))
            da = ai.add(dst, frozenset([o]))
            v = self.load(st, pc, sa, {8: 64, 1: 8}[w])
            if v is None:
                v = TOPV
            self.store(st, pc, da, {8: 64, 1: 8}[w], v)
            o += w

    def heap_obj(self, a):
        """(object, offset) of a heap address atom, or None"""
        ai = self.ai
        if type(a) is int and ai.region(a) == 'h' and a != HEAP_LO:
            return ('H0', a - HEAP_LO)
        if type(a) is not int and a[0] == 'h':
            return (a[1], a[2])
        return None

    def copy_heap_cells(self, sh, dh):
        ai = self.ai
        so, soff = sh
        do, doff = dh
        cells = set(ai.objcells_in.get(so, ())) | set(ai.objcells_out.get(so, ()))
        for off in sorted(cells):
            if off + 8 <= soff:
                continue
            v = ai.heap_read8(so, off)
            rel = off - soff
            ai.heap_write(do, doff + rel, 8, v)
        for (o, m, r), v in list(ai.hclass_in.items()) + list(ai.hclass_out.items()):
            if o == so:
                if m <= 1:
                    ai.heap_write(do, ('s', 1, 0), 8, v)
                else:
                    ai.heap_write(do, ('s', m, (r - soff + doff) % m), 8, v)

    def fill(self, st, pc, dst, c, n):
        ai = self.ai
        nn = next(iter(n)) if len(n) == 1 and type(next(iter(n))) is int else None
        cc = next(iter(c)) if len(c) == 1 and type(next(iter(c))) is int else None
        if nn is not None and nn > 1 << 16:
            nn = None
        if nn is None:
            self.store_bytes_top(st, pc, dst, None)
            return
        word = TOPV if cc is None else frozenset([int.from_bytes(bytes([cc & 0xff]) * 8, 'little')])
        byte = TOPV if cc is None else frozenset([cc & 0xff])
        o = 0
        while o < nn:
            if nn - o >= 8:
                self.store(st, pc, ai.add(dst, frozenset([o])), 64, word)
                o += 8
            else:
                self.store(st, pc, ai.add(dst, frozenset([o])), 8, byte)
                o += 1

    # ---- joins
    def join_state(self, a, b):
        """join of two block-entry states; returns (state, changed relative to a)"""
        ai = self.ai
        changed = False
        regs = list(a.regs)
        for i in range(11):
            if a.regs[i] != b.regs[i]:
                nv = ai.join(a.regs[i], b.regs[i])
                if nv != a.regs[i]:
                    regs[i] = nv
                    changed = True
        cur = a.cur | b.cur
        if cur != a.cur:
            changed = True
        ov = dict(a.ov)
        sm_a = {k[1]: e[0] for k, e in a.ov.items() if type(k) is not int and k[0] == 'smash'}
        sm_b = {k[1]: e[0] for k, e in b.ov.items() if type(k) is not int and k[0] == 'smash'}
        sh_a = {k[1]: e[0] for k, e in a.ov.items() if type(k) is not int and k[0] == 'smashhi'}
        sh_b = {k[1]: e[0] for k, e in b.ov.items() if type(k) is not int and k[0] == 'smashhi'}
        for fi in set(sm_a) | set(sm_b):
            la, lb = sm_a.get(fi), sm_b.get(fi)
            lo = la if lb is None else lb if la is None else min(la, lb)
            if la != lo:
                ov[('smash', fi)] = (lo, False)
                changed = True
            # the joined wipe is bounded above only if every side that wiped is
            hs = [(sh_a.get(fi) if fi in sm_a else -1), (sh_b.get(fi) if fi in sm_b else -1)]
            hs = [h for h in hs if h != -1]
            nh = None if any(h is None for h in hs) else max(hs)
            if nh is None:
                if ('smashhi', fi) in ov:
                    del ov[('smashhi', fi)]
                    changed = True
            elif sh_a.get(fi) != nh or fi not in sm_a:
                ov[('smashhi', fi)] = (nh, False)
                changed = True
        for k in set(a.ov) | set(b.ov):
            if type(k) is not int:
                continue
            fi = (k - 0x200000000) // ai.stride
            ea, eb = a.ov.get(k), b.ov.get(k)
            if ea is not None and eb is not None:
                nv = ai.join(ea[0], eb[0])
                nm = ea[1] or eb[1]
            else:
                e = ea if ea is not None else eb
                olo = (sm_b if ea is not None else sm_a).get(fi)
                ohi = (sh_b if ea is not None else sh_a).get(fi)
                other_smashed = olo is not None and k + 8 > olo and (ohi is None or k < ohi)
                if other_smashed or fi > self.depth or (fi == self.depth and not PREMU):
                    nv, nm = TOPV, False
                elif fi == self.depth:
                    nv, nm = e[0], False     # premise U: unwritten on the other path, never read there
                else:
                    nv, nm = e[0], True
            ne = (nv, nm)
            if ea != ne:
                ov[k] = ne
                changed = True
        der = {k: v for k, v in a.der.items() if b.der.get(k) == v}
        if len(der) != len(a.der):
            changed = True
        return State(regs, cur, ov, der), changed

    def widen_state(self, old, new, hard):
        if hard and DHARD and self.g == DHARD and self.ai._dhard < 6:
            self.ai._dhard += 1
            ch = [i for i in range(11) if old.regs[i] != new.regs[i]]
            print('HARD g', self.g, 'depth', self.depth, 'changed regs', ch,
                  [(i, sorted(map(str, old.regs[i]))[:3], sorted(map(str, new.regs[i]))[:3]) for i in ch][:4], flush=True)
        return self._widen_state(old, new, hard)

    def _widen_state(self, old, new, hard):
        """after many visits every value that still changes is abstracted (region and stride
        kept); after more, it becomes unknown"""
        ai = self.ai
        if hard:
            f = lambda o, v: TOPV
        else:
            f = lambda o, v: ai.widen(ai.widen_bounds(o, v))
        regs = [n if n == o else f(o, n) for o, n in zip(old.regs, new.regs)]
        ov = {}
        for k, e in new.ov.items():
            eo = old.ov.get(k)
            ov[k] = e if (eo == e or type(k) is not int) else (f(eo[0] if eo else frozenset(), e[0]), e[1])
        return State(regs, new.cur, ov, dict(new.der))

    # ---- the activation
    def run(self, regs_in, cur):
        ai = self.ai
        im = ai.im
        g, depth = self.g, self.depth
        regs = [TOPV] * 11
        for i in range(1, 6):
            regs[i] = regs_in[i]
        regs[10] = frozenset([0x200000000 + depth * ai.stride + FRAME])
        entry_state = State(regs, cur, {})
        D = DISJ
        if self.g in PRECISE:
            b_part, b_small, b_tag = PARTHI, PARTHI, max(8, PARTHI // 4)
        else:
            b_part, b_small, b_tag = PARTMAX, SMALLMAX, TAGMAX
        ins = {g: [entry_state]}
        nvis = {}
        collapsed = set()
        parted = {}             # block -> partition key (see partkey)
        partn = {}              # block -> number of partitions so far
        queue = collections.deque([(g, entry_state)])
        exits = []
        while queue:
            b, st0 = queue.popleft()
            if not any(x is st0 for x in ins[b]):
                continue          # replaced by a join
            succs = self.exec_block(b, st0.copy(), exits)
            for s, sst in succs:
                if s not in im.starts:
                    ai.faults[b] += 1
                    continue
                lst = ins.get(s)
                if lst is None:
                    ins[s] = [sst]
                    queue.append((s, sst))
                    continue
                if s in collapsed:
                    old = lst[0]
                    nst, changed = self.join_state(old, sst)
                    if changed:
                        key = (s, -1)
                        nvis[key] = nvis.get(key, 0) + 1
                        if nvis[key] > 8:
                            nst = self.widen_state(old, nst, nvis[key] > HARD)
                        ins[s] = [nst]
                        queue.append((s, nst))
                    continue
                if any(x.regs == sst.regs and x.cur == sst.cur and x.ov == sst.ov and x.der == sst.der for x in lst):
                    continue
                if len(lst) < (DX if ai.exit_block(s) else D):
                    lst.append(sst)
                    queue.append((s, sst))
                    continue
                if JOIN == 'part':
                    # partition instead of collapsing: first by the small integers in registers
                    # (loop indices, discriminants); past PARTMAX groups by the registers and
                    # frame cells with the fewest distinct discriminant-like values (chosen
                    # greedily so that the groups stay within PARTMAX); after three such
                    # re-partitions, collapse
                    pk = parted.get(s)
                    allst = None
                    if pk is None:
                        allst = lst + [sst]
                    else:
                        k_ = self.partkey(sst, pk)
                        for i, x in enumerate(lst):
                            if self.partkey(x, pk) == k_:
                                nst, changed = self.join_state(x, sst)
                                if changed:
                                    key = (s, i)
                                    nvis[key] = nvis.get(key, 0) + 1
                                    if nvis[key] > 8:
                                        nst = self.widen_state(x, nst, nvis[key] > HARD)
                                    lst[i] = nst
                                    queue.append((s, nst))
                                break
                        else:
                            if len(lst) < (b_small if pk == 1 else max(b_part, b_tag)):
                                lst.append(sst)
                                queue.append((s, sst))
                            else:
                                allst = lst + [sst]
                    if allst is None:
                        continue
                    nparts = partn.get(s, 0)
                    if nparts < 12:
                        partn[s] = nparts + 1
                        # first the registers' small integers, then chosen registers and cells,
                        # last (and when nothing else splits) tag-like cells alone, repeatedly
                        tries = [1, None, 'tags'] if nparts == 0 else [None, 'tags'] if nparts < 4 else ['tags']
                        done_ = False
                        for t_ in tries:
                            pk = t_ if t_ == 1 else self.choose_keys(allst, tags_only=(t_ == 'tags'), budgets=(b_part, b_tag))
                            if pk != 1 and not pk:
                                continue
                            groups_ = {}
                            for x in allst:
                                k_ = self.partkey(x, pk)
                                groups_[k_] = self.join_state(groups_[k_], x)[0] if k_ in groups_ else x
                            if 1 < len(groups_) <= (b_small if pk == 1 else max(b_part, b_tag)):
                                parted[s] = pk
                                for key in [kk for kk in nvis if kk[0] == s and kk[1] >= 0]:
                                    del nvis[key]
                                ins[s] = list(groups_.values())
                                for x in ins[s]:
                                    queue.append((s, x))
                                done_ = True
                                break
                        if done_:
                            continue
                    lst = allst
                if JOIN in ('all', 'part'):
                    j = sst
                    for x in lst:
                        j, _ = self.join_state(j, x)
                    if DCOL and self.g == DCOL:
                        print('COLLAPSE g', self.g, 'block', s, 'n', len(lst), flush=True)
                    collapsed.add(s)
                    ins[s] = [j]
                    queue.append((s, j))
                    continue
                if JOIN == 'tag':
                    # join into a disjunct with the same discriminant-like registers; collapse
                    # everything only when even those are too many
                    kk = self.tagkey(sst)
                    for i, x in enumerate(lst):
                        if self.tagkey(x) == kk:
                            nst, changed = self.join_state(x, sst)
                            if changed:
                                key = (s, i)
                                nvis[key] = nvis.get(key, 0) + 1
                                if nvis[key] > 8:
                                    nst = self.widen_state(x, nst, nvis[key] > HARD)
                                lst[i] = nst
                                queue.append((s, nst))
                            break
                    else:
                        if len(lst) < 2 * D:
                            lst.append(sst)
                            queue.append((s, sst))
                            continue
                        j = sst
                        for x in lst:
                            j, _ = self.join_state(j, x)
                        collapsed.add(s)
                        ins[s] = [j]
                        queue.append((s, j))
                    continue
                # join into the most similar disjunct
                best, bi = -1, 0
                for i, x in enumerate(lst):
                    sc = sum(1 for k in range(10) if x.regs[k] == sst.regs[k]) * 4
                    sc += sum(1 for k, e in sst.ov.items() if x.ov.get(k) == e)
                    if sc > best:
                        best, bi = sc, i
                old = lst[bi]
                nst, changed = self.join_state(old, sst)
                if changed:
                    key = (s, bi)
                    nvis[key] = nvis.get(key, 0) + 1
                    if nvis[key] > 8:
                        nst = self.widen_state(old, nst, nvis[key] > HARD)
                    lst[bi] = nst
                    queue.append((s, nst))
        if not exits:
            return None
        # exits grouped by the cursor state and the returned r0, joined within a group
        groups = {}
        for e in exits:
            tags = []
            for k2, (v, may) in e.ov.items():
                if type(k2) is int and (k2 - 0x200000000) // ai.stride < depth and len(v) == 1:
                    x = next(iter(v))
                    if type(x) is int and (x < 256 or x >= (1 << 63)):
                        tags.append((k2, x, may))     # small or niche-encoded discriminants
                    elif type(x) is not int and x[0] == 'b' and x[1] & 0xff == 0xff:
                        tags.append((k2, ('b', x[2] & 0xff), may))
            k = (e.cur, e.regs[0], frozenset(tags))
            if k in groups:
                groups[k], _ = self.join_state(groups[k], e)
            else:
                groups[k] = e
        sts = list(groups.values())
        if len(sts) > EXITS:
            # coarser: keep exits apart by the out-parameter cells whose discriminant-like
            # values split them into the fewest groups (narrowly stored tags first), chosen
            # greedily within EXITS2 groups; join everything only if even that leaves too many
            cands = set()
            for e in sts:
                for k2 in e.ov:
                    if type(k2) is int and (k2 - 0x200000000) // ai.stride < depth:
                        cands.add(k2)
            scored = []
            for c in cands:
                vals = {self.tagval(e, ('m', c)) for e in sts}
                if len(vals) > 1:
                    cls = 0 if any(type(v) is tuple or v == 'nz' for v in vals) else 1
                    scored.append((cls, len(vals), ('m', c)))
            # the returned r0 too: a discriminant or a pointer-or-zero result (an error repr)
            vals = {self.tagval(e, ('r', 0)) for e in sts}
            if len(vals) > 1:
                scored.append((0 if any(type(v) is tuple or v == 'nz' for v in vals) else 1, len(vals), ('r', 0)))
            scored.sort(key=lambda t: (t[0], t[1], str(t[2])))
            keys = []
            for _, _, c in scored:
                trial = keys + [c]
                if len({(e.cur,) + tuple(self.tagval(e, k) for k in trial) for e in sts}) <= EXITS2:
                    keys = trial
            g1 = {}
            for e in sts:
                k1 = (e.cur,) + tuple(self.tagval(e, k) for k in keys)
                g1[k1] = self.join_state(g1[k1], e)[0] if k1 in g1 else e
            sts = list(g1.values())
        if len(sts) > EXITS2:
            j = sts[0]
            for e in sts[1:]:
                j, _ = self.join_state(j, e)
            sts = [j]
        out = []
        for st in sts:
            effects = {}
            for k, e in st.ov.items():
                if type(k) is int:
                    if (k - 0x200000000) // ai.stride < depth:
                        effects[k] = e
                elif k[1] < depth:
                    effects[k] = e
            out.append((tuple(st.regs[:6]), st.cur, effects))
        return out

    def block_of(self, pc):
        return pc

    def tagkey(self, st):
        """discriminant-like contents: small or niche integers in registers and in cells of the
        callers' frames (out-parameters), and known low bytes of partially known cells"""
        k = [st.cur]
        for i in range(10):
            v = st.regs[i]
            if len(v) == 1:
                x = next(iter(v))
                if type(x) is int and (x < 4 or x >= (1 << 63)):
                    k.append((i, x))
        for key, (v, may) in st.ov.items():
            if type(key) is int and len(v) == 1 and (key - 0x200000000) // self.ai.stride < self.depth:
                x = next(iter(v))
                if type(x) is int and (x < 4 or x >= (1 << 63)):
                    k.append((key, x))
                elif type(x) is not int and x[0] == 'b' and x[1] & 0xff == 0xff and (x[2] & 0xff) < 4:
                    k.append((key, 'b', x[2] & 0xff))
        return tuple(k)

    def tagval(self, st, k):
        """the discriminant-like value of register ('r', i) or frame cell ('m', addr): an exact
        integer, a known low byte, or None"""
        if k[0] == 'r':
            v = st.regs[k[1]]
        else:
            e = st.ov.get(k[1])
            if e is None:
                return None
            v = e[0]
        if len(v) != 1:
            # only non-null pointers: the other value of a niche-encoded discriminant (a null
            # pointer cell, e.g. Result<Vec, E> with Err in the pointer's niche)
            if v and all(self.ai.nonnull_ptr(a) for a in v):
                return 'nz'
            # a narrow tag written over different old contents: the low byte agrees
            lows = set()
            for a in v:
                if type(a) is int:
                    lows.add(a & 0xff)
                elif a[0] == 'b' and a[1] & 0xff == 0xff:
                    lows.add(a[2] & 0xff)
                else:
                    return None
            return ('b', lows.pop()) if len(lows) == 1 else None
        x = next(iter(v))
        if type(x) is int:
            return x
        if x[0] == 'b' and x[1] & 0xff == 0xff:
            return ('b', x[2] & 0xff)
        if self.ai.nonnull_ptr(x):
            return 'nz'
        return None

    def choose_keys(self, sts, tags_only=False, budgets=(PARTMAX, TAGMAX)):
        """registers and frame cells splitting the states by few distinct values, added from the
        fewest values up while the groups stay within PARTMAX (tags_only: only cells holding
        narrowly stored tags or a pointer niche, within PARTMAX)"""
        cands = [('r', i) for i in range(10)]
        seen = set()
        for x in sts:
            for key in x.ov:
                if type(key) is int and key not in seen and (key - 0x200000000) // self.ai.stride <= self.depth:
                    seen.add(key)
                    cands.append(('m', key))
        scored = []
        for c in cands:
            vals = {self.tagval(x, c) for x in sts}
            if len(vals) > 1:
                # enum discriminants are usually stored narrower than their cell (a known low
                # byte) or in a pointer's niche: those first, then other frame cells, then registers
                cls = 2 if c[0] == 'r' else 0 if any(type(v) is tuple or v == 'nz' for v in vals) else 1
                if c[0] == 'm' and all(type(v) is int and v >> 32 == 2 for v in vals):
                    # v21: a frame cell holding different exact stack addresses (a pointer to one of
                    # several local arrays, e.g. the args of different format_args! sites) keeps
                    # apart the states whose pointed-to cells differ
                    cls = -1
                if tags_only and cls != 0:
                    continue
                scored.append((cls, len(vals), str(c), c))
        scored.sort()
        keys = []
        budget = budgets[1] if tags_only else budgets[0] // 2
        for _, _, _, c in scored:
            trial = keys + [c]
            n = len({(x.cur,) + tuple(self.tagval(x, k) for k in trial) for x in sts})
            if n <= budget:
                keys = trial          # leave room: later iterations bring new values
        return tuple(keys)

    def partkey(self, st, pk):
        """pk 1: the exact small integers in registers; otherwise a chosen tuple of registers
        and frame cells"""
        if pk == 1:
            return self.smallkey(st)
        return (st.cur,) + tuple(self.tagval(st, k) for k in pk)

    @staticmethod
    def smallkey(st):
        k = [st.cur]
        for i in range(10):
            v = st.regs[i]
            if len(v) == 1:
                x = next(iter(v))
                if type(x) is int and x < 65536:
                    k.append((i, x))
        return tuple(k)

    @staticmethod
    def kill(st, rg):
        der = st.der
        if der:
            der.pop(rg, None)
            for k in [k for k, v in der.items() if v[0] == rg]:
                del der[k]

    def apply_ops(self, ops, a):
        ai = self.ai
        v = frozenset((a,))
        for kind, c in ops:
            C = ai.kset(c)
            if kind == 'Add':
                v = ai.add(v, C)
            elif kind == 'Sub':
                v = ai.sub(v, C)
            elif kind == 'And':
                v = ai.and_(v, C)
            elif kind == 'Or':
                v = ai.bitop(v, C, lambda x, y: x | y)
            elif kind == 'Xor':
                v = ai.bitop(v, C, lambda x, y: x ^ y)
            elif kind == 'LSh':
                v = ai.lsh(v, C)
            elif kind == 'RSh':
                w = ai.ints_op(v, C, lambda x, y: x >> (y & 63))
                v = w if w is not None else TOPV
            else:
                return TOPV
        return v

    def refine_source(self, st, X, newX, depth=0):
        """after a branch narrows register X to newX, narrow the register X derives from (and
        transitively its own source)"""
        e = st.der.get(X)
        if e is None or depth > 4:
            return True
        src, ops = e
        keep = []
        for a in st.regs[src]:
            v = self.apply_ops(ops, a)
            if T in v or (v & newX) or any(type(x) is not int for x in v):
                keep.append(a)
        if not keep:
            if DBGREF:
                print('REFINE-FAIL X', X, 'newX', sorted(map(str, newX))[:6], 'src', src, 'ops', ops,
                      'srcvals', sorted(map(str, st.regs[src]))[:6], 'g', self.g, flush=True)
            return False
        if len(keep) != len(st.regs[src]):
            st.regs[src] = frozenset(keep)
            return self.refine_source(st, src, st.regs[src], depth + 1)
        return True

    def exec_block(self, b, st, exits):
        ai = self.ai
        im = ai.im
        pcs = ai.block_pcs.get(b)
        if pcs is None:
            # entry in the middle of a block (a code address taken by CALLX)
            pcs = []
            p = b
            while p in im.starts and (p == b or p not in ai.block_pcs):
                pcs.append(p)
                op = im.ins[p][0]
                kind = im.op[op][1]
                if kind in ('Exit', 'Jump', 'Call', 'CallX') or im.op[op][2] in ('BranchImm', 'BranchReg'):
                    break
                p += 2 if op == 0x18 else 1
            ai.block_pcs[b] = pcs
        r = st.regs
        ai.fsteps[self.g] += len(pcs)
        pv = ai.pcvals
        ai.cur_depth = self.depth
        ai.cur_ctx = self.ctx
        for pc in pcs:
            ai.cur_pc = pc
            ai.steps += 1
            if pv is not None:
                op_ = im.ins[pc]
                # values are recorded per (pc, call depth): a traced row's depth follows from r10
                pk = (pc << 7) | self.depth
                e = pv.get(pk)
                if e is None:
                    e = pv[pk] = {}
                for rg in (op_[1], op_[2]):
                    v = r[rg]
                    o = e.get(rg)
                    # (precise atoms, whether some context had an unknown value)
                    hadT = T in v
                    vv = v - TOPV if hadT else v
                    if o is None:
                        e[rg] = (vv, hadT)
                    else:
                        oa, ot = o
                        if oa is None:
                            na = None
                        else:
                            na = oa | vv
                            if len(na) > 96:
                                # too many to list: record their widening (a superset)
                                na = ai.widen(na)
                                if T in na:
                                    na = None
                        e[rg] = (na, ot or hadT)
            if ai.steps > ai.limit:
                raise RuntimeError('step limit')
            ai.reached.add(pc)
            if pc in DEBUG and DEBUG[pc] > 0 and (DONLYT < 0 or T in r[DONLYT]) and (DDEPTH < 0 or self.depth == DDEPTH):
                DEBUG[pc] -= 1
                print('DEBUG pc', pc, 'g', self.g, 'depth', self.depth, 'ctx', self.ctx)
                if DCHAIN:
                    a_ = self
                    while a_ is not None and a_.g is not None:
                        print('     chain g %s depth %s callpc %s gen %s' % (a_.g, a_.depth, a_.callpc, getattr(a_, 'gen', None)))
                        a_ = a_.parent
                for i in range(11):
                    print('   r%d' % i, sorted(map(str, r[i]))[:6])
                if st.der:
                    print('   der', {k: v for k, v in st.der.items()})
                for spec_ in DPTR:
                    rg_, offs_ = spec_
                    for a_ in r[rg_]:
                        if type(a_) is int and ai.region(a_) == 'k':
                            print('   [r%d=%#x%+d]' % (rg_, a_, 0), [(o_, sorted(map(str, self.read8(st.ov, (a_ + o_) & ~7)))[:4]) for o_ in offs_])
                fp = 0x200000000 + self.depth * ai.stride + FRAME
                for o in DMEM:
                    print('   [fp%+d]' % o, sorted(map(str, self.read8(st.ov, fp + o)))[:6])
            op, d, s, off, imm = im.ins[pc]
            mn, kind, form, w, eff = im.op[op]
            if form == 'LDDW':
                if st.der:
                    self.kill(st, d)
                r[d] = frozenset([((im.ins[pc + 1][4] & 0xffffffff) << 32) | (imm & 0xffffffff)])
                continue
            if kind == 'Load':
                addr = ai.add(r[s], ai.kset(off & MASK))
                v = self.load(st, pc, addr, w)
                if v is None:
                    ai.dead[pc] = 'load faults %s' % (sorted(map(str, addr))[:4],)
                    return []          # every address faults
                if w < 64 and v is TOPV:
                    v = frozenset([sb(1, 0, 0, (1 << w) - 1)])   # a narrow load zero-extends
                if st.der:
                    self.kill(st, d)
                r[d] = v
                continue
            if kind == 'Store':
                addr = ai.add(r[d], ai.kset(off & MASK))
                if T in addr and pc not in ai.w_samples:
                    ai.w_samples[pc] = (sorted(map(str, r[d]))[:5], self.g, self.ctx)
                val = r[s] if form == 'StoreReg' else ai.kset(imm & MASK)
                self.store(st, pc, addr, w, val)
                continue
            if form in ('BranchImm', 'BranchReg'):
                if DBGREF and st.der:
                    for xr, (src, ops) in st.der.items():
                        img = set()
                        okc = True
                        for a in st.regs[src]:
                            v = self.apply_ops(ops, a)
                            if any(type(z) is not int for z in v):
                                okc = False
                                break
                            img |= v
                        if okc and not all((type(z) is not int) or z in img for z in st.regs[xr]):
                            print('DER-STALE at', pc, 'g', self.g, 'r%d' % xr, sorted(map(str, st.regs[xr]))[:5],
                                  'from r%d' % src, ops, sorted(map(str, st.regs[src]))[:5], flush=True)
                X = r[d]
                Y = r[s] if form == 'BranchReg' else ai.kset(imm & MASK)
                taken, fall = ai.branch(kind, X, Y, w)
                if not taken[0] and not fall[0]:
                    ai.dead[pc] = 'no feasible edge %s %s' % (sorted(map(str, X))[:4], sorted(map(str, Y))[:4])
                out = []
                tgt = pc + 1 + off
                if taken[0]:
                    s1 = st.copy()
                    s1.regs[d] = taken[1]
                    ok = True
                    if form == 'BranchReg' and s != d:
                        s1.regs[s] = taken[2]
                    if w == 64:
                        ok = self.refine_source(s1, d, taken[1])
                        if ok and form == 'BranchReg' and s != d:
                            ok = self.refine_source(s1, s, taken[2])
                    if ok:
                        out.append((tgt, s1))
                if fall[0]:
                    s2 = st.copy() if taken[0] else st
                    s2.regs[d] = fall[1]
                    ok = True
                    if form == 'BranchReg' and s != d:
                        s2.regs[s] = fall[2]
                    if w == 64:
                        ok = self.refine_source(s2, d, fall[1])
                        if ok and form == 'BranchReg' and s != d:
                            ok = self.refine_source(s2, s, fall[2])
                    if ok:
                        out.append((pc + 1, s2))
                if not out:
                    ai.dead[pc] = 'no feasible edge after refinement'
                return out
            if kind == 'Jump':
                return [(pc + 1 + off, st)]
            if kind == 'Exit':
                exits.append(st)
                return []
            if kind == 'Call':
                g = im.calls.get(pc)
                if g is None:
                    name = hosts.get(imm & 0xffffffff)
                    if name is None:
                        ai.faults[pc] += 1
                        return []
                    if not ai.syscall(self, st, pc, name):
                        return []
                    if st.der:
                        for k in range(6):
                            self.kill(st, k)
                    continue
                res = self.call(st, pc, g)
                if not res:
                    ai.dead[pc] = 'call %d does not return' % g
                    return []
                nxt = pc + 1
                return [(nxt, x) for x in res]
            if kind == 'CallX':
                treg = d if ai.v == 3 else (imm & 0xf)
                tv = r[treg]
                targets = set()
                unresolved = False
                for a in tv:
                    if type(a) is int:
                        sl = im.slot(a)
                        if sl is not None:
                            targets.add(sl)
                        ai.callx_vals[pc].add(a)
                    else:
                        ai.callx_vals[pc].add(a)
                        if ai.never_code(a):
                            # v17: a heap, input or stack pointer, or an integer whose range or
                            # known bits exclude the text segment: the VM faults on such a call
                            ai.callx_faults[pc] += 1
                            continue
                        unresolved = True
                if unresolved and pc in ai.typed:
                    ai.typed_hits[pc] += 1
                    targets |= ai.typed[pc]
                    unresolved = False
                if unresolved:
                    ai.unresolved[pc] += 1
                    if DCHAIN and ai.unresolved[pc] <= 2:
                        a_, lines_ = self, []
                        while a_ is not None and a_.g is not None:
                            lines_.append('  g %s depth %s callpc %s' % (a_.g, a_.depth, a_.callpc))
                            a_ = a_.parent
                        print('CHAIN at', pc, 'regs', [sorted(map(str, r[i]))[:3] for i in range(1, 6)], flush=True)
                        print('\n'.join(lines_[:int(os.environ.get('DCHAINN', '14'))]), flush=True)
                    if FALLBACK:
                        targets |= ai.callx_bound(pc)
                if not targets:
                    ai.dead[pc] = 'callx without code targets'
                    return []
                ai.callx[pc] |= targets
                results = []
                for g in sorted(targets):
                    s1 = st.copy() if len(targets) > 1 else st
                    results.extend(self.call(s1, pc, g))
                if not results:
                    return []
                return [(pc + 1, x) for x in results]
            # ALU
            if kind == 'EndianBE' or kind == 'EndianLE':
                bits = imm
                out = set()
                for x in r[d]:
                    if type(x) is int:
                        nb = bits // 8
                        v = x & ((1 << bits) - 1)
                        out.add(int.from_bytes(v.to_bytes(nb, 'little'), 'big') if kind == 'EndianBE' else v)
                    else:
                        out = None
                        break
                r[d] = ai.norm(out) if out else TOPV
                continue
            Y = r[s] if form == 'DstSrc' else ai.kset(imm & MASK)
            X = r[d]
            der = st.der
            if w == 64 and kind == 'Mov' and form == 'DstSrc':
                if s != d:
                    self.kill(st, d)
                    der[d] = (s, ())      # the immediate source; refinement follows chains
            elif w == 64 and form == 'DstImm' and kind in ('Add', 'Sub', 'And', 'Or', 'Xor', 'LSh', 'RSh'):
                e = der.get(d)
                if der:
                    self.kill(st, d)
                if e is not None and e[0] != d and len(e[1]) < 6:
                    der[d] = (e[0], e[1] + ((kind, imm & MASK),))
            elif der:
                self.kill(st, d)
            if w == 32:
                r[d] = self.alu32(kind, X, Y, form, imm)
                continue
            if kind == 'Mov':
                r[d] = Y
            elif kind == 'Add':
                r[d] = ai.add(X, Y)
            elif kind == 'Sub':
                r[d] = ai.sub(X, Y)
            elif kind == 'Mul':
                r[d] = ai.mul(X, Y)
            elif kind == 'And':
                r[d] = ai.and_(X, Y)
            elif kind == 'LSh':
                r[d] = ai.lsh(X, Y)
            elif kind == 'Neg':
                out = set(ai.neg_a(x) for x in X)
                r[d] = ai.norm(out)
            elif kind == 'Or':
                if Y == ZERO:
                    pass
                else:
                    r[d] = ai.bitop(X, Y, lambda x, y: x | y)
            elif kind == 'Xor':
                r[d] = ai.bitop(X, Y, lambda x, y: x ^ y)
            elif kind == 'RSh':
                r[d] = ai.urange_op(X, Y, 'RSh')
            elif kind == 'ARSh':
                v = ai.ints_op(X, Y, lambda x, y: (sgn(x) >> (y & 63)))
                r[d] = v if v is not None else TOPV
            elif kind in ('UDiv', 'URem'):
                if all(type(y) is int and y == 0 for y in Y):
                    return []          # division by zero faults
                r[d] = ai.urange_op(X, Y, kind)
            else:
                raise NotImplementedError('%s at %d' % (mn, pc))
        # fall through to the next block
        last = pcs[-1]
        nxt = last + (2 if im.ins[last][0] == 0x18 else 1)
        return [(nxt, st)]

    def alu32(self, kind, X, Y, form, imm):
        ai = self.ai
        sign = kind in ('Add', 'Sub', 'Mul')
        out = set()
        # mov32 ignores the old destination, neg32 has no source
        pairs = [(0, y) for y in Y] if kind == 'Mov' else [(x, 0) for x in X] if kind == 'Neg' \
            else [(x, y) for x in X for y in Y]
        for x, y in pairs:
            if True:
                if type(x) is not int or type(y) is not int:
                    if sign:
                        out.add(('z', 1, 0))      # sign-extended 32-bit result: |v| < 2^31
                        continue
                    hi = 0xffffffff               # zero-extended 32-bit result
                    if kind == 'Mov' and y[0] == 's' and s_bounds(y)[1] <= 0xffffffff:
                        out.add(y)
                        continue
                    if kind == 'And':
                        c = y if type(y) is int else x if type(x) is int else None
                        if c is not None:
                            hi = c & 0xffffffff
                    elif kind == 'RSh' and type(y) is int:
                        hi = 0xffffffff >> (y & 31)
                    elif kind == 'URem' and type(y) is int and y & 0xffffffff:
                        hi = (y & 0xffffffff) - 1
                    elif kind == 'UDiv' and type(y) is int and y & 0xffffffff:
                        hi = 0xffffffff // (y & 0xffffffff)
                    out.add(sb(1, 0, 0, hi))
                    continue
                a, b = x & 0xffffffff, y & 0xffffffff
                if kind == 'Mov': v = b
                elif kind == 'Add': v = a + b
                elif kind == 'Sub': v = a - b
                elif kind == 'Mul': v = a * b
                elif kind == 'And': v = a & b
                elif kind == 'Or': v = a | b
                elif kind == 'Xor': v = a ^ b
                elif kind == 'LSh': v = a << (b & 31)
                elif kind == 'RSh': v = a >> (b & 31)
                elif kind == 'ARSh': v = (a - (1 << 32) if a >> 31 else a) >> (b & 31)
                elif kind == 'Neg': v = -a
                elif kind == 'UDiv':
                    if b == 0: continue
                    v = a // b
                elif kind == 'URem':
                    if b == 0: continue
                    v = a % b
                else:
                    return TOPV
                v &= 0xffffffff
                if sign and v >> 31:
                    v = (v - (1 << 32)) & MASK
                out.add(v)
        return ai.norm(out) if out else TOPV

    def call(self, st, pc, g):
        """states after a call of g at pc from st (st itself may be reused); [] if the path ends"""
        ai = self.ai
        if self.depth + 1 >= MAXDEPTH:
            ai.depth_cut += 1
            return []
        if g in ai.helpers:
            name = ai.helpers[g]
            dst = st.regs[1]
            if name == 'sol_memcmp_':
                for i in range(6):
                    st.regs[i] = TOPV
                if st.der:
                    for k in range(6):
                        self.kill(st, k)
                return [st]
            if not ai.syscall(self, st, pc, name):
                return []
            st.regs[0] = dst
            if st.der:
                for k in range(6):
                    self.kill(st, k)
            return [st]
        n, a, site = 0, self, pc
        while a is not None and a.g is not None:
            # count earlier activations of g entered from this same call site: nested formatting
            # (write -> Display impl -> write) enters g from different sites, a recursive walk
            # from the same one
            if a.g == g and a.callpc == pc if RECSITE else a.g == g:
                n += 1
            a = a.parent
        if REC <= n < REC2:
            # deeper nesting (formatting inside formatting): keep the pointer arguments, make
            # the integers unknown, and analyse normally
            res = ai.analyze(g, self.depth + 1, st.regs, st.cur, self, st.ov, pc, force_gen=True)
        elif n >= REC2:
            res = ai.analyze_rec(g, self.depth + 1, st.cur, self, st.ov, pc)
            if res:
                # the recursive call may write anything its pointer arguments reach
                for i in range(1, 6):
                    for a in st.regs[i]:
                        if type(a) is int and ai.region(a) == 'k':
                            fi = (a - 0x200000000) // ai.stride
                            if fi <= self.depth:
                                self.smash(st.ov, fi)
                        elif type(a) is int and ai.region(a) == 'h':
                            ai.heap_write('H0', ('s', 1, 0), 8, TOPV)
                        elif type(a) is not int and a[0] == 'k' and a[1] <= self.depth:
                            self.smash(st.ov, a[1])
                        elif type(a) is not int and a[0] == 'h':
                            ai.heap_write(a[1], ('s', 1, 0), 8, TOPV)
                        elif type(a) is not int and a[0] == 's':
                            ai.rec_unbounded += 1
        else:
            res = ai.analyze(g, self.depth + 1, st.regs, st.cur, self, st.ov, pc)
        if not res:
            return []
        outs = []
        for i, (regs, cur, effects) in enumerate(res):
            s1 = st.copy() if i < len(res) - 1 else st
            for k in range(6):
                s1.regs[k] = regs[k]
            if s1.der:
                for k in range(6):
                    self.kill(s1, k)
            s1.cur = cur
            for k, (v, may) in effects.items():
                if type(k) is not int and k[0] == 'smash':
                    he = effects.get(('smashhi', k[1]))
                    self.smash(s1.ov, k[1], v, he[0] if he is not None else None)
            for k, (v, may) in effects.items():
                if type(k) is int:
                    self.write8(s1.ov, k, v, not may)
            outs.append(s1)
        return outs


if __name__ == '__main__':
    import threading
    names = sys.argv[1:]
    out_dir = Path(os.environ.get('AIOUT', '/tmp/fr/ai'))
    out_dir.mkdir(parents=True, exist_ok=True)

    def main():
        for n in names:
            ai = AI(n, log=lambda *a: print(*a, flush=True))
            t0 = time.time()
            try:
                hist = ai.run()
                status = 'ok'
            except Exception as e:
                import traceback
                traceback.print_exc()
                hist, status = [], 'error: %r' % (e,)
            import hashlib
            settings = {k: v for k, v in os.environ.items() if k.startswith('AI') and k != 'AI_AGENT'}
            res = dict(name=n, status=status, hist=hist, secs=round(time.time() - t0, 1),
                       code_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(), settings=settings,
                       reached=sorted(ai.reached),
                       callx={str(k): sorted(v) for k, v in ai.callx.items()},
                       unresolved={str(k): v for k, v in ai.unresolved.items()},
                       typed={str(k): v for k, v in ai.typed_hits.items()}, typed_source=ai.typed_doc,
                       callx_faults={str(k): v for k, v in ai.callx_faults.items()},
                       callx_vals={str(k): sorted(map(str, v))[:20] for k, v in ai.callx_vals.items()},
                       w_events=sorted(ai.w_events), faults={str(k): v for k, v in ai.faults.items()}, depth_cut=ai.depth_cut,
                       dead={str(k): v for k, v in ai.dead.items()},
                       w_events_depth=sorted('%d/%d' % x for x in ai.w_events_depth),
                       pcvals_depth=None if ai.pcvals is None else
                       {'%d/%d' % (pk >> 7, pk & 127): {str(rg): [None if a is None else sorted(map(str, a)), t] for rg, (a, t) in e.items()}
                        for pk, e in ai.pcvals.items()},
                       helpers={str(k): v for k, v in ai.helpers.items()})
            (out_dir / (n + '.json')).write_text(json.dumps(res))
            print(n, status, 'reached', len(ai.reached), 'callx', len(ai.callx), 'unresolved', len(ai.unresolved), 'typed', len(ai.typed_hits),
                  'w', len(ai.w_events), 'secs', res['secs'], flush=True)

    sys.setrecursionlimit(1000000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
