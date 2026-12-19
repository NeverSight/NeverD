"""Prototype: withhold an LDDW when no CALLX, CPI or unresolved call can run
after it in the same invocation (estimate only; certifies nothing).

"After" follows branches, enters direct callees, returns from a function's
EXIT to every direct caller's next slot, ends at never-returning syscalls and
at the loader entry's EXIT, and treats the EXIT of a released function (a
possible CALLX target) as dangerous. The release set and the danger set are
iterated to a joint fixpoint.
"""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]).resolve()
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
hosts = entry.image.hosts
NEVER = {b'abort', b'sol_panic_'}
CPI = {b'sol_invoke_signed_c', b'sol_invoke_signed_rust'}
MAX_ALIGN, MAX_SIZE = 4096, 1 << 32
rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
status = {(r['sample'], r['slot']): r['disposition'] for r in rows}
names = sys.argv[2:] or sorted({r['sample'] for r in rows})


def analyze(name):
    im = entry.Image(name)
    N, base, starts, ins = len(im.ins), im.base, im.starts, im.ins
    kind = lambda pc: im.op[ins[pc][0]][1]
    host = lambda pc: hosts.get(ins[pc][4] & 0xffffffff) if ins[pc][0] == 0x85 and pc not in im.calls else None
    code = im.slot
    words = []
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
            a = lo + o
            if not (base <= a < base + 8 * N):
                words.append((a, struct.unpack_from('<Q', data, o)[0]))
    words.sort()
    tables, at, members = [], collections.defaultdict(list), set()
    bases = []
    wordmap = dict(words)
    for i in range(len(words) - 3):
        b = words[i][0]
        if words[i + 3][0] != b + 24:
            continue
        drop, size, align = words[i][1], words[i + 1][1], words[i + 2][1]
        dslot = code(drop)
        if (drop and dslot is None) or not align or align & (align - 1) or align > MAX_ALIGN \
                or size > MAX_SIZE or size % align or code(words[i + 3][1]) is None:
            continue
        idx, methods = len(tables), []
        if dslot is not None:
            methods.append(dslot); members.add(b)
        for j in range(i, i + 3):
            at[words[j][0]].append(idx)
        j = i + 3
        while j < len(words) and words[j][0] == b + 8 * (j - i) and code(words[j][1]) is not None:
            methods.append(code(words[j][1])); members.add(words[j][0]); at[words[j][0]].append(idx); j += 1
        tables.append(methods)
        bases.append(b)
    # Referenced first words.
    refs = set()
    for pc in starts:
        op = ins[pc][0]
        if op == 0x18:
            refs.add(((ins[pc + 1][4] & 0xffffffff) << 32) | (ins[pc][4] & 0xffffffff))
        elif op in (0xb7, 0xb4):
            refs.add(ins[pc][4] & 0xffffffff); refs.add(ins[pc][4] % (1 << 64))
    for lo, hi, immutable, data in im.regions:
        for o in range(0, len(data) - 7):
            if not (base <= lo + o < base + 8 * N):
                refs.add(struct.unpack_from('<Q', data, o)[0])
    keep = [k for k, b in enumerate(bases) if b in refs]
    kept = set(keep)
    newtables, newat, newmembers = [], collections.defaultdict(list), set()
    remap = {}
    for k in keep:
        remap[k] = len(newtables); newtables.append(tables[k])
    for a, lst in at.items():
        for k in lst:
            if k in kept:
                newat[a].append(remap[k])
    for k in keep:
        b = bases[k]
        # members: drop word if code, and the method run
        if code(dict(words).get(b, 0)) is not None:
            newmembers.add(b)
        j = 3
        while (b + 8 * j) in wordmap and code(wordmap[b + 8 * j]) is not None:
            newmembers.add(b + 8 * j); j += 1
    dropped_groups = len(tables) - len(keep)
    tables, at, members = newtables, newat, newmembers
    always = set()
    # Code addresses and vtable references at unaligned data offsets.
    for lo, hi, immutable, data in im.regions:
        for o in range(0, len(data) - 7):
            a = lo + o
            if a % 8 == 0 or base <= a < base + 8 * N:
                continue
            w = struct.unpack_from('<Q', data, o)[0]
            s = code(w)
            if s is not None:
                always.add(s)
            for idx in at.get(w & ~7, ()):
                always.update(tables[idx])
    for a, w in words:
        s = code(w)
        if s is not None and a not in members:
            always.add(s)
        for idx in at.get(w & ~7, ()):
            always.update(tables[idx])
    releases = {}
    for pc in starts:
        if ins[pc][0] in (0x18, 0xb7, 0xb4):
            if ins[pc][0] == 0x18:
                imm = ((ins[pc + 1][4] & 0xffffffff) << 32) | (ins[pc][4] & 0xffffffff)
            else:
                imm = ins[pc][4] % (1 << 64) if ins[pc][0] == 0xb7 else ins[pc][4] & 0xffffffff
            t = set()
            if code(imm) is not None:
                t.add(code(imm))
            for idx in at.get(imm & ~7, ()):
                t.update(tables[idx])
            if t:
                releases[pc] = t
    entries = set(im.calls.values())
    noret = set()

    def returns(pc):
        h = host(pc)
        return not (h in NEVER or im.calls.get(pc) in noret)

    def may_return(f):
        seen, todo = set(), [f]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in starts: continue
            seen.add(pc)
            if kind(pc) == 'Exit': return True
            op = ins[pc][0]
            if op == 0x85:
                if returns(pc): todo.append(pc + 1)
            elif op == 0x8d: todo.append(pc + 1)
            else: todo.extend(im.after[pc])
        return False
    changed = True
    while changed:
        changed = False
        for f in sorted(entries - noret):
            if not may_return(f): noret.add(f); changed = True
    callers = collections.defaultdict(list)
    for c, f in im.calls.items():
        callers[f].append(c)

    def body(f):
        seen, todo = set(), [f]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in starts: continue
            seen.add(pc)
            op = ins[pc][0]
            if kind(pc) == 'Exit': continue
            if op == 0x85:
                if returns(pc): todo.append(pc + 1)
            elif op == 0x8d: todo.append(pc + 1)
            else: todo.extend(im.after[pc])
        return seen
    bodies = {}

    def walk(roots):
        seen, todo = set(), list(roots)
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in starts: continue
            seen.add(pc)
            op = ins[pc][0]
            if kind(pc) == 'Exit': continue
            if op == 0x85:
                if pc in im.calls: todo.append(im.calls[pc])
                if returns(pc): todo.append(pc + 1)
            elif op == 0x8d: todo.append(pc + 1)
            else: todo.extend(im.after[pc])
        return seen

    released = set(always)
    while True:
        R = walk({im.entry} | released)
        fentries = {im.entry} | set(im.calls.values()) | released
        exits_of = collections.defaultdict(set)   # exit slot -> functions it returns from
        for f in fentries:
            if f not in bodies:
                bodies[f] = body(f)
            for pc in bodies[f]:
                if kind(pc) == 'Exit':
                    exits_of[pc].add(f)
        # Backward danger propagation over "after" edges.
        pred = collections.defaultdict(list)
        seeds = set()
        for pc in R:
            op = ins[pc][0]
            if op == 0x8d:
                seeds.add(pc); continue
            if kind(pc) == 'Exit':
                for f in exits_of.get(pc, ()):
                    if f in released:
                        seeds.add(pc)
                    for c in callers.get(f, ()):
                        pred[c + 1].append(pc)
                continue
            if op == 0x85:
                if pc in im.calls:
                    pred[im.calls[pc]].append(pc)
                    if returns(pc) and False:
                        pass
                else:
                    h = host(pc)
                    if h is None or h in CPI:
                        seeds.add(pc)
                    elif h not in NEVER:
                        pred[pc + 1].append(pc)
                continue
            for s in im.after[pc]:
                pred[s].append(pc)
        danger, todo = set(seeds), list(seeds)
        while todo:
            x = todo.pop()
            for p in pred.get(x, ()):
                if p not in danger:
                    danger.add(p); todo.append(p)
        nxt = set(always)
        withheld = set()
        for pc, t in releases.items():
            if pc in R:
                if pc + (2 if ins[pc][0] == 0x18 else 1) in danger:
                    nxt |= t
                else:
                    withheld.add(pc)
        if nxt == released:
            break
        released = nxt
    callx = {pc for pc in starts if ins[pc][0] == 0x8d}
    excl = callx - R
    return excl, withheld


tot = collections.Counter()
for n in names:
    cert = json.loads((out / (n + '.json')).read_text())
    old = set(cert.get('unreachable_slots', []))
    excl, withheld = analyze(n)
    c = collections.Counter(status.get((n, s), 'not_in_ledger') for s in excl - old)
    tot.update(c)
    tot['lost'] += len(old - excl)
    print(n, 'native', len(old), 'proto', len(excl), 'new', dict(c), 'lost', len(old - excl), 'withheld', len(withheld), flush=True)
print(dict(tot))
