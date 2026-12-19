"""Statistics for the bound-only sites of the current ledger (final/).

Prints the bound kinds and sizes, the outstanding proof conditions, and how the
relocated closure reaches each site: 'direct' when control flow and direct calls
from the loader entry reach it (split by whether that needs entering a panic
sink), otherwise 'dispatch' (reached only through a released code address)."""
import collections, json, statistics, sys
from pathlib import Path
M = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(M))
import os; os.chdir(M)
import entry  # noqa: E402
rows = [json.loads(l) for l in open('final/confirmed.jsonl')]
b = [r for r in rows if r['disposition'] == 'relocated_closure_target_bound']
res = {'bound_only': len(b)}
res['bound_kinds'] = dict(collections.Counter(r['relocated_target_bound'].get('bound') for r in b))
slot = [len(r['relocated_target_bound']['targets']) for r in b
        if r['relocated_target_bound'].get('bound') == 'vtable_slot']
res['slot_bound'] = dict(median=statistics.median(slot), max=max(slot), le4=sum(x <= 4 for x in slot))
d = json.load(open('ledger-latest.json'))
res.update({k: v for k, v in d.items() if 'bound' in k and k != 'bound_only'})
res['outstanding'] = collections.Counter(r.get('outstanding_proof') for r in b).most_common()
by = collections.defaultdict(list)
for r in b:
    by[r['sample']].append(r['slot'])
split = collections.Counter()
for n, ss in sorted(by.items()):
    im = entry.Image(n)
    sinks = set(json.load(open('relocated/out7/' + n + '.json'))['panic_sinks'])
    def reach(enter):
        seen, todo = {im.entry}, [im.entry]
        while todo:
            u = todo.pop(); nx = list(im.after.get(u, ()))
            if u in im.calls and (enter or im.calls[u] not in sinks):
                nx.append(im.calls[u])
            for v in nx:
                if v not in seen:
                    seen.add(v); todo.append(v)
        return seen
    full, nop = reach(True), reach(False)
    for s in ss:
        split['no_panic' if s in nop else 'via_panic' if s in full else 'dispatch'] += 1
res['reach'] = dict(split)
print(json.dumps(res, indent=1))
