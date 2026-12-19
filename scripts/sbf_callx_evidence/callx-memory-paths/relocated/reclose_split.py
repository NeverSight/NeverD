"""Recompute the relocated code-address closure with some edges removed, splitting vtables.

As reclose.py, except that a vtable shape is cut where another referenced shape begins inside it
(premise V: a method load through a referenced vtable base reads before the next referenced base).


Same rules as certify.py (which checks the native certificate): code words and
vtables found in the captured image, unconditional releases, never-returning
callees, sinks and panic-only materializations. Reachability starts at the
loader entry and follows control flow, direct calls (returning unless the
callee never returns), and from every reached CALLX every released code
address; a reached LDDW or mov immediate releases its code addresses unless it
is panic-only. Edges in `dead` (pairs of slots) are not followed.
Returns the set of reached slots."""
import collections, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M))
_cwd = os.getcwd()
os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)

hosts = entry.image.hosts
NEVER = {b'abort', b'sol_panic_'}
CPI = {b'sol_invoke_signed_c', b'sol_invoke_signed_rust'}
MAX_ALIGN, MAX_SIZE = 4096, 1 << 32


def closure(name, dead=frozenset()):
    im = entry.Image(name)
    N, base, starts, ins = len(im.ins), im.base, im.starts, im.ins
    kind = lambda pc: im.op[ins[pc][0]][1]
    nxt = lambda pc: pc + (2 if ins[pc][0] == 0x18 else 1)
    host = lambda pc: hosts.get(ins[pc][4] & 0xffffffff) if ins[pc][0] == 0x85 and pc not in im.calls else None
    code = im.slot  # floors like CALLX and requires an instruction start
    errors = []

    # Data words outside the text, at absolute eight-byte alignment; vtables
    # are aligned, but a code address may sit at any offset.
    words = []
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
            a = lo + o
            if not (base <= a < base + 8 * N):
                words.append((a, struct.unpack_from('<Q', data, o)[0]))
    words.sort()
    shapes = []
    for i in range(len(words) - 3):
        b = words[i][0]
        if words[i + 3][0] != b + 24:
            continue
        drop, size, align = words[i][1], words[i + 1][1], words[i + 2][1]
        dslot = code(drop)
        if (drop and dslot is None) or not align or align & (align - 1) or align > MAX_ALIGN \
                or size > MAX_SIZE or size % align or code(words[i + 3][1]) is None:
            continue
        j = i + 3
        while j < len(words) and words[j][0] == b + 8 * (j - i) and code(words[j][1]) is not None:
            j += 1
        shapes.append((i, j, dslot))
    every = []   # every eight bytes outside the text, at any offset
    for lo, hi, immutable, data in im.regions:
        for o in range(0, len(data) - 7):
            a = lo + o
            if not (base <= a < base + 8 * N):
                every.append((a, struct.unpack_from('<Q', data, o)[0]))
    # A vtable is referenced by its first word from an LDDW or a data word.
    refs = {w for a, w in every}
    refs |= {((ins[pc + 1][4] & 0xffffffff) << 32) | (ins[pc][4] & 0xffffffff)
             for pc in starts if ins[pc][0] == 0x18}
    # split a shape where another referenced shape begins inside it
    bases = {words[i][0] for i, j, dslot in shapes if words[i][0] in refs}
    split = []
    for i, j, dslot in shapes:
        cut = j
        for k in range(i + 1, j):
            if words[k][0] in bases:
                cut = k
                break
        split.append((i, cut, dslot))
    shapes = split
    closure.split_tables = [(words[i][0], words[cut - 1][0] + 8 if cut > i else words[i][0]) for i, cut, dslot in split]
    tables, at, members, unreferenced = [], collections.defaultdict(list), set(), 0
    for i, j, dslot in shapes:
        b = words[i][0]
        if b not in refs:
            unreferenced += 1
            continue
        idx, methods = len(tables), []
        if dslot is not None:
            methods.append(dslot)
            members.add(b)
        for k in range(i, j):
            at[words[k][0]].append(idx)
            if k >= i + 3:
                methods.append(code(words[k][1]))
                members.add(words[k][0])
        tables.append(methods)
    always, loose = set(), 0
    for a, w in every:
        s = code(w)
        if s is not None and a not in members:
            loose += 1
            always.add(s)
        for idx in at.get(w & ~7, ()):
            always.update(tables[idx])

    def value(pc):
        op = ins[pc][0]
        if op == 0x18:
            return ((ins[pc + 1][4] & 0xffffffff) << 32) | (ins[pc][4] & 0xffffffff)
        if op == 0xb7:   # mov64 imm, sign-extended
            return ins[pc][4] % (1 << 64)
        if op == 0xb4:   # mov32 imm, zero-extended
            return ins[pc][4] & 0xffffffff
        return None

    def releases(pc):
        imm = value(pc)
        t = set()
        if code(imm) is not None:
            t.add(code(imm))
        for idx in at.get(imm & ~7, ()):
            t.update(tables[idx])
        return t

    # Never-returning internal callees: least fixpoint.
    entries = set(im.calls.values())
    noret = set()

    def returns(pc):
        h = host(pc)
        return not (h in NEVER or im.calls.get(pc) in noret)

    def may_return(f):
        seen, todo = set(), [f]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in starts:
                continue
            seen.add(pc)
            k = kind(pc)
            if k == 'Exit':
                return True
            if ins[pc][0] == 0x85:
                if returns(pc):
                    todo.append(pc + 1)
            elif ins[pc][0] == 0x8d:
                todo.append(pc + 1)
            else:
                todo.extend(im.after[pc])
        return False

    changed = True
    while changed:
        changed = False
        for f in sorted(entries - noret):
            if not may_return(f):
                noret.add(f)
                changed = True

    # Sinks: never return and reach no CALLX, CPI or unknown call.
    callers, opaque = collections.defaultdict(set), set()
    for f in entries:
        seen, todo = set(), [f]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in starts:
                continue
            seen.add(pc)
            op = ins[pc][0]
            if op == 0x8d:
                opaque.add(f)
                todo.append(pc + 1)
            elif op == 0x85:
                if pc in im.calls:
                    callers[im.calls[pc]].add(f)
                elif host(pc) is None or host(pc) in CPI:
                    opaque.add(f)
                if returns(pc):
                    todo.append(pc + 1)
            else:
                todo.extend(im.after[pc])
    work = list(opaque)
    while work:
        g = work.pop()
        for f in callers[g]:
            if f not in opaque:
                opaque.add(f)
                work.append(f)
    sinks = noret - opaque

    def panic_only(lddw):
        seen, todo = set(), [nxt(lddw)]
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc not in starts or kind(pc) == 'Exit' or ins[pc][0] == 0x8d:
                return False
            if ins[pc][0] == 0x85:
                h = host(pc)
                if h in NEVER or im.calls.get(pc) in sinks:
                    continue
                if pc in im.calls or h is None or h in CPI:
                    return False
                todo.append(pc + 1)
            else:
                todo.extend(im.after[pc])
        return True


    dead = set(dead)
    R, work = {im.entry}, [im.entry]
    released = set(always)
    callx_seen = set()
    changed_released = True
    while work or changed_released:
        changed_released = False
        while work:
            pc = work.pop()
            if pc not in starts:
                continue
            op = ins[pc][0]
            succ = []
            if value(pc) is not None:
                t = releases(pc)
                if t and not panic_only(pc) and not t <= released:
                    released |= t
                    changed_released = True
                succ = [nxt(pc)]
            elif kind(pc) == 'Exit':
                succ = []
            elif op == 0x85:
                if pc in im.calls:
                    succ.append(im.calls[pc])
                succ += [pc + 1] if returns(pc) else []
            elif op == 0x8d:
                callx_seen.add(pc)
                succ = [pc + 1] + sorted(released)
            else:
                succ = list(im.after[pc])
            for s in succ:
                if (pc, s) in dead:
                    continue
                if s in starts and s not in R:
                    R.add(s)
                    work.append(s)
        if changed_released:
            for pc in callx_seen:
                for s in released:
                    if (pc, s) not in dead and s in starts and s not in R:
                        R.add(s)
                        work.append(s)
            changed_released = False
    return R
