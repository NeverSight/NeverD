"""Static survey of format-spec (Placeholder) tables in each program.

1. Find core::fmt::write statically: a function whose first instructions store
   the default alignment (3, a byte) and the default fill (32) into its frame,
   and then test a word of the Arguments pointer r3 against 0 (the spec test).
   The tested offset gives the Arguments layout (fmt at +32: newer core; at +16:
   older core). The spec loop's stride must be 56.
2. Every rodata address that an LDDW immediate or an image data word names is a
   possible start of a Placeholder table. Read consecutive 56-byte elements while
   each is a valid Placeholder (alignment 0-3, Count tags 0-2, fill a Unicode
   scalar value) and collect the option values the table can set.
Writes out7/placeholder-scan.json."""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
os.chdir(M); sys.path.insert(0, str(M))
import entry, repair  # noqa: E402
REGION = 0x100000000
# Placeholder field offsets: (position, prec_tag, prec_val, width_tag, width_val, fill, flags, align)
LAYOUTS = {32: dict(position=32, prec=(0, 8), width=(16, 24), fill=40, flags=44, align=48),
           16: dict(position=0, prec=(8, 16), width=(24, 32), fill=40, flags=44, align=48)}

def find_write(im, owner):
    found = []
    starts = sorted({owner(p) for p in im.starts} | set(im.calls.values()))
    for f in starts:
        regs, saw_align, saw_fill, spec = {}, False, False, None
        p, n = f, 0
        while n < 16 and p < len(im.ins):
            if p not in im.starts:
                p += 1
                continue
            if p != f and owner(p) != f:
                break                        # do not run into the next function
            op, d, s, off, imm = im.ins[p]
            kind = im.op[op]
            if kind[1] == 'Mov' and kind[2] == 'DstImm':
                regs[d] = imm & 0xffffffff
            elif op == 0x18:
                regs[d] = (imm & 0xffffffff) | ((im.ins[p + 1][4] & 0xffffffff) << 32)
            elif kind[1] == 'Store' and d == 10:
                v = regs.get(s) if kind[2] == 'StoreReg' else imm & 0xffffffff
                if kind[3] == 8 and v == 3:
                    saw_align = True
                if v is not None and (v == 32 or (v >> 32) == 32):
                    saw_fill = True
                if v is not None and (v & 0xffffffff) in (0xe0000020, 0x60000020):
                    # packed FormattingOptions: fill ' ' and unknown alignment in one word
                    saw_align = saw_fill = True
            elif kind[1] == 'Load' and s == 3 and kind[3] == 64 and saw_align and saw_fill:
                q = p + 1
                while q < p + 4 and q in im.starts:
                    o2, d2, s2, off2, imm2 = im.ins[q]
                    if im.op[o2][2] == 'BranchImm' and d2 == d and imm2 == 0 and im.op[o2][1] in ('Eq', 'Ne'):
                        spec = off
                        break
                    q += 1
                if spec is not None:
                    break
            p += 1
            n += 1
        if spec is not None:
            found.append((f, spec))
    return found

def valid_char(c):
    return c <= 0x10FFFF and not (0xD800 <= c <= 0xDFFF)

def scan(name):
    im = entry.Image(name)
    owner = repair.owner_index(im)
    writes = find_write(im, owner)
    layout_keys = sorted({k for _, k in writes})
    data = {}
    for lo, hi, immutable, blob in im.regions:
        data[(lo, hi)] = blob
    def read(a, n):
        for (lo, hi), blob in data.items():
            if lo <= a and a + n <= hi:
                return blob[a - lo:a - lo + n]
        return None
    code_lo, code_hi = im.base, im.base + 8 * len(im.ins)
    refs = set()
    for p in im.starts:
        if im.ins[p][0] == 0x18:
            v = (im.ins[p][4] & 0xffffffff) | ((im.ins[p + 1][4] & 0xffffffff) << 32)
            a = v if v >= REGION else REGION + v
            refs.add(a)
    for (lo, hi), blob in data.items():
        for o in range((8 - lo % 8) % 8, len(blob) - 7, 8):
            w = struct.unpack_from('<Q', blob, o)[0]
            refs.add(w)
    refs = {a for a in refs if read(a, 56) is not None and not (code_lo <= a < code_hi)}
    res = {}
    for key in layout_keys:
        L = LAYOUTS.get(key)
        if L is None:
            continue
        cands = []
        for a in sorted(refs):
            elems = []
            q = a
            while True:
                b = read(q, 56)
                if b is None:
                    break
                ptag = struct.unpack_from('<Q', b, L['prec'][0])[0]
                wtag = struct.unpack_from('<Q', b, L['width'][0])[0]
                fill = struct.unpack_from('<I', b, L['fill'])[0]
                flags = struct.unpack_from('<I', b, L['flags'])[0]
                align = b[L['align']]
                if not (align <= 3 and ptag <= 2 and wtag <= 2 and valid_char(fill)):
                    break
                elems.append(dict(prec=ptag, width=wtag, fill=fill, flags=flags, align=align,
                                  zero=not any(b)))
                q += 56
                if len(elems) >= 64:
                    break
            if elems:
                cands.append((a, elems))
        nonzero = [(a, e) for a, e in cands if not all(x['zero'] for x in e)]
        opts = collections.Counter()
        for a, es in nonzero:
            for e in es:
                if e['flags'] & 4: opts['alternate'] += 1
                if e['flags'] & 8: opts['zero_pad'] += 1
                if e['flags'] & 1: opts['plus'] += 1
                if e['flags'] & 48: opts['debug_hex'] += 1
                if e['flags'] & ~63: opts['undefined_flags'] += 1
                if e['width'] != 2: opts['width'] += 1
                if e['prec'] != 2: opts['precision'] += 1
                if e['fill'] != 32: opts['fill'] += 1
                if e['align'] != 3: opts['align'] += 1
        strict = [(a, es) for a, es in nonzero if all(x['flags'] < 64 and x['fill'] >= 32 for x in es)]
        sopts = collections.Counter()
        for a, es in strict:
            for e in es:
                if e['flags'] & 4: sopts['alternate'] += 1
                if e['width'] != 2: sopts['width'] += 1
                if e['prec'] != 2: sopts['precision'] += 1
        res[key] = dict(candidates=len(cands), nonzero=len(nonzero), options=dict(opts),
                        strict=len(strict), strict_options=dict(sopts),
                        strict_tables=[[hex(a), len(es)] for a, es in strict][:40])
    return dict(writes=writes, layouts=layout_keys, scan=res)

if __name__ == '__main__':
    rows = [json.loads(l) for l in open('final/confirmed.jsonl')]
    names = sys.argv[1:] or sorted({r['sample'] for r in rows})
    out = {}
    for n in names:
        out[n] = scan(n)
        s = out[n]
        print(n, s['writes'], {k: (v['candidates'], v['nonzero'], v['strict'], v['strict_options']) for k, v in s['scan'].items()}, flush=True)
    if len(names) > 3:
        Path('relocated/out7/placeholder-scan.json').write_text(json.dumps(out, indent=1) + '\n')
