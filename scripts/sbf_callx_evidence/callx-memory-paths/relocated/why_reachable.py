"""Classify still-open sites by how the relocated closure reaches them.

direct: reached from the loader entry by control flow and direct calls alone.
via_released: reached only through a released code address; tightening the
release rule could exclude these, so record which release reaches them first.
"""
import collections, json, os, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
out = Path(sys.argv[1]).resolve()
os.chdir(M); sys.path.insert(0, str(M))
import entry  # noqa: E402
hosts = entry.image.hosts
NEVER = {b'abort', b'sol_panic_'}
rows = [json.loads(l) for l in open(M / 'final/confirmed.jsonl')]
open_sites = collections.defaultdict(set)
for r in rows:
    if r['disposition'] == 'no_target_or_unreachable_evidence':
        open_sites[r['sample']].add(r['slot'])
total = collections.Counter()
per = {}
for name in sorted(open_sites):
    cert = json.loads((out / (name + '.json')).read_text())
    im = entry.Image(name)
    starts, ins = im.starts, im.ins
    # NoReturn as in the checker, recomputed quickly.
    entries = set(im.calls.values()); noret = set()
    def returns(pc):
        h = hosts.get(ins[pc][4] & 0xffffffff) if pc not in im.calls else None
        return not (h in NEVER or im.calls.get(pc) in noret)
    def walk(roots):
        seen, todo = set(), list(roots)
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in starts: continue
            seen.add(pc)
            op = ins[pc][0]; k = im.op[op][1]
            if k == 'Exit': continue
            if op == 0x85:
                if pc in im.calls: todo.append(im.calls[pc])
                if returns(pc): todo.append(pc + 1)
            elif op == 0x8d: todo.append(pc + 1)
            else: todo.extend(im.after[pc])
        return seen
    def may_return(f):
        seen, todo = set(), [f]
        while todo:
            pc = todo.pop()
            if pc in seen or pc not in starts: continue
            seen.add(pc)
            op = ins[pc][0]
            if im.op[op][1] == 'Exit': return True
            if op == 0x85:
                if returns(pc): todo.append(pc + 1)
            elif op == 0x8d: todo.append(pc + 1)
            else: todo.extend(im.after[pc])
        return False
    changed = True
    while changed:
        changed = False
        for f in sorted(entries - noret):
            if not may_return(f): noret.add(f); changed = True
    direct = walk([im.entry])
    # Reach when only LDDW materializations release code (no loose words, no
    # data-referenced vtables). Targets of each LDDW come from the certificate
    # run: a released slot that some reached non-withheld LDDW loads.
    withheld = set(cert['panic_only_materializations'])
    released = set(cert['released_slots'])
    base = im.base
    def lddw_targets(pc):
        imm = ((ins[pc + 1][4] & 0xffffffff) << 32) | (ins[pc][4] & 0xffffffff)
        return imm
    roots, R = {im.entry}, set()
    while True:
        R = walk(roots)
        new = set()
        for pc in R:
            if ins[pc][0] == 0x18 and pc not in withheld:
                imm = lddw_targets(pc)
                t = im.slot(imm)
                if t is not None:
                    new.add(t)
                # Vtable members: any released slot stored in a word at or after imm.
                for k in range(0, 64):
                    w = im.ro(imm + 8 * k, 8)
                    if w is None:
                        break
                    t = im.slot(w)
                    if t is not None and t in released:
                        new.add(t)
        if new <= roots:
            break
        roots |= new
    c = collections.Counter()
    for s in open_sites[name]:
        c['direct' if s in direct else 'lddw_only' if s in R else 'loose_or_data_only'] += 1
    per[name] = dict(c, loose=cert['loose_code_words'], vtables=cert['vtables'], released=len(cert['released_slots']))
    total.update(c)
    print(name, dict(c), 'loose', cert['loose_code_words'], 'released', len(cert['released_slots']), flush=True)
print(dict(total))
json.dump(per, open(out / 'why-reachable.json', 'w'), indent=1)
