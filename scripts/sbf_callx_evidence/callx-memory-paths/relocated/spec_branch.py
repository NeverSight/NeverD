"""Find core::fmt::write in each program (the function holding the formatting
loop's argument CALLX seen in traces), locate its spec test (a load from the
Arguments pointer r3 followed by a null test that selects the spec loop), and
report whether any trace takes the spec branch."""
import collections, json, os, struct, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
X = M.parent / 'callx-synthetic-exec'
os.chdir(M); sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
import entry, repair  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402
rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
names = sys.argv[1:] or sorted({r['sample'] for r in rows})
out = {}
for n in names:
    im = entry.Image(n)
    owner = repair.owner_index(im)
    dispatch = collections.defaultdict(set)
    executed = set()
    for tr in traces_for(n, X, M)[:300]:
        data = Path(tr).read_bytes()
        R = [struct.unpack_from('<12Q', data, o) for o in range(0, len(data) - 95, 96)]
        for i in range(len(R) - 1):
            pc = R[i][11]
            executed.add(pc)
            if pc in im.starts and im.op[im.ins[pc][0]][1] == 'CallX':
                dispatch[pc].add(R[i + 1][11])
    loops = [pc for pc, ts in dispatch.items() if len(ts) >= 3]
    writes = sorted({owner(pc) for pc in loops})
    info = []
    for w in writes:
        spec = None
        for pc in range(w, w + 40):
            if pc not in im.starts:
                continue
            op, d, s, off, imm = im.ins[pc]
            if im.op[op][1] == 'Load' and s == 3 and im.op[op][3] == 64:
                nx = None
                for q in range(pc + 1, pc + 5):
                    if q not in im.starts:
                        break
                    o2, d2, s2, off2, imm2 = im.ins[q]
                    if im.op[o2][2] == 'BranchImm':
                        nx = q
                        break
                    if d2 == d and im.op[o2][1] not in ('Store',):
                        break
                if nx is not None:
                    o2, d2, s2, off2, imm2 = im.ins[nx]
                    if d2 == d and imm2 == 0 and im.op[o2][1] in ('Eq', 'Ne'):
                        some = nx + 1 + off2 if im.op[o2][1] == 'Ne' else nx + 1
                        none = nx + 1 if im.op[o2][1] == 'Ne' else nx + 1 + off2
                        spec = dict(load=pc, field=off, branch=nx, some=some, none=none,
                                    some_executed=some in executed, none_executed=none in executed)
                        break
        info.append(dict(write=w, spec=spec))
    out[n] = info
    print(n, [(i['write'], i['spec'] and (i['spec']['field'], i['spec']['some_executed'], i['spec']['none_executed'])) for i in info], flush=True)
(M / 'relocated/out7/spec-branch.json').write_text(json.dumps(out, indent=1) + '\n')
