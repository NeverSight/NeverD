"""Per-row value check: the registers each traced instruction reads must be consistent with the
abstract values the interpretation computed at that pc (union over contexts)."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import sys, json, struct, os, collections, ast
from pathlib import Path
M = Path((_SBF_EVIDENCE + '/callx-memory-paths'))
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry
from ipcp_ms import traces_for

def parse(a):
    return ast.literal_eval(a)

def ok(c, atom, stride):
    if type(atom) is int:
        return c == atom
    k = atom[0]
    if k == 's':
        return atom[1] <= 1 or c % atom[1] == atom[2]
    if k == 'h':
        return c >> 32 == 3
    if k == 'i':
        return c >> 32 == 4
    if k == 'k':
        fb = 0x200000000 + atom[1] * stride
        lo = atom[2] if len(atom) > 2 else fb
        return lo <= c < fb + 0x1000
    if k == 'r':
        return c < 0x200000000
    if k == 'b':
        return (c & atom[1]) == atom[2]
    if k == 'z':
        return (c < (1 << 32) or c >= (1 << 64) - (1 << 32)) and c % atom[1] == atom[2]
    return True

for n in sys.argv[1:]:
    r = json.load(open('/tmp/fr/ai/%s.json' % n))
    im = entry.Image(n)
    stride = 0x2000 if im.v == 0 else 0x1000
    pv = {int(pc): {int(rg): (None if (v[0] is None or v[1]) else [parse(a) for a in v[0]]) for rg, v in e.items()}
          for pc, e in r['pcvals'].items()}
    pvp = {int(pc): {int(rg): (None if v[0] is None else [parse(a) for a in v[0]]) for rg, v in e.items()}
           for pc, e in r['pcvals'].items()}
    bad = collections.Counter(); rows = checked = 0; ex = {}; first = {}
    for tr in traces_for(n, X, M):
        data = Path(tr).read_bytes()
        for o in range(0, len(data) - 95, 96):
            regs = struct.unpack_from('<12Q', data, o)
            pc = regs[11]; rows += 1
            e = pv.get(pc)
            if not e:
                continue
            op, d_, s_, off_, imm_ = im.ins[pc]
            mn, kind, form, w_, eff_ = im.op[op]
            if kind == 'Load':
                used = {s_}
            elif kind == 'Store':
                used = {d_, s_} if form == 'StoreReg' else {d_}
            elif form in ('BranchImm',):
                used = {d_}
            elif form in ('BranchReg',):
                used = {d_, s_}
            elif kind == 'Mov':
                used = {s_} if form == 'DstSrc' else set()
            elif form == 'DstSrc':
                used = {d_, s_}
            elif form in ('DstImm', 'Dst'):
                used = {d_}
            else:
                used = set()
            for rg, atoms in e.items():
                if atoms is None or rg == 10 or rg not in used:
                    continue
                checked += 1
                c = regs[rg]
                if not any(ok(c, a, stride) for a in atoms):
                    bad[(pc, rg)] += 1
                    ex.setdefault((pc, rg), (hex(c), atoms[:4], os.path.basename(tr), o // 96))
                    first.setdefault(tr, (o // 96, pc, rg, hex(c), atoms[:4]))
    print(n, 'rows', rows, 'checked values', checked, 'inconsistent (pc, reg)', len(bad), 'rows', sum(bad.values()))
    w = set(r['w_events'])
    wbad = collections.Counter(); wex = {}
    for tr in traces_for(n, X, M):
        data = Path(tr).read_bytes()
        for o in range(0, len(data) - 95, 96):
            regs = struct.unpack_from('<12Q', data, o)
            pc = regs[11]
            if pc not in w:
                continue
            op, d_, s_, off_, imm_ = im.ins[pc]
            if im.op[op][1] != 'Store':
                continue
            a = (regs[d_] + off_) & ((1 << 64) - 1)
            if a >> 32 == 4:
                continue
            atoms = (pvp.get(pc) or {}).get(d_)
            base = regs[d_]
            if atoms is not None and any(ok(base, x, stride) for x in atoms):
                continue
            wbad[pc] += 1
            wex.setdefault(pc, (hex(a), os.path.basename(tr), o // 96))
    print(n, 'unbounded stores not explained by a precise context:', len(wbad), sum(wbad.values()), list(wex.items())[:8])
    for k, v in sorted(ex.items())[:25]:
        print('   ', k, v)
    for tr, v in sorted(first.items(), key=lambda kv: kv[1][0])[:8]:
        print('  first in', os.path.basename(tr), v)
