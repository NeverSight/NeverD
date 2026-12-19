"""Validate an abstract-interpretation result against every trace of its program and summarise
it for the ledger.

Checks (all must pass for the program's results to count):
- every executed pc is reached at the call depth it executed at (r10 gives a row's depth; pcs
  inside intercepted memory helpers excepted);
- every executed CALLX target is among the targets predicted for that site;
- every register value a traced instruction reads lies in the union of precise atoms the
  analysis computed at that pc and depth ((pc, depth) pairs where some context had an unknown
  value are skipped);
- premise W: a traced stack store at a (pc, depth) where some context had an unbounded address
  is explained by a precise context of its base register at that (pc, depth);
- the run had no unresolved CALLX (so no fallback bound was needed) and completed; dispatches it
  resolved by typed targets (absint-v16.py and later, relocated/iotyped.py) are listed by the run
  apart from the unresolved ones and are checked like any other CALLX (v2: the typed dispositions
  count as bound-only sites of the ledger).

Usage: ai_validate.py <result-dir> <out-dir> <program>...
Writes <out-dir>/<program>.json."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '../..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
import ast, collections, json, os, struct, sys
from pathlib import Path
M = Path((_SBF_EVIDENCE + '/callx-memory-paths'))
X = M.parent / 'callx-synthetic-exec'
sys.path.insert(0, str(M)); sys.path.insert(0, str(M / 'relocated'))
os.chdir(M)
import entry  # noqa: E402
from ipcp_ms import traces_for  # noqa: E402

MASK = (1 << 64) - 1


def ok(c, atom, stride):
    if type(atom) is int:
        return c == atom
    k = atom[0]
    if k == 's':
        if len(atom) == 5 and not atom[3] <= c <= atom[4]:
            return False
        return atom[1] <= 1 or c % atom[1] == atom[2]
    if k == 'h':
        return c >> 32 == 3
    if k == 'i':
        return c >> 32 == 4
    if k == 'k':
        fb = 0x200000000 + atom[1] * stride
        lo = atom[2] if len(atom) > 2 else fb
        if len(atom) > 3:
            return lo <= c <= atom[3]
        return lo <= c < fb + 0x1000
    if k == 'r':
        return c < 0x200000000
    if k == 'b':
        return (c & atom[1]) == atom[2]
    if k == 'z':
        return (c < (1 << 32) or c >= (1 << 64) - (1 << 32)) and c % atom[1] == atom[2]
    return True


def used_regs(im, pc):
    op, d, s, off, imm = im.ins[pc]
    mn, kind, form, w, eff = im.op[op]
    if kind == 'Load':
        return {s}
    if kind == 'Store':
        return {d, s} if form == 'StoreReg' else {d}
    if form == 'BranchImm':
        return {d}
    if form == 'BranchReg':
        return {d, s}
    if kind == 'Mov':
        return {s} if form == 'DstSrc' else set()
    if form == 'DstSrc':
        return {d, s}
    if form in ('DstImm', 'Dst'):
        return {d}
    return set()


def validate(res_dir, n):
    import hashlib
    raw = (res_dir / (n + '.json')).read_bytes()
    r = json.loads(raw)
    im = entry.Image(n)
    stride = 0x2000 if im.v == 0 else 0x1000
    reached = set(r['reached'])
    callx = {int(k): set(v) for k, v in r['callx'].items()}
    helpers = {int(k) for k in r['helpers']}
    hp = set()
    for g in helpers:
        seen, todo = set(), [g]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in im.starts:
                continue
            seen.add(pc)
            if im.op[im.ins[pc][0]][1] == 'Exit':
                continue
            todo.extend(im.after[pc])
        hp |= seen
    pv = {}
    for key, e in (r.get('pcvals_depth') or {}).items():
        d = {}
        for rg, (atoms, had_t) in e.items():
            d[int(rg)] = (None if atoms is None else [ast.literal_eval(a) for a in atoms], had_t)
        pc_, dep_ = key.split('/')
        pv[(int(pc_), int(dep_))] = d
    w = {tuple(map(int, x.split('/'))) for x in r['w_events_depth']}
    out = dict(program=n, status=r['status'], unresolved=r['unresolved'], rows=0, traces=0,
               missed_pcs=collections.Counter(), missed_targets=collections.Counter(), missed_depths=collections.Counter(),
               values_checked=0, inconsistent=collections.Counter(), unexplained_stores=collections.Counter())
    for tr in traces_for(n, X, M):
        out['traces'] += 1
        data = Path(tr).read_bytes()
        prev = None
        for o in range(0, len(data) - 95, 96):
            regs = struct.unpack_from('<12Q', data, o)
            pc = regs[11]
            depth = (regs[10] - 0x200001000) // stride
            out['rows'] += 1
            if pc not in reached and pc not in hp:
                out['missed_pcs'][pc] += 1
            elif pc not in hp and (pc, depth) not in pv:
                out['missed_depths'][(pc, depth)] += 1
            if prev is not None and im.ins[prev][0] == 0x8d and pc != prev + 1:
                if pc not in callx.get(prev, ()):
                    out['missed_targets'][(prev, pc)] += 1
            e = pv.get((pc, depth))
            if e:
                for rg in used_regs(im, pc):
                    if rg == 10 or rg not in e:
                        continue
                    atoms, had_t = e[rg]
                    if atoms is None or had_t:
                        continue
                    out['values_checked'] += 1
                    if not any(ok(regs[rg], a, stride) for a in atoms):
                        out['inconsistent'][(pc, rg)] += 1
            if (pc, depth) in w and im.op[im.ins[pc][0]][1] == 'Store':
                op, d_, s_, off_, imm_ = im.ins[pc]
                a = (regs[d_] + off_) & MASK
                # heap stores through unbounded addresses are modelled by the wild sets (type
                # safety); a stack store the analysis could not bound is unexplained
                if a >> 32 == 2:
                    atoms = (e or {}).get(d_, (None, True))[0]
                    if not (atoms and any(ok(regs[d_], x, stride) for x in atoms)):
                        out['unexplained_stores'][pc] += 1
            prev = pc
    summary = dict(program=n, status=out['status'], unresolved=out['unresolved'], rows=out['rows'],
                   traces=out['traces'], missed_pcs=len(out['missed_pcs']),
                   missed_depths=[[k[0], k[1], v] for k, v in sorted(out['missed_depths'].items())][:200],
                   missed_targets=[list(k) for k in out['missed_targets']],
                   values_checked=out['values_checked'],
                   inconsistent=[[k[0], k[1], v] for k, v in out['inconsistent'].items()],
                   unexplained_stores=dict((str(k), v) for k, v in out['unexplained_stores'].items()),
                   reached_pcs=len(reached), hist=r.get('hist'),
                   result_sha256=hashlib.sha256(raw).hexdigest(), code_sha256=r.get('code_sha256'),
                   validator_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                   settings=r.get('settings'))
    summary['passes'] = (summary['status'] == 'ok' and not summary['unresolved'] and summary['missed_pcs'] == 0
                         and not summary['missed_depths']
                         and not summary['missed_targets'] and not summary['inconsistent']
                         and not summary['unexplained_stores'])
    # bound-only sites of the current ledger
    rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
    sites = {}
    for row in rows:
        # sites that are bound-only without this analysis (the current ledger may already
        # credit them to it)
        if row['sample'] == n and row['disposition'] in ('relocated_closure_target_bound',
                                                         'abstract_interpretation_unreachable',
                                                         'abstract_interpretation_target',
                                                         'abstract_interpretation_typed_unreachable',
                                                         'abstract_interpretation_typed_target'):
            s = row['slot']
            sites[str(s)] = dict(reached=s in reached, targets=sorted(callx.get(s, ())),
                                 unresolved=r['unresolved'].get(str(s), 0))
    summary['bound_only_sites'] = sites
    return summary


if __name__ == '__main__':
    res_dir, out_dir = Path(sys.argv[1]), Path(sys.argv[2])
    out_dir.mkdir(parents=True, exist_ok=True)
    for n in sys.argv[3:]:
        s = validate(res_dir, n)
        (out_dir / (n + '.json')).write_text(json.dumps(s, indent=1))
        print(n, 'passes' if s['passes'] else 'FAILS', 'rows', s['rows'], 'values', s['values_checked'],
              'missed pcs', s['missed_pcs'], 'missed depths', len(s['missed_depths']), 'missed targets', len(s['missed_targets']),
              'inconsistent', len(s['inconsistent']), 'unexplained stores', len(s['unexplained_stores']),
              'unresolved', len(s['unresolved']),
              'sites U/R', sum(1 for v in s['bound_only_sites'].values() if not v['reached']),
              sum(1 for v in s['bound_only_sites'].values() if v['reached']), flush=True)
