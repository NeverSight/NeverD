"""Triage: open CALLX sites in functions reachable only through panic payloads.

Premise (stated, not proven here): CALLX targets originate only from the
binary's code-address relocations (LDDW immediates and data words). Under it,
a function whose every address materialization flows only into a call that
never returns and whose transitive callees contain no CALLX can never be
called through a pointer. This script only estimates; it certifies nothing.
"""
import bisect, collections, csv, json, os, struct, sys

E = sys.argv[1]
os.chdir(E)
sys.path.insert(0, E)
import entry

NORETURN_SYSCALLS = {b'abort', b'sol_panic_'}
VTABLE_WINDOW = 64 * 8

def analyze(n, open_slots):
    im = entry.Image(n)
    N = len(im.ins)
    base = im.base
    hosts = entry.image.hosts if hasattr(entry, 'image') else {}

    def as_pc(v):
        off = v - base
        return off // 8 if 0 <= off < 8 * N and off % 8 == 0 else None

    lddw = {}
    for pc, (op, d, s, off, i) in enumerate(im.ins):
        if op == 0x18 and pc + 1 < N:
            lddw[pc] = ((im.ins[pc + 1][4] & 0xffffffff) << 32) | (i & 0xffffffff)
    taken_direct = collections.defaultdict(list)    # fn -> lddw sites
    for pc, v in lddw.items():
        p = as_pc(v)
        if p is not None:
            taken_direct[p].append(pc)
    data_words = {}                                  # address -> function pc
    for (lo, hi, imm, data) in im.regions:
        start = 8 * N if lo == base else 0
        for o in range(start, len(data) - 7, 8):
            p = as_pc(struct.unpack_from('<Q', data, o)[0])
            if p is not None:
                data_words[lo + o] = p
    taken = set(taken_direct) | set(data_words.values())
    starts = sorted(set(im.functions.values()) | set(im.calls.values()) | {im.entry} | taken)
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    end_of = {f: (starts[i + 1] if i + 1 < len(starts) else N) for i, f in enumerate(starts)}

    def host(pc):
        op, d, s, off, i = im.ins[pc]
        if op == 0x85 and pc not in im.calls:
            return hosts.get(i & 0xffffffff)
        return None

    # Functions that never return and whose transitive callees have no CALLX.
    callees = collections.defaultdict(set)
    has_callx = set()
    unresolved = set()
    for pc, (op, *_rest) in enumerate(im.ins):
        f = owner(pc)
        if op == 0x8d:
            has_callx.add(f)
        elif op == 0x85:
            if pc in im.calls:
                callees[f].add(im.calls[pc])
            elif host(pc) is None:
                unresolved.add(f)
    closed = set()
    changed = True
    noret = set()
    while changed:
        changed = False
        for f in starts:
            if f in noret:
                continue
            # BFS within f: does an exit stay reachable when calls into
            # never-returning callees/syscalls end the path?
            seen, todo, exits = set(), [f], False
            while todo:
                pc = todo.pop()
                if pc in seen:
                    continue
                if not (f <= pc < end_of[f]):
                    exits = True   # a shared tail outside the function may return
                    break
                seen.add(pc)
                op = im.ins[pc][0]
                if op == 0x95:
                    exits = True
                    break
                h = host(pc)
                if h in NORETURN_SYSCALLS or (pc in im.calls and im.calls[pc] in noret):
                    continue
                todo.extend(im.after.get(pc, [pc + 1]))
            if not exits:
                noret.add(f)
                changed = True
    memo = {}
    def callx_free(f):
        if f in memo:
            return memo[f]
        memo[f] = True
        stack, seen = [f], set()
        ok = True
        while stack:
            g = stack.pop()
            if g in seen:
                continue
            seen.add(g)
            if g in has_callx or g in unresolved:
                ok = False
                break
            stack.extend(callees[g])
        memo[f] = ok
        return ok
    sink = {f for f in noret if callx_free(f)}

    def panic_only(site):
        """Every path from the materialization reaches a call into `sink`
        before any exit, CALLX or other call."""
        f = owner(site)
        seen, todo = set(), [site + 2]
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            if not (f <= pc < end_of[f]):
                return False
            seen.add(pc)
            op = im.ins[pc][0]
            if op in (0x95, 0x8d):
                return False
            if op == 0x85:
                h = host(pc)
                if pc in im.calls and im.calls[pc] in sink:
                    continue
                if h in NORETURN_SYSCALLS:
                    continue
                if h is not None:
                    pass  # a returning syscall does not consume code pointers
                else:
                    return False
            todo.extend(im.after.get(pc, [pc + 1]))
        return True

    # Rust vtables: [drop fn, size, align, method...]. Size and align are plain
    # integers; walk back from a method slot to the align word to find the base.
    words = {}
    for (lo, hi, imm, data) in im.regions:
        start = 8 * N if lo == base else 0
        for o in range(start, len(data) - 7, 8):
            words[lo + o] = struct.unpack_from('<Q', data, o)[0]
    def vtable_base(a):
        p = a - 8
        while p in data_words:
            p -= 8
        align, size = words.get(p), words.get(p - 8)
        if align is None or size is None or not (0 < align <= 4096 and align & (align - 1) == 0) or size > (1 << 32):
            return None
        return p - 16
    lddw_by_value = collections.defaultdict(list)
    for pc, v in lddw.items():
        lddw_by_value[v].append(pc)
    data_refs = set()
    for a, w in words.items():
        data_refs.add(w)
    vt_sites = collections.defaultdict(list)
    always = set()
    for a, fpc in data_words.items():
        b = vtable_base(a)
        if b is None or b in data_refs or not lddw_by_value.get(b):
            always.add(fpc)   # not a recognizable vtable, or referenced from data
            continue
        vt_sites[fpc].extend(lddw_by_value[b])
    escapes = collections.defaultdict(set)   # materializing function -> functions it releases
    for fpc in taken:
        for s in taken_direct.get(fpc, []) + vt_sites.get(fpc, []):
            if not panic_only(s):
                escapes[owner(s)].add(fpc)
    if os.environ.get('UNGATED'):
        for f in list(escapes):
            for g in escapes[f]:
                always.add(g)
    R = {owner(im.entry)} | {owner(f) for f in always}
    work = list(R)
    while work:
        f = work.pop()
        for g in list(callees[f]) + list(escapes[f]):
            g = owner(g)
            if g not in R:
                R.add(g)
                work.append(g)
    excluded_sites = sorted(s for s in open_slots if owner(s) not in R)
    return dict(program=n, open=len(open_slots), excluded=len(excluded_sites), sink=len(sink),
                taken=len(taken), always=len(always), reachable_functions=len(R),
                functions=len(starts), sites=excluded_sites)

rem = collections.defaultdict(set)
for r in csv.DictReader(open('final/remaining.csv')):
    rem[r['sample']].add(int(r['slot']))
names = sys.argv[2:] or sorted(rem)
out = []
for n in names:
    r = analyze(n, rem[n])
    out.append(r)
    print(n, r['open'], r['excluded'], 'sink', r['sink'], 'taken', r['taken'], 'always', r['always'],
          'reach', r['reachable_functions'], '/', r['functions'], flush=True)
json.dump(out, open('panic-triage%s.json' % ('-ungated' if os.environ.get('UNGATED') else ''), 'w'), indent=1)
print('total open', sum(r['open'] for r in out), 'outside reach', sum(r['excluded'] for r in out))
