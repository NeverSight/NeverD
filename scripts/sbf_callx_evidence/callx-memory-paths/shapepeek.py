"""For the top shapes, print a compact signature of a representative function:
callx lines with the loads feeding them, direct calls, lddw of rodata, and size.
Usage: shapepeek.py <first> <last>"""
import json, sys, collections
a, b = int(sys.argv[1]), int(sys.argv[2])
sys.argv = ['x']
import oracle_probe  # noqa: E402

def rostr(im, imm, n=24):
    imm = int(imm, 0) if isinstance(imm, str) else imm
    a = imm if imm >= 0x100000000 else 0x100000000 + imm
    for lo, hi, _, data in im.regions:
        if lo <= a < hi:
            b = data[a - lo:a - lo + n]
            return ''.join(chr(c) if 32 <= c < 127 else ('\\n' if c == 10 else '.') for c in b)
    return '?'
s = json.load(open('relocated/out7/owner-shapes.json'))
items = sorted(s.items(), key=lambda kv: -len(kv[1]))[a:b]
cache = {}
for i, (k, v) in enumerate(items, a):
    prog, site, owner, off, kind = v[0]
    if prog not in cache:
        cache[prog] = oracle_probe.Escape(prog).im
    im = cache[prog]
    sites = sorted(x[1] for x in v if x[0] == prog)
    print('== shape %d %s n=%d progs=%d rep=%s f%d sites=%s' % (i, k, len(v), len({x[0] for x in v}), prog, owner, sites))
    p, n, lines = owner, 0, []
    end = max(sites) + 8
    while p <= end and n < 900:
        if p in im.starts:
            r = im.render(p)
            op = r[1]
            if op.startswith('call') or op.startswith('lddw') or p in sites or op == 'exit':
                t = (' -> f%d' % im.calls[p]) if p in im.calls else ''
                if op.startswith('lddw'):
                    t = ' "%s"' % rostr(im, r[5], 16)
                lines.append('%s%d %s d=%d s=%d off=%d imm=%s%s' % ('>' if p in sites else ' ', p, op, r[2], r[3], r[4], r[5], t))
            n += 1
        p += 1
    print('\n'.join(lines[:40]))
