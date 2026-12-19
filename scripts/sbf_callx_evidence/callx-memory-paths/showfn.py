"""Print a function's instructions with call targets and rodata previews.
Usage: showfn.py <program> <function-start> [limit] [mark-pcs comma-separated]"""
import sys
sys.argv, args = ['x'], sys.argv[1:]
import oracle_probe  # noqa: E402

def rostr(im, imm, n=24):
    imm = int(imm, 0) if isinstance(imm, str) else imm
    a = imm if imm >= 0x100000000 else 0x100000000 + imm
    for lo, hi, _, data in im.regions:
        if lo <= a < hi:
            b = data[a - lo:a - lo + n]
            return ''.join(chr(c) if 32 <= c < 127 else ('\\n' if c == 10 else '.') for c in b)
    return '?'
name, start = args[0], int(args[1])
limit = int(args[2]) if len(args) > 2 else 400
marks = {int(x) for x in args[3].split(',')} if len(args) > 3 and args[3] else set()
im = oracle_probe.Escape(name).im
def preview(addr):
    off = addr - 0x100000000
    for lo, hi, data in getattr(im, 'regions', [])[:0]:
        pass
    try:
        b = bytes(im.ro[off:off + 24]) if hasattr(im.ro, '__getitem__') else b''
    except Exception:
        b = b''
    s = ''.join(chr(c) if 32 <= c < 127 else '.' for c in b)
    return s
p, n = start, 0
while n < limit and p in im.starts:
    r = im.render(p)
    extra = ''
    op, d, s, off, imm = im.ins[p]
    if p in im.calls:
        extra = ' -> f%d' % im.calls[p]
    if r[1].startswith('lddw'):
        extra = ' "%s"' % rostr(im, r[5])
    print(('>' if p in marks else ' '), p, r[1], 'd=%d s=%d off=%d imm=%s' % (r[2], r[3], r[4], r[5]), ('->%s' % r[6]) if r[6] is not None else '', extra)
    if r[1] == 'exit' and p + 1 in im.functions if hasattr(im, 'functions') else False:
        pass
    p += 1
    while p not in im.starts and p < start + limit * 2:
        p += 1
    n += 1
    if p in getattr(im, 'functions', ()) and p != start:
        print('   ---- f%d' % p)
