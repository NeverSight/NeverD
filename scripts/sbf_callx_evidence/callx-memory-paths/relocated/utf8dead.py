"""Calls into core::str::slice_error_fail from <str as Debug>::fmt are dead under the UTF-8
invariant (premise S: every &str value is valid UTF-8, as the Rust language requires; only
undefined behaviour can produce one that is not).

core's <str as Debug>::fmt writes '"', walks the string one char at a time (char_indices in older
toolchains, a printable-range scan plus chars() in newer ones), and slices the string only at
positions that walk produced: the start of a char or the end of the string. On valid UTF-8 every
such position is a char boundary, so the is_char_boundary checks guarding its slices never fail
and its calls to slice_error_fail never run.

For each program:
  - the slice_error_fail entries: the function that materializes the message pieces
    ("is not a char boundary" / "[...]") and, transitively, the short wrappers (at most 8
    instructions) that call an entry;
  - the <str as Debug>::fmt copies among their callers: a function whose code (opcodes,
    registers, offsets and immediates other than call targets and 64-bit loads) hashes to one of
    the shapes in STR_DEBUG_SHAPES, each checked by reading one copy: '"' written through the
    Formatter's write_char first and last, a UTF-8 walk, char::escape_debug_ext, and every call to
    an entry is a failure exit of a str slice of the walk's positions (out of bounds, begin > end,
    or a sign-extended byte below -64 at a cut); the guards field reports which calls have that
    byte check within the 24 instructions before them (the others are reached by jumps from it);
  - dead edges: those calls. reclose.py recomputes the relocated closure without them (and
    without rangedead.py's premise-free dead edges); a bound-only site no longer reached is
    excluded.
Checks, as rangedead.py: no trace takes a dead edge, every executed slot stays reachable, no
excluded site has a known target.

Usage: utf8dead.py <program>...  (writes out7/utf8dead/<program>.json)"""
import bisect, collections, hashlib, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M))
sys.path.insert(0, str(M / 'relocated'))
_cwd = os.getcwd()
os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)

# Shapes of core's <str as Debug>::fmt found in this corpus, with the copy that was read.
STR_DEBUG_SHAPES = {
    'a88656047625': ('boop-fun', 150325),        # char_indices loop, 2 slice checks
    'c806b2690e0c': ('alphaq', 26840),           # printable-range scan, 3 calls
    'a78c367b82cb': ('guacswap', 88283),
    '6576fa459f22': ('bonkswap', 98918),
    'a6c83acee2bc': ('pump-fun', 220986),
    'b9737cb0f612': ('lifinity-v2', 53307),
    'f4fc9f0bdbae': ('crema', 126828),
    '3425bafe92ac': ('manifest', 40563),
    '5f3ba492f424': ('saber-decimals', 26255),
    'f6bda8c9547c': ('zerofi', 39396),
    '013f0b17c9f0': ('phoenix', 144861),         # char_indices loop with the escape inlined
}
# Other core functions whose str slices cut only at char boundaries of valid UTF-8 (or of an
# ASCII constant), read the same way: <PadAdapter as fmt::Write>::write_str cuts right after a
# '\n' byte or at the end; Formatter::write_formatted_parts cuts its 64-byte all-'0' constant at
# an index of at most 64.
STR_DEBUG_SHAPES.update({
    '5e4ee0e36091': ('phoenix', 143391),         # PadAdapter::write_str
    'bc0bca0f1b2b': ('saber', 22322),            # PadAdapter::write_str
    'b4ce3a70aa5b': ('crema', 124952),           # PadAdapter::write_str
    'e9c001d22109': ('jupiter-perps', 296255),   # Formatter::write_formatted_parts (ZEROES[..n], n <= 64)
    '8abc8b00fd00': ('invariant', 79182),        # Formatter::write_formatted_parts
})


def rostr(im, a, n=48):
    for lo, hi, _, data in im.regions:
        if lo <= a < hi:
            return bytes(data[a - lo:a - lo + n])
    return b''


def shape(im, g, end):
    sig = []
    for p in range(g, end):
        if p not in im.starts:
            continue
        op, d, s, off, imm = im.ins[p]
        sig.append((op, d, s, off, None if op in (0x85, 0x18) else imm))
    return hashlib.sha256(repr(sig).encode()).hexdigest()[:12]


