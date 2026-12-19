"""Test the vtable premise on every observed CALLX in the register traces.

For each executed CALLX, find the instruction in the same frame that last
wrote the target register. When it is an eight-byte load whose address lies
inside a recognized vtable, the base register must also point inside that
vtable. Any other base falsifies the premise.
"""
import bisect, collections, glob, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
MAX_ALIGN, MAX_SIZE = 4096, 1 << 32
LOADS = {0x61, 0x69, 0x71, 0x79}
programs = {}
for line in open(X / 'programs.tsv'):
    name, so, pid, loader, sha = line.rstrip('\n').split('\t')
    programs[name] = pid


def vtables(im):
    N, base, code = len(im.ins), im.base, im.slot
    words = []
    for lo, hi, immutable, data in im.regions:
        for o in range((8 - lo % 8) % 8, len(data) - 7, 8):
            a = lo + o
            if not (base <= a < base + 8 * N):
                words.append((a, struct.unpack_from('<Q', data, o)[0]))
    words.sort()
    out = []
    for i in range(len(words) - 3):
        b = words[i][0]
        if words[i + 3][0] != b + 24:
            continue
        drop, size, align = words[i][1], words[i + 1][1], words[i + 2][1]
        if (drop and code(drop) is None) or not align or align & (align - 1) or align > MAX_ALIGN \
                or size > MAX_SIZE or size % align or code(words[i + 3][1]) is None:
            continue
        j = i + 3
        while j < len(words) and words[j][0] == b + 8 * (j - i) and code(words[j][1]) is not None:
            j += 1
        out.append((b, b + 8 * (j - i)))
    return out


tot = collections.Counter()
by_off = collections.Counter()
bad = []
for name, pid in sorted(programs.items()):
    im = entry.Image(name)
    tables = vtables(im)
    starts = [t[0] for t in tables]

    def table_of(a):
        k = bisect.bisect_right(starts, a) - 1
        hits = [t for t in tables[max(0, k - 1):k + 1] if t[0] <= a < t[1]]
        return hits

    paths = glob.glob(str(X / 'out' / name / '**' / '*.regs'), recursive=True) + \
        glob.glob(str(M / 'traces' / name / '*.regs'))
    for path in paths:
        idp = path[:-5] + '.program_id'
        if not os.path.exists(idp) or open(idp).read().strip() != pid:
            continue
        data = Path(path).read_bytes()
        rows = [struct.unpack_from('<12Q', data, o) for o in range(0, len(data) - 95, 96)]
        for i, row in enumerate(rows):
            pc = row[11]
            if pc >= len(im.ins) or im.ins[pc][0] != 0x8d:
                continue
            op, d, s, off, imm = im.ins[pc]
            reg = d if im.v == 3 else (imm & 0xf)
            tot['callx'] += 1
            for j in range(i - 1, max(-1, i - 256), -1):
                jpc = rows[j][11]
                jop, jd, js, joff, jimm = im.ins[jpc]
                kind = im.op[jop][1]
                if kind in ('Call', 'CallX', 'Exit'):
                    tot['crossed_frame'] += 1
                    break
                if jd != reg or kind in ('Jump',) or im.op[jop][2] in ('BranchImm', 'BranchReg', 'Branch') \
                        or kind.startswith('Store'):
                    continue
                if jop in LOADS:
                    a = (rows[j][js] + joff) % (1 << 64)
                    hits = table_of(a)
                    if jop == 0x79:
                        by_off[(joff, bool(hits))] += 1
                    if jop != 0x79:
                        tot['narrow_load'] += 1
                    elif not hits:
                        tot['load_outside_vtables'] += 1
                    else:
                        tot['vtable_load'] += 1
                        b = rows[j][js]
                        if not any(t[0] <= b < t[1] for t in hits):
                            bad.append((name, pc, jpc, hex(b), hex(a)))
                else:
                    tot['other_definition'] += 1
                break
print(dict(tot))
print('violations', len(bad), bad[:10])
print('8-byte target loads by (offset, inside a vtable):', sorted(by_off.items()))
json.dump({'totals': tot, 'violations': bad}, open(M / 'relocated' / 'p3-check.json', 'w'), indent=1)
