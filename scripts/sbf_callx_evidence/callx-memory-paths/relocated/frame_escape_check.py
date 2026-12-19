"""Dynamic check that frame pointers do not escape into non-stack memory (for fxa.py).

Same taint replay as frame_check.py (premise P3). In addition, every 8-byte
store of a frame-derived value is classified by where it lands: inside the
frame the value derives from, in a younger frame, in an older frame (a caller's,
so the pointer outlives its frame), or outside the stack (heap or input).
fxa.py assumes the last never happens.

Original description of the replay:

Replays every LiteSVM register trace with taint: a value derived from a
frame pointer carries that frame's r10. Taint flows through moves and
arithmetic, through memory (a store of a tainted value taints the 8-byte word
at its concrete address; a load returns the taint of the word it reads), into
callees through r1-r5 and back through r0, and r6-r10 are restored on return.
Every load or store through a tainted base must land inside the frame it is
derived from, [r10 - 4096, r10). A host call that writes memory clears the
taint of its destination words (memcpy copies taint word by word).

Writes relocated/<out>/frame-discipline.json: per program the number of
checked accesses through frame-derived pointers and the first violations."""
import collections, glob, json, os, struct, sys
from pathlib import Path

E = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(E))
cwd = os.getcwd()
os.chdir(E)
import entry  # noqa: E402
os.chdir(cwd)
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ipcp_ms import traces_for  # noqa: E402
MASK = (1 << 64) - 1
FRAME = 4096


def check(name, X, limit=None):
    im = entry.Image(name)
    hosts = entry.image.hosts
    checked, violations, traces = 0, [], 0
    stores = collections.Counter()
    escapes = []
    for tr in sorted(traces_for(name, X, E))[:limit]:
        traces += 1
        data = Path(tr).read_bytes()
        rows = [struct.unpack_from('<12Q', data, o) for o in range(0, len(data) - 95, 96)]
        taint = [None] * 11
        mem = {}
        saved = []
        for i, row in enumerate(rows):
            pc = row[11]
            regs = row[:11]
            taint[10] = regs[10]                # r10 is the current frame
            if pc not in im.starts:
                break
            op, d, s, off, imm = im.ins[pc]
            name_, kind, form, w, eff = im.op[op]
            nxt = rows[i + 1] if i + 1 < len(rows) else None

            def access(base_reg, n):
                nonlocal checked
                t = taint[base_reg]
                if t is None:
                    return
                a = (regs[base_reg] + off) & MASK
                checked += 1
                if not (t - FRAME <= a and a + n <= t):
                    if len(violations) < 20:
                        violations.append(dict(trace=Path(tr).name, row=i, pc=pc, frame=t, address=a, width=n))
            if op == 0x18:
                taint[d] = None
            elif kind == 'Load':
                n = w // 8
                access(s, n)
                a = (regs[s] + off) & MASK
                taint[d] = mem.get(a) if n == 8 else None
            elif kind == 'Store':
                n = w // 8
                access(d, n)
                a = (regs[d] + off) & MASK
                for b in range(a - 7, a + n):
                    mem.pop(b, None)
                if form != 'StoreImm' and n == 8 and taint[s] is not None:
                    mem[a] = taint[s]
                    t = taint[s]
                    if a >> 32 != 2:
                        stores['non_stack'] += 1
                        if len(escapes) < 20:
                            escapes.append(dict(trace=Path(tr).name, row=i, pc=pc, frame=t, address=a))
                    elif t - FRAME <= a < t:
                        stores['own_frame'] += 1
                    elif a < t - FRAME:
                        # SBF v0 frames grow upward: a lower address is an older (caller) frame
                        stores['older_frame'] += 1
                        if len(escapes) < 40:
                            escapes.append(dict(kind='older', trace=Path(tr).name, row=i, pc=pc, frame=t, address=a))
                    else:
                        stores['younger_frame'] += 1
            elif kind == 'Call' and pc in im.calls or kind == 'CallX':
                saved.append(list(taint[6:11]))
            elif kind == 'Call':
                nm = hosts.get(imm & 0xffffffff)
                if nm in (b'sol_memcpy_', b'sol_memmove_') and regs[3] < 1 << 20:
                    src = {k - regs[2]: v for k, v in mem.items() if regs[2] <= k < regs[2] + regs[3]}
                    for b in [k for k in mem if regs[1] - 7 <= k < regs[1] + regs[3]]:
                        del mem[b]
                    for k, v in src.items():
                        if k + 8 <= regs[3]:
                            mem[regs[1] + k] = v
                elif nm in (b'sol_memset_',) and regs[3] < 1 << 20:
                    for b in [k for k in mem if regs[1] - 7 <= k < regs[1] + regs[3]]:
                        del mem[b]
                elif nm not in (b'sol_log_', b'sol_log_64_', b'sol_log_compute_units_', b'sol_log_pubkey',
                                b'sol_log_data', b'abort', b'sol_panic_'):
                    for k in range(1, 6):
                        if regs[k] >> 32 in (2, 3):
                            for b in [x for x in mem if regs[k] - 7 <= x < regs[k] + 4096]:
                                del mem[b]
                taint[0] = None
                for k in range(1, 6):
                    taint[k] = None
            elif kind == 'Exit':
                if saved:
                    taint[6:11] = saved.pop()
                for k in range(1, 6):
                    taint[k] = taint[k]
            elif form in ('BranchImm', 'BranchReg') or kind == 'Jump':
                pass
            else:
                if kind == 'Mov':
                    taint[d] = taint[s] if form == 'DstSrc' and w == 64 else None
                elif w == 64 and form == 'DstSrc':
                    taint[d] = taint[d] if taint[d] is not None else taint[s]
                elif w == 64 and form in ('DstImm', 'Dst'):
                    pass
                else:
                    taint[d] = None
            if nxt is not None and d == 10:
                pass
    return dict(traces=traces, checked=checked, violations=violations, stores=dict(stores), escapes=escapes)


if __name__ == '__main__':
    out = Path(sys.argv[1]).resolve()
    X = E.parent / 'callx-synthetic-exec'
    names = sys.argv[2:] or sorted(l.split('\t')[0] for l in open(X / 'programs.tsv'))
    res, total = {}, collections.Counter()
    for n in names:
        if entry.Image(n).v == 3:
            # v3 frames are placed by the program (r10 moves); ipcp_ms.py keeps
            # the clear-everything rule there and does not rely on this premise.
            res[n] = dict(not_applicable='sbpf v3 dynamic frames')
            print(n, 'not applicable (v3)', flush=True)
            continue
        r = check(n, X)
        res[n] = r
        total['checked'] += r['checked']
        total['traces'] += r['traces']
        total['programs_with_violation'] += bool(r['violations'])
        print(n, r['traces'], r['checked'], len(r['violations']), r['stores'], flush=True)
        for k, v in r['stores'].items():
            total['store_' + k] += v
    (out / 'frame-escape.json').write_text(json.dumps(dict(totals=dict(total), programs=res), indent=1) + '\n')
    print(json.dumps(dict(total)))
