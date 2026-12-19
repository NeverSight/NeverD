"""Sites unreachable when a vtable address releases only the methods at or above it (premise U),
with the Formatter-option dead edges.

reclose.py recognizes a vtable by shape and lets a shape run on while code addresses continue, so
adjacent vtables in rodata merge into one table, and a materialized address anywhere inside it
releases every method of the merged table, including those below it (e.g. aldrin-v1: String's
fmt::Write vtable at 0x795c8 follows <&Box<dyn Error> as Debug>'s at 0x795a8 and releases its fmt).
reclose_up.py releases, for a materialized address v, only the code words at or above v.

Premise U: a method load through a vtable pointer reads at or above the address the pointer was
materialized from (Rust reads vtable entries at non-negative offsets from the vtable pointer and
never decrements it). Checked statically: every 8-byte load that defines a CALLX target register
(through moves) has a non-negative offset; and on every trace: the base register of each executed
CALLX method load holds an address some LDDW or data word materializes.

The site exclusions: reclose.py and reclose_up.py with the same dead edges (rangedead.py's,
fmtguard.py's and builderalt.py's), with the checks of rangedead.py.

Usage: vtup.py <program>...  (writes out7/vtup/<program>.json)"""
import collections, json, os, struct, sys
from pathlib import Path

M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M))
sys.path.insert(0, str(M / 'relocated'))
_cwd = os.getcwd()
os.chdir(M)
import entry  # noqa: E402
os.chdir(_cwd)


def edges(kind, name):
    p = M / 'relocated/out7' / kind / (name + '.json')
    if not p.exists():
        return set()
    j = json.loads(p.read_text())
    return set() if j.get('skipped') else set(map(tuple, j.get('dead_edges', [])))


def method_load(im, pc):
    """The 8-byte load defining the CALLX target register at pc (through moves and own-frame
    spills, scanning back at most 64 instructions without crossing a call or jump), or None."""
    reg = im.ins[pc][4] & 0xf
    cell = None                                  # following a spilled value: the frame offset
    for p in range(pc - 1, max(-1, pc - 64), -1):
        if p not in im.starts:
            continue
        op, d, s, off, imm = im.ins[p]
        if op in (0x85, 0x8d, 0x95) or im.op[op][1] == 'Jump':
            return None
        if cell is not None:
            if op == 0x7b and d == 10 and off == cell:
                reg, cell = s, None
            continue
        if d != reg or im.op[op][1] == 'Store' or im.op[op][2] in ('BranchImm', 'BranchReg', 'Branch'):
            continue
        if op == 0xbf:
            reg = s
            continue
        if op == 0x79:
            if s == 10:
                cell = off                       # a reload: find the spill
                continue
            return p
        return None
    return None


def analyse(name, ledger):
    import reclose, reclose_up
    from ipcp_ms import traces_for
    from rangedead import known_targets
    im = entry.Image(name)
    dead = edges('rangedead', name) | edges('fmtguard', name) | edges('builderalt', name)
    R0 = reclose.closure(name, frozenset(dead))
    R1 = reclose_up.closure(name, frozenset(dead))
    refs = reclose_up.closure.refs
    # static: method loads have non-negative offsets
    import bisect
    starts = sorted({im.entry} | set(im.calls.values()) | set(im.functions.values()))
    owner = lambda pc: starts[bisect.bisect_right(starts, pc) - 1]

    def argcopies(f):
        regs = {5}
        for p in range(f, f + 8):
            if p in im.starts and im.ins[p][0] == 0xbf and im.ins[p][2] in regs:
                regs.add(im.ins[p][1])
        return regs
    neg, loads, argloads = [], {}, 0
    for pc in im.starts:
        if im.ins[pc][0] == 0x8d:
            lp = method_load(im, pc)
            if lp is not None:
                if im.ins[lp][2] in argcopies(owner(lp)) and im.ins[lp][3] <= -4096 + 4096 - 1 and im.ins[lp][3] < -4000:
                    argloads += 1          # a function pointer passed in the stack-argument area
                    continue
                loads[pc] = lp
                if im.ins[lp][3] < 0:
                    neg.append((pc, lp, im.ins[lp][3]))
    if neg:
        return dict(skipped='a CALLX method load has a negative offset', loads=neg[:10])
    # traces: every executed CALLX target is released under the upward rule (or reached otherwise)
    released = reclose_up.closure.released
    checked, bad, executed = 0, [], set()
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        n = len(data) // 96
        prev = None
        for i in range(n):
            pc = struct.unpack_from('<Q', data, 96 * i + 88)[0]
            executed.add(pc)
            if prev is not None and prev in im.starts and im.ins[prev][0] == 0x8d:
                checked += 1
                if pc not in released and pc not in R1:
                    bad.append((tr[-40:], prev, pc))
            prev = pc
    if bad:
        return dict(skipped='a traced CALLX target is not released under the upward rule', targets=bad[:10], checked=checked)
    lost = sorted(p for p in executed if p in im.starts and p in R0 and p not in R1)
    if lost:
        return dict(skipped='executed slots unreached with upward release', slots=lost[:10])
    bound = sorted(s for s, r in ledger[name].items()
                   if r['disposition'] in ('relocated_closure_target_bound', 'vtable_upward_unreachable'))
    excluded = [s for s in bound if s in R0 and s not in R1]
    known = [s for s in excluded if known_targets(ledger[name][s])]
    if known:
        return dict(skipped='would exclude a site with a known target', sites=known)
    return dict(premise='U: a method load through a vtable pointer reads at or above the address it was materialized from '
                        '(plus the Formatter-option premises of the dead edges used)',
                static_method_loads=len(loads), stack_argument_loads=argloads, traced_callx_checked=checked,
                dead_edges=len(dead),
                excluded=excluded, bound=len(bound), reached_before=len(R0), reached_after=len(R1))


def main():
    ledger = collections.defaultdict(dict)
    for r in map(json.loads, open(M / 'final/confirmed.jsonl')):
        ledger[r['sample']][r['slot']] = r
    outd = M / 'relocated/out7/vtup'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = analyse(n, ledger)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1, default=str) + '\n')
        print(n, r.get('skipped') or 'excluded %d of %d bound-only; %d static method loads, %d traced CALLX checked' % (
            len(r['excluded']), r['bound'], r['static_method_loads'], r['traced_callx_checked']), flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
