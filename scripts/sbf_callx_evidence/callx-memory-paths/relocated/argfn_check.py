"""Trace check of premise A (specdead.py argfn_sites): a code address that is materialized
only as the formatter of fmt::Argument entries is called indirectly only by core::fmt::write's
argument loop. For every program: the argument-function addresses (every LDDW of the address
stored into a frame cell and used for nothing else, no data word or vtable naming it), and every
executed call whose callee is one of them; an indirect call from outside write is a violation.
Usage: argfn_check.py <program>...  (writes out7/argfn-check/<program>.json)"""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import specdead  # noqa: E402
from placeholder_scan import find_write  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402


def check(name):
    p = specdead.Prover(name)
    im = p.im
    writes = {w for w, K in find_write(im, p.owner)}
    argfns = {}
    for f in sorted(p.lddw_of):
        sites = p.argfn_sites(f)
        if sites:
            argfns[f] = len(sites)
    calls = collections.Counter()
    bad = []
    rows_total = 0
    for tr in traces_for(name, X, M):
        data = Path(tr).read_bytes()
        n = len(data) // 96
        rows_total += n
        prev = None
        for o in range(0, n * 96, 96):
            pc = struct.unpack_from('<Q', data, o + 88)[0]
            if prev is not None and pc in argfns:
                op = im.ins[prev][0] if prev in im.starts else None
                kind = im.op[op][1] if op is not None else None
                if kind == 'CallX':
                    if p.owner(prev) in writes:
                        calls['write'] += 1
                    else:
                        calls['other'] += 1
                        bad.append((prev, pc, Path(tr).name))
                elif kind == 'Call':
                    calls['direct'] += 1
            prev = pc
    return dict(writes=sorted(writes), argument_functions=len(argfns), rows=rows_total,
                calls=dict(calls), violations=bad[:20], violation_count=len(bad))


def main():
    outd = M / 'relocated/out7/argfn-check'
    outd.mkdir(exist_ok=True)
    for n in sys.argv[1:]:
        r = check(n)
        (outd / (n + '.json')).write_text(json.dumps(r, indent=1) + '\n')
        print(n, r['argument_functions'], r['calls'], 'violations', r['violation_count'], flush=True)


if __name__ == '__main__':
    import threading
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
