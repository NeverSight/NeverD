"""The payload branch of <PanicInfo as Display>::fmt is dead: every PanicInfo carries a message.

core's <PanicInfo as Display>::fmt writes "panicked at {location}", then the message when
`message` (PanicInfo + 16) is Some, else downcasts the payload to &str / String. In these
programs the only PanicInfo it ever sees is the one `core::panicking::panic_fmt` builds on its
stack, whose message slot is panic_fmt's first argument, a `&fmt::Arguments` (a reference, never
null). So the `jeq message, 0` edge into the payload branch is dead.

Checked mechanically per program:
  - display: the function that loads the "panicked at " string, reads [self+16] and tests it
    against 0 (the guarded branch is the dead edge);
  - its callers: only direct calls from `<&PanicInfo as Display>::fmt` (a 3-instruction wrapper
    `r1 = [r1]; call display; exit`), whose address is materialized by one LDDW in the panic hook;
  - the hook's callers, and theirs, up to panic_fmt: each function in the chain has exactly one
    caller and passes its first argument unchanged (r1 is not redefined before the call);
  - panic_fmt stores its first argument at frame cell B + 16 and calls the next function with
    r1 = r10 + B (the PanicInfo it built);
  - no other LDDW or data word materializes display or the wrapper.
Premise N: a Rust reference is never null (panic_fmt's first argument is `&Arguments`).
Then, as rangedead.py: no trace takes the dead edge, every executed slot stays reachable after
reclose.py drops it, no excluded site has a known target.

Usage: panicmsg.py <program>...  (writes out7/panicmsg/<program>.json)"""
import bisect, collections, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M))
sys.path.insert(0, str(M / 'relocated'))
_cwd = os.getcwd()
os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)


def lddw_value(im, pc):
    return im.ins[pc][4] & 0xffffffff | ((im.ins[pc + 1][4] & 0xffffffff) << 32)


def rostr(im, a, n=16):
    for lo, hi, _, data in im.regions:
        if lo <= a < hi:
            return bytes(data[a - lo:a - lo + n])
    return b''


