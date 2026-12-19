"""Independently check relocated-closure certificates on captured images.

The captured images hold the text and memory regions the agave loader
produced, so relocation does not go through NeverD's loader. This checker
recomputes code words, vtables, never-returning callees and sinks itself,
then checks the native certificate:

- the loader entry and every released slot are in the reach;
- the reach is closed: every successor of a reached instruction is reached,
  calls enter their targets and return unless the callee never returns;
- every reached call is internal or a known syscall;
- every reached LDDW either has its code addresses released or is panic-only
  by this checker's own sinks;
- the excluded CALLX slots are exactly the unreached ones.
"""
import collections, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]).resolve()
os.chdir(M)
sys.path.insert(0, str(M))
import entry  # noqa: E402

hosts = entry.image.hosts
NEVER = {b'abort', b'sol_panic_'}
CPI = {b'sol_invoke_signed_c', b'sol_invoke_signed_rust'}
MAX_ALIGN, MAX_SIZE = 4096, 1 << 32
names = sys.argv[2:] or sorted(p.stem for p in out.glob('*.json') if p.stem not in ('runs', 'trace-check', 'certify', 'callx-slots'))


def check(name):
    cert = json.loads((out / (name + '.json')).read_text())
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

    R = set()
    for b, e in cert['reachable_ranges']:
        R.update(range(b, e))
    released = set(cert['released_slots'])
    withheld = set(cert['panic_only_materializations'])
    if im.entry not in R:
        errors.append('entry not reached')
    if not always <= released:
        errors.append('unconditional code words not released: %s' % sorted(always - released)[:5])
    if not released <= R:
        errors.append('released slots not reached: %s' % sorted(released - R)[:5])
    mine_withheld = set()
    for pc in sorted(R & starts):
        op = ins[pc][0]
        if value(pc) is not None:
            t = releases(pc)
            if t:
                if panic_only(pc):
                    mine_withheld.add(pc)
                if pc in withheld:
                    if pc not in mine_withheld:
                        errors.append('withheld LDDW %d is not panic-only' % pc)
                elif not t <= released:
                    errors.append('LDDW %d targets not released' % pc)
            succ = [nxt(pc)]
        elif kind(pc) == 'Exit':
            succ = []
        elif op == 0x85:
            if pc in im.calls:
                if im.calls[pc] not in R:
                    errors.append('call target of %d not reached' % pc)
            elif host(pc) is None:
                errors.append('unresolved call %d reached' % pc)
            succ = [pc + 1] if returns(pc) else []
        elif op == 0x8d:
            succ = [pc + 1]
        else:
            succ = im.after[pc]
        for s in succ:
            if s in starts and s not in R:
                errors.append('successor %d of %d not reached' % (s, pc))
    callx = {pc for pc in starts if ins[pc][0] == 0x8d}
    excluded = set(cert.get('unreachable_slots', []))
    if not cert['closed']:
        errors.append('certificate not closed')
    if excluded != callx - R:
        errors.append('excluded CALLX differ: extra %s missing %s' % (sorted(excluded - (callx - R))[:5], sorted((callx - R) - excluded)[:5]))
    return {'version': im.v, 'errors': errors[:20], 'error_count': len(errors),
            'excluded': len(excluded), 'reach': len(R & starts),
            'vtables': [len(tables), cert['vtables']], 'loose_code_words': [loose, cert['loose_code_words']],
            'unreferenced_vtable_shapes': [unreferenced, cert['unreferenced_vtable_shapes']],
            'sinks_equal': sorted(sinks) == cert['panic_sinks'],
            'sinks': [len(sinks), len(cert['panic_sinks'])],
            'withheld_equal': mine_withheld == withheld, 'withheld': [len(mine_withheld), len(withheld)]}


results = {}
for n in names:
    results[n] = check(n)
    r = results[n]
    print(n, 'v%d' % r['version'], 'errors', r['error_count'], 'excluded', r['excluded'], 'vt', r['vtables'],
          'loose', r['loose_code_words'], 'sinks', r['sinks'], r['sinks_equal'], 'withheld', r['withheld'], r['withheld_equal'],
          r['errors'][:2], flush=True)
(out / 'certify.json').write_text(json.dumps(results, indent=1) + '\n')
print('programs', len(results), 'with errors', sum(bool(r['error_count']) for r in results.values()),
      'excluded', sum(r['excluded'] for r in results.values()))
