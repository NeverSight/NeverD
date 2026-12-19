"""Slot-typed target bounds for bound-only sites (premise-labelled).

For a site whose CALLX register has, within its function, only eight-byte
loads at offset 24, 32 or 40 as reaching definitions, the bound is the method
at those slots of every recognized vtable, intersected with the released set.
A path that reaches the function entry, a call that clobbers the register, or
any other definition leaves the site with the released-set bound. Premise:
such a load reads the method slot of a vtable at its base. Traces support it
with no counterexample at these offsets (relocated/p3-check.json), and on the
1,085 sites with observed, synthetic or route-certified targets the bound
contains every known target (slot_bounds_validate.py,
out7/slot-bounds-ground-truth.json). Offsets 0, 8 and 48+ have non-vtable
loads and are left alone."""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]).resolve()
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
by = collections.defaultdict(list)
for r in rows:
    if r['disposition'] == 'relocated_closure_target_bound':
        by[r['sample']].append(r)
result = {}
for n, rs in sorted(by.items()):
    im = entry.Image(n)
    cert = json.loads((out / (n + '.json')).read_text())
    released = set(cert['released_slots'])
    N, base = len(im.ins), im.base
    words = []
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
            a = lo + o
            if not (base <= a < base + 8 * N):
                words.append((a, struct.unpack_from('<Q', data, o)[0]))
    words.sort()
    tables = []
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
            ms.append(im.slot(words[j][1])); j += 1
        tables.append(ms)
    entries = {im.entry} | set(im.calls.values()) | released | set(im.functions.values())

    def writes(pc, reg):
        op, d, s_, off_, i_ = im.ins[pc]
        kind, form = im.op[op][1], im.op[op][2]
        if kind in ('Call', 'CallX'):
            return reg <= 5          # calls clobber r0-r5
        return d == reg and kind != 'Store' and form not in ('BranchImm', 'BranchReg', 'Branch') and kind not in ('Jump', 'Exit')

    def reaching_defs(site, reg):
        """Every definition of reg reaching site inside its function, or None."""
        defs, seen, todo = set(), set(), [p for p in im.pred.get(site, [])]
        while todo:
            pc = todo.pop()
            if pc in seen:
                continue
            seen.add(pc)
            if pc not in im.starts:
                return None
            if writes(pc, reg):
                defs.add(pc)
                continue
            if pc in entries:
                return None          # a parameter or a callee-saved value
            preds = im.pred.get(pc, [])
            if not preds or len(seen) > 20000:
                return None
            todo.extend(preds)
        return defs

    for r in rs:
        site = r['slot']
        reg = im.ins[site][1] if im.v == 3 else (im.ins[site][4] & 0xf)
        defs = reaching_defs(site, reg)
        if not defs:
            continue
        loads = []
        for ld in defs:
            op, d, s_, off, i_ = im.ins[ld]
            if op != 0x79 or off not in (24, 32, 40):
                break
            loads.append((ld, off))
        else:
            bound = set()
            for ld, off in loads:
                k = (off - 24) // 8
                bound |= {ms[k] for ms in tables if len(ms) > k}
            result.setdefault(n, {})[str(site)] = dict(loads=sorted(loads), offset=sorted({o for _, o in loads}),
                                                     targets=sorted(bound & released))
(out / 'slot-bounds.json').write_text(json.dumps(dict(
    premise='an eight-byte load at offset 24, 32 or 40 that defines a CALLX register reads that method slot of a vtable at its base',
    evidence='relocated/p3-check.json', sites=result), indent=1) + '\n')
print(sum(map(len, result.values())))