def analyse(name, ledger):
    im = entry.Image(name)
    calls = collections.defaultdict(list)
    for c, f in im.calls.items():
        calls[f].append(c)
    starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]
    lddws = collections.defaultdict(list)
    for pc in im.starts:
        if im.ins[pc][0] == 0x18 and pc + 1 < len(im.ins):
            lddws[lddw_value(im, pc)].append(pc)
    words = collections.Counter()
    for lo, hi, _, data in im.regions:
        b = bytes(data)
        for o in range(0, len(b) - 7):
            words[struct.unpack_from('<Q', b, o)[0]] += 1
    addr = lambda slot: im.base + 8 * slot
    # 1. the display function: loads "panicked at " and tests [self+16] against 0
    cands = []
    for v, pcs in lddws.items():
        if rostr(im, v, 12) == b'panicked at ':
            for pc in pcs:
                cands.append(pc)
    displays = set()
    for pc in cands:
        # the function start: walk back to an instruction that is a direct-call target
        f = max([s for s in calls if s <= pc] or [None])
        if f is not None and pc - f < 16:
            displays.add(f)
    if len(displays) != 1:
        return dict(skipped='display not identified', candidates=sorted(displays))
    disp = displays.pop()
    # self is saved from r1 at entry (mov rS, r1); find `ldxdw rX, [rS+16]` followed by `jeq rX, 0, +k`
    selfreg = None
    for p in range(disp, disp + 4):
        op, d, s, off, imm = im.ins[p]
        if op == 0xbf and s == 1:
            selfreg = d
            break
    dead, guard = None, None
    for p in range(disp, disp + 120):
        if p not in im.starts:
            continue
        op, d, s, off, imm = im.ins[p]
        if op == 0x79 and s == selfreg and off == 16 and im.ins[p + 1][0] == 0x15 and im.ins[p + 1][1] == d and im.ins[p + 1][4] == 0:
            q = p + 1
            dead = (q, q + 1 + im.ins[q][3])
            guard = p
            break
    if dead is None:
        return dict(skipped='message test not found', display=disp)
    # 2. callers of display: only the wrapper r1=[r1]; call disp; exit
    dcalls = calls[disp]
    if len(dcalls) != 1:
        return dict(skipped='display has %d direct callers' % len(dcalls), display=disp)
    w = dcalls[0] - 1
    if im.ins[w][0] != 0x79 or im.ins[w][1] != 1 or im.ins[w][2] != 1 or im.ins[w][3] != 0 or im.ins[w + 2][0] != 0x95:
        return dict(skipped='wrapper shape', display=disp, wrapper=w)
    if calls.get(w) or words[addr(disp)] or lddws.get(addr(disp)):
        return dict(skipped='display or wrapper referenced elsewhere', display=disp, wrapper=w)
    mats = lddws.get(addr(w), [])
    if len(mats) != 1 or words[addr(w)]:
        return dict(skipped='wrapper materialized %d times (+%d data words)' % (len(mats), words[addr(w)]), wrapper=w)
    hook = owner(mats[0])
    chain = [hook]
    # the hook stores its entry r1 at frame cell X first, and pairs the wrapper with r10 + X
    op, d, s_, off, imm = im.ins[hook]
    if not (op == 0x7b and d == 10 and s_ == 1):
        return dict(skipped='hook does not save its argument first', hook=hook)
    X_ = off
    m = mats[0]
    st = [p for p in range(m + 2, m + 4) if im.ins[p][0] == 0x7b and im.ins[p][1] == 10 and im.ins[p][2] == 1]
    if not st:
        return dict(skipped='wrapper pointer not stored', hook=hook)
    fcell = im.ins[st[0]][3]
    vstore = [p for p in range(hook, m + 12) if im.ins[p][0] == 0x7b and im.ins[p][1] == 10 and im.ins[p][3] == fcell - 8]
    if len(vstore) != 1:
        return dict(skipped='argument value cell not found', hook=hook)
    q = vstore[0]
    vr = im.ins[q][2]
    a1, a2 = im.ins[q - 2], im.ins[q - 1]
    if not (a1[0] == 0xbf and a1[1] == vr and a1[2] == 10 and a2[0] == 0x07 and a2[1] == vr and a2[4] == X_):
        return dict(skipped='the formatted value is not the hook argument', hook=hook)
    # 3. up the call graph from the hook: every caller either passes r1 through unchanged (straight
    #    line from its entry to the call) or builds the PanicInfo itself, panic_fmt-style: stores its
    #    entry r1 at frame cell B + 16 and calls with r1 = r10 + B
    builders, passes, seen, none_builders = [], [], set(), []

    def check(g, depth):
        if depth > 8:
            return 'call graph too deep above f%d' % g
        if g in seen:
            return None
        seen.add(g)
        if words[addr(g)] or lddws.get(addr(g)):
            return 'f%d is referenced as data' % g
        cs = calls.get(g, [])
        if not cs:
            return 'f%d has no direct callers' % g
        for c in cs:
            h = owner(c)
            hend = min((x for x in starts if x > h), default=len(im.ins))
            for p in range(h, hend):
                if p in im.starts and p != c:
                    for q in im.after[p]:
                        if h < q <= c and q != p + (2 if im.ins[p][0] == 0x18 else 1):
                            return 'a jump enters f%d before its call at %d' % (h, c)
            r1def = None
            for p in range(c - 1, h - 1, -1):
                if p not in im.starts:
                    continue
                op, d, s_, off, imm = im.ins[p]
                if op in (0x85, 0x8d):
                    return 'f%d calls something before %d' % (h, c)
                if d == 1 and im.op[op][1] != 'Store' and im.op[op][2] not in ('BranchImm', 'BranchReg', 'Branch'):
                    r1def = p
                    break
            if r1def is None:
                passes.append(c)
                why = check(h, depth + 1)
                if why:
                    return why
                continue
            if not (im.ins[r1def][0] == 0x07 and r1def - 1 >= h and im.ins[r1def - 1][0] == 0xbf
                    and im.ins[r1def - 1][1] == 1 and im.ins[r1def - 1][2] == 10):
                return 'caller f%d passes another r1 at %d' % (h, c)
            B = im.ins[r1def][4]
            stores = [p for p in range(h, c) if p in im.starts and im.op[im.ins[p][0]][1] == 'Store' and im.ins[p][1] == 10
                      and im.ins[p][3] < B + 24 and B + 16 < im.ins[p][3] + 8]
            def zero_stored(sp):
                sr = im.ins[sp][2]
                return any(p in im.starts and im.ins[p][0] == 0xb7 and im.ins[p][1] == sr and im.ins[p][4] == 0
                           and all(not (q in im.starts and im.ins[q][1] == sr and im.op[im.ins[q][0]][1] != 'Store')
                                   for q in range(p + 1, sp)) for p in range(h, sp))
            if len(stores) == 1 and im.ins[stores[0]][0] == 0x7b and im.ins[stores[0]][3] == B + 16 \
                    and zero_stored(stores[0]):
                # message None: the payload vtable must be a constant (an LDDW stored at B + 8)
                sp = stores[0]
                zero = True
                vst = [p for p in range(h, c) if p in im.starts and im.ins[p][0] == 0x7b and im.ins[p][1] == 10
                       and im.ins[p][3] == B + 8]
                if not zero or len(vst) != 1:
                    return 'f%d: message slot neither its argument nor None with a constant payload' % h
                vr = im.ins[vst[0]][2]
                lds = [p for p in range(h, vst[0]) if p in im.starts and im.ins[p][0] == 0x18 and im.ins[p][1] == vr]
                if not lds or any(q in im.starts and im.ins[q][1] == vr and q != lds[-1] and im.op[im.ins[q][0]][1] != 'Store'
                                  for q in range(lds[-1], vst[0])):
                    return 'f%d: payload vtable not a constant' % h
                none_builders.append((h, lddw_value(im, lds[-1])))
                continue
            if len(stores) != 1 or im.ins[stores[0]][0] != 0x7b or im.ins[stores[0]][3] != B + 16 or im.ins[stores[0]][2] != 1:
                return 'f%d: message slot not stored from its argument' % h
            if any(p in im.starts and im.ins[p][1] == 1 and im.op[im.ins[p][0]][1] != 'Store'
                   for p in range(h, stores[0])):
                return 'f%d redefines r1 before storing the message' % h
            builders.append(h)
        return None

    why = check(hook, 0)
    if why:
        return dict(skipped=why, hook=hook)
    chain = [hook] + sorted(seen - {hook})
    panic_fmt = sorted(set(builders))
    typeids = []
    if none_builders:
        # the &str test in display: ldxdw r1,[r10+T]; lddw r2,K1; jne r1,r2; ldxdw r1,[r10+T+8]; lddw r2,K2; jeq r1,r2
        test = None
        for p in range(guard, guard + 60):
            if p in im.starts and im.ins[p][0] == 0x79 and im.ins[p][2] == 10 and im.ins[p + 1][0] == 0x18 \
                    and im.ins[p + 3][0] == 0x5d and im.ins[p + 4][0] == 0x79 and im.ins[p + 4][3] == im.ins[p][3] + 8 \
                    and im.ins[p + 5][0] == 0x18 and im.ins[p + 7][0] == 0x1d:
                test = (lddw_value(im, p + 1), lddw_value(im, p + 5), p + 7)
                break
        if test is None:
            return dict(skipped='payload type test not found', display=disp)
        K1, K2, jq = test
        for h, V in none_builders:
            fwd = struct.unpack('<Q', rostr(im, V + 24, 8))[0] if len(rostr(im, V + 24, 8)) == 8 else None
            tf = (fwd - im.base) // 8 if fwd is not None else None
            if tf is None or tf not in im.starts:
                return dict(skipped='payload type_id of f%d unknown' % h)
            body = [tf, tf + 2, tf + 3, tf + 5, tf + 6]
            ins = [im.ins[x] for x in body]
            if not (ins[0][0] == 0x18 and ins[1][0] == 0x7b and ins[2][0] == 0x18 and ins[3][0] == 0x7b and ins[4][0] == 0x95
                    and ins[1][1] == 1 and ins[3][1] == 1 and {ins[1][3], ins[3][3]} == {0, 8}):
                return dict(skipped='payload type_id of f%d not two constants' % h)
            w = {ins[1][3]: lddw_value(im, tf), ins[3][3]: lddw_value(im, tf + 3)}
            typeids.append((h, hex(V), hex(w[0]), hex(w[8])))
            if (w[0], w[8]) == (K1, K2):
                return dict(skipped='a None-message builder carries a &str payload', builder=h)
        dead = (jq, jq + 1 + im.ins[jq][3])
    from ipcp_ms import traces_for
    import reclose
    from rangedead import known_targets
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
    if dead in executed_edges:
        return dict(skipped='a trace takes the dead edge')
    rd = M / 'relocated/out7/rangedead' / (name + '.json')
    rdead = set()
    if rd.exists():
        rj = json.loads(rd.read_text())
        if not rj.get('skipped'):
            rdead = set(map(tuple, rj['dead_edges']))
    R0 = reclose.closure(name, frozenset(rdead))
    R1 = reclose.closure(name, frozenset(rdead | {dead}))
    exec_missing = sorted(p for p in executed_slots if p in im.starts and p not in R1)
    if exec_missing:
        return dict(skipped='executed slots unreached without the dead edge', slots=exec_missing[:10])
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'panic_message_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(premise='N: a Rust reference is never null (panic_fmt takes &fmt::Arguments)', display=disp, guard=guard,
                none_message_builders=typeids,
                wrapper=w, hook=hook, chain=chain, panic_fmt=panic_fmt, dead_edges=[dead], excluded=excluded,
                bound=len(bound))


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/panicmsg'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = analyse(n, ledger)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only (chain %s)' % (len(r['excluded']), r['bound'], r['chain']), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
