"""Rough classification of the frontier branches of the bound-only sites:
where the compared value comes from (single-predecessor backward walk)."""
import collections, json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
census = json.load(open('relocated/out7/census-open-now.json'))['sites']
fr = json.load(open('relocated/out7/frontier.json'))['sites']
tot = collections.Counter(); per = collections.Counter()
for name, ss in sorted(census.items()):
    im = entry.Image(name)
    preds = collections.defaultdict(list)
    for p, succ in im.after.items():
        for q in succ: preds[q].append(p)
    def stack_origin(pc, off):
        p = pc
        for _ in range(80):
            ps = preds.get(p) or []
            if len(ps) != 1: return 'stack_join' if ps else 'stack_entry'
            p = ps[0]
            op, d, s, o2, imm = im.ins[p]; kind = im.op[op][1]
            if kind == 'Store' and d == 10 and o2 == off: return 'stack_local_store'
            if op == 0x85 or kind == 'CallX': return 'stack_after_call'
        return 'stack_far'
    def source(pc, reg, depth=0):
        p = pc; seen_call = False
        for _ in range(60):
            ps = preds.get(p) or []
            if len(ps) != 1: return 'join' if ps else 'entry_or_arg'
            p = ps[0]
            if p not in im.starts: return 'other'
            op, d, s, off, imm = im.ins[p]; kind = im.op[op][1]; form = im.op[op][2]
            if op == 0x85 or kind == 'CallX':
                if reg == 0: return 'call_return'
                if reg in (1, 2, 3, 4, 5): return 'clobbered'
                seen_call = True; continue
            if kind == 'Store' or form in ('BranchImm', 'BranchReg'): continue
            if d != reg: continue
            if kind == 'Load':
                if s == 10: return stack_origin(p, off)
                return 'field_load'
            if op == 0x18: return 'constant'
            if form == 'DstImm' and kind in ('Mov',): return 'constant'
            if kind == 'Mov' and form == 'DstSrc':
                if depth < 4: return source(p, s, depth + 1)
                return 'copy'
            if depth < 4 and kind in ('And', 'Rsh', 'Lsh', 'Arsh', 'Add', 'Sub', 'Or', 'Xor', 'Mul', 'Mod', 'Div', 'Neg'):
                return source(p, d, depth + 1)
            return 'alu:' + kind
        return 'far'
    for s, v in ss.items():
        e = fr.get(name, {}).get(s)
        if not e: per['no_frontier'] += 1; continue
        br = [x for x in e['edges'] if x['kind'] == 'branch']
        if not br: per['no_branch_edge'] += 1; continue
        x = min(br, key=lambda x: x['distance'])
        op, d, sr, off, imm = im.ins[x['at']]; form = im.op[op][2]
        srcs = [source(x['at'], d)] + ([source(x['at'], sr)] if form == 'BranchReg' else [])
        key = '/'.join(sorted(set(srcs)))
        tot[key] += 1
print(per)
for k, c in tot.most_common(30): print(c, k)
