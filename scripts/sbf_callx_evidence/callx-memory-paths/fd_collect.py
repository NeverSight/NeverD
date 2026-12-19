"""Collect frame-discipline route candidates from the escape probe.

For every site the escape probe (oracle_probe.py, Escape mode) resolved, run
the same fresh-root search again to recover the route, then check it twice:

- a fresh Escape replay of the listed slots must determine the same target;
- a replay with the native route's ordinary rule (forget all scratch at a
  passed-over call or a store through an undetermined address) must not,
  which shows the result rests on the frame-discipline premise.

Writes <out>/<program>.json in the guided-round format; certify_fd.py runs the
native worker with --assume-frame-discipline. Usage: fd_collect.py <out> <escape-json...>"""
import json, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import repair  # noqa: E402
import oracle_probe  # noqa: E402


def replay_target(ex, path, plain):
    st = ex.start(path[0])
    im = ex.im
    for pc, nxt in zip(path, path[1:]):
        op, d, s, off, imm = im.ins[pc]
        kind = im.op[op][1]
        if plain and kind == 'CallX':
            reg = d if ex.v3 else (imm & 0xf)
            t = st.regs[reg]
            if (not isinstance(t, int) or im.slot(t) is None) and nxt == pc + 1:
                st.path.append(pc)
                st.mem.clear()
                st.regs[0] = ex.fresh('ret')
                for k in range(1, 6):
                    st.regs[k] = ex.fresh('clob')
                continue
        r = ex.step(st, pc)
        if r[0] == 'stop':
            return None
        if r[0] in ('next', 'callx') and r[1] is not None and r[1] != nxt and r[0] != 'branch':
            return None
    op, d, s, off, imm = im.ins[path[-1]]
    reg = d if ex.v3 else (imm & 0xf)
    t = st.regs[reg]
    return im.slot(t) if isinstance(t, int) else None


def main():
    out = HERE / sys.argv[1]
    out.mkdir(exist_ok=True)
    found = {}
    only = None
    args = sys.argv[2:]
    if '--only' in args:
        i = args.index('--only')
        only = set(args[i + 1].split(','))
        args = args[:i] + args[i + 2:]
    for f in args:
        for n, v in json.load(open(f)).items():
            if v.get('escape'):
                found.setdefault(n, set()).update(v['escape'])
    rows = [json.loads(l) for l in open(HERE / 'final/confirmed.jsonl')]
    for n in sorted(found):
        if (out / (n + '.json')).exists() or (only and n not in only):
            continue
        cert = json.loads((HERE / 'relocated/out7' / (n + '.json')).read_text())
        released = set(cert['released_slots'])
        byslot = {r['slot']: r for r in rows if r['sample'] == n}
        ex = oracle_probe.Escape(n)
        cands, ordinary, log = [], [], {}
        for s in sorted(found[n]):
            r = byslot[s]
            if r['disposition'] != 'relocated_closure_target_bound':
                log[str(s)] = 'no longer bound-only'
                continue
            b = r['relocated_target_bound']
            bound = set(b['targets']) if b.get('bound') == 'vtable_slot' else released
            got, tries = repair.fresh_site(ex, s, bound, dict(steps=40000, seconds=60, length=30000))
            if not got:
                log[str(s)] = 'not reproduced'
                continue
            again = replay_target(oracle_probe.Escape(n), got['path'], plain=False)
            plain = replay_target(repair.Exec(n), got['path'], plain=True)
            if again != got['target']:
                log[str(s)] = 'escape replay differs: %s' % again
                continue
            if plain is not None:
                # Certifiable without the premise: an ordinary route candidate.
                if plain == got['target']:
                    ordinary.append(dict(site=s, target=got['target'], path=got['path'], root=got['root'],
                                         source='escape-search'))
                log[str(s)] = 'ordinary rule already determines the target'
                continue
            cands.append(dict(site=s, target=got['target'], path=got['path'], root=got['root'], source='frame-discipline'))
            log[str(s)] = 'candidate'
        (out / (n + '.json')).write_text(json.dumps(dict(sample=n, candidates=cands, ordinary=ordinary, stats=[log],
                                                         scheduled=sorted(found[n])), indent=1) + '\n')
        print(n, len(found[n]), len(cands), len(ordinary), log, flush=True)


def from_candidates(out, src):
    """Verify ready-made candidates (escape_repair.py output) the same way."""
    out.mkdir(exist_ok=True)
    rows = {(json.loads(l)['sample'], json.loads(l)['slot']): json.loads(l)['disposition']
            for l in open(HERE / 'final/confirmed.jsonl')}
    for f in sorted(src.glob('*.json')):
        doc = json.loads(f.read_text())
        n = doc['sample']
        cands, log = [], {}
        for c in doc['candidates']:
            s = c['site']
            if rows.get((n, s)) != 'relocated_closure_target_bound':
                log[str(s)] = 'no longer bound-only'
                continue
            again = replay_target(oracle_probe.Escape(n), c['path'], plain=False)
            plain = replay_target(repair.Exec(n), c['path'], plain=True)
            if again != c['target']:
                log[str(s)] = 'escape replay differs: %s' % again
            elif plain is not None:
                log[str(s)] = 'ordinary rule already determines the target'
            else:
                cands.append(dict(c, source='frame-discipline-repair'))
                log[str(s)] = 'candidate'
        (out / (n + '.json')).write_text(json.dumps(dict(sample=n, candidates=cands, stats=[log],
                                                         scheduled=doc.get('scheduled', [])), indent=1) + '\n')
        if doc['candidates']:
            print(n, len(doc['candidates']), len(cands), log, flush=True)


if __name__ == '__main__':
    if sys.argv[1] == '--from-candidates':
        from_candidates(HERE / sys.argv[3], HERE / sys.argv[2])
    else:
        main()
