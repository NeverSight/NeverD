"""Formatter-parameter typing by trace seeds, direct-call propagation and function shape.

For every program: the functions write's argument calls enter in the traces take a Formatter
in r2 (dynamic identification as in fmtguard.py); a function that passes such a parameter on
unchanged in r_j to a direct callee types that callee's r_j (premise T: compiled calls are
type-correct). Each typed (function, register) is recorded by the function's shape: its
instructions in address order with call and LDDW immediates blanked, so the same compiled
function in another program has the same shape and, by T, the same parameter types.
Writes out7/fmt-typed-shapes.json: {shape: [registers]}.
Usage: fmttype.py [programs...]"""
import collections, hashlib, json, os, struct, sys, threading
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402
import specdead  # noqa: E402
from placeholder_scan import find_write  # noqa: E402


def shape_of(prover, f):
    im = prover.im
    parts = []
    for pc in sorted(prover.function_pcs(f)):
        op, d, s, off, imm = im.ins[pc]
        kind = im.op[op][1]
        if op == 0x18 or (kind == 'Call'):
            imm = 0
        parts.append('%d,%d,%d,%d,%d' % (op, d, s, off, imm))
    return hashlib.sha256(';'.join(parts).encode()).hexdigest()[:20]


def typed_for(name):
    p = specdead.Prover(name)
    im = p.im
    writes = find_write(im, p.owner)
    seeds = set()
    for W, K in writes:
        # Formatter base: write's own frame address passed as r2 to its argument calls
        arg_calls = [pc for pc in p.function_pcs(W) if im.op[im.ins[pc][0]][1] == 'CallX']
        for tr in traces_for(name, X, M):
            data = Path(tr).read_bytes()
            R = [struct.unpack_from('<12Q', data, o) for o in range(0, len(data) - 95, 96)]
            for i, row in enumerate(R[:-1]):
                if row[11] in arg_calls and row[2] >> 32 == 2 and row[10] - 4096 < row[2] < row[10] \
                        and p.reg_value(W, row[11], 2) and all(x[0] == 'fp' for x in p.reg_value(W, row[11], 2)):
                    seeds.add((R[i + 1][11], 2))
    typed = set(seeds)
    todo = list(seeds)
    while todo:
        f, k = todo.pop()
        for pc in p.function_pcs(f):
            if pc in im.calls:
                for j in range(1, 6):
                    if p.reg_value(f, pc, j) == {('arg', k, 0)} and (im.calls[pc], j) not in typed:
                        typed.add((im.calls[pc], j))
                        todo.append((im.calls[pc], j))
    out = collections.defaultdict(set)
    for f, k in typed:
        if len(p.function_pcs(f)) >= 20:          # tiny wrappers differ mostly in their call
            out[shape_of(p, f)].add(k)
    return out, len(seeds), len(typed)


def main():
    names = sys.argv[1:] or sorted(json.loads((M / 'relocated/out7/site-table.json').read_text()))
    path = M / 'relocated/out7' / os.environ.get('FT_OUT', 'fmt-typed-shapes.json')
    table = json.loads(path.read_text()) if path.exists() else {}
    for n in names:
        try:
            sh, ns, nt = typed_for(n)
        except Exception as e:                       # a program the prover cannot load is skipped
            print(n, 'error', e, flush=True)
            continue
        for k, regs in sh.items():
            table[k] = sorted(set(table.get(k, [])) | regs)
        print(n, 'seeds', ns, 'typed', nt, 'shapes', len(sh), flush=True)
        path.write_text(json.dumps(table, indent=1, sort_keys=True) + '\n')


if __name__ == '__main__':
    sys.setrecursionlimit(400000)
    threading.stack_size(1 << 29)
    t = threading.Thread(target=main)
    t.start()
    t.join()