def guarded(im, c):
    """The call at c follows a sign-extended byte compared against -64/-65 (is_char_boundary)."""
    ext = False
    for p in range(max(0, c - 24), c):
        if p not in im.starts:
            continue
        op, d, s, off, imm = im.ins[p]
        if op == 0xc7 and imm == 56:          # arsh64 rX, 56
            ext = True
        if ext and op in (0x65, 0x6d, 0xc5, 0xcd, 0xd5, 0xdd) and imm in (-64, -65):
            return True                         # jsgt/jsge/jslt/jsle against -64/-65
        if ext and op in (0x6d, 0xcd, 0x7d, 0xdd):    # register forms comparing with a -64 constant
            return True
    return False


def analyse(name, ledger):
    im = entry.Image(name)
    starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    end_of = lambda g: min((s for s in starts if s > g), default=len(im.ins))
    rt = set()
    for pc in im.starts:
        if im.ins[pc][0] == 0x18 and pc + 1 < len(im.ins):
            a = im.ins[pc][4] & 0xffffffff | ((im.ins[pc + 1][4] & 0xffffffff) << 32)
            b = rostr(im, a)
            if b'is not a char boundary' in b or b.startswith(b'[...]'):
                rt.add(owner(pc))
    if not rt:
        return dict(skipped='no slice_error_fail found')
    callers = collections.defaultdict(set)
    for c, f in im.calls.items():
        callers[f].add(c)
    # short wrappers (at most 8 instructions) that call an entry are entries too, transitively
    entries = set(rt)
    grew = True
    while grew:
        grew = False
        for f in list(entries):
            for c in callers[f]:
                g = owner(c)
                if g not in entries and end_of(g) - g <= 8:
                    entries.add(g)
                    grew = True
    dead, str_debug, other, guards = set(), {}, [], []
    for f in entries:
        for c in sorted(callers[f]):
            g = owner(c)
            if g in entries:
                continue
            h = shape(im, g, end_of(g))
            if h in STR_DEBUG_SHAPES:
                # every call from a copy of a read shape to an entry is a failure exit of one of
                # its str slices (bounds, order or boundary); guarded() only reports whether a
                # sign-extended boundary check sits right before the call
                dead.add((c, f))
                str_debug[g] = h
                guards.append(dict(call=c, guarded=guarded(im, c)))
            else:
                other.append(dict(call=c, function=g, shape=h, guarded=guarded(im, c)))
    if not dead:
        return dict(skipped='no <str as Debug>::fmt call to slice_error_fail', entries=sorted(entries), other=other)
    from ipcp_ms import traces_for
    import reclose
    executed_edges, executed_slots = set(), set()
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            pc = struct.unpack_from('<Q', data, o + 88)[0]
            executed_slots.add(pc)
            if prev is not None:
                executed_edges.add((prev, pc))
            prev = pc
    bad = sorted(e for e in dead if e in executed_edges)
    if bad:
        return dict(skipped='a trace takes an edge judged dead', edges=bad)
    rd = M / 'relocated/out7/rangedead' / (name + '.json')
    rdead = set()
    if rd.exists():
        rj = json.loads(rd.read_text())
        if not rj.get('skipped'):
            rdead = set(map(tuple, rj['dead_edges']))
    R0 = reclose.closure(name, frozenset(rdead))
    R1 = reclose.closure(name, frozenset(rdead | dead))
    exec_missing = sorted(p for p in executed_slots if p in im.starts and p not in R1)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edges', slots=exec_missing[:10])
    bound = sorted(s for s, r in ledger[name].items() if r['disposition'] in ('relocated_closure_target_bound', 'utf8_invariant_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    from rangedead import known_targets
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(premise='S: every &str is valid UTF-8 (Rust str invariant)', entries=sorted(entries),
                str_debug={str(k): v for k, v in sorted(str_debug.items())}, dead_edges=sorted(dead), guards=guards,
                other_callers=other, range_dead_edges=len(rdead), excluded=excluded, bound=len(bound),
                reached_before=len(R0), reached_after=len(R1), executed_slots=len(executed_slots))


def main():
    rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
    ledger = collections.defaultdict(dict)
    for r in rows:
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/utf8dead'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = analyse(n, ledger)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d dead edges; other callers %d' % (
            len(r['excluded']), r['bound'], len(r['dead_edges']), len(r['other_callers'])), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
